/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TeamRead.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "Battleground.h"
#include "CombatTarget.h"
#include "EnemyPicture.h"
#include "Live.h"
#include "MatchTrace.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpTestCounters.h"
#include "ReachRule.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Timer.h"

namespace TeamRead
{
namespace
{
namespace Rules = TeamReadRules;

constexpr float HEAL_YARDS = 40.0f;
constexpr float CAST_YARDS = 35.0f;
constexpr float STRIKE_YARDS = 8.0f;        // a melee player this near keeps at its victim
constexpr int32 PLAYER_CONTROL_MS = 10000;  // no control holds a player longer
constexpr float LOCKED_S = 1.0f;            // a school locked by an interrupt is so for at least about this long [E]
constexpr uint32 PRICE_MS = 10000;          // a push that failed is paid for in this time

Battleground* ArenaOf(Player const* bot)
{
    Battleground* const match = bot->IsInWorld() ? bot->GetBattleground() : nullptr;
    return match && match->isArena() && match->GetStatus() == STATUS_IN_PROGRESS ? match : nullptr;
}

// Behind it blows are wasted: an immunity, a death it prevents, most hits dodged, or 40 % and more of the damage gone
bool Shields(uint32 spellId)
{
    if (spellId == 48792 || spellId == 47788)  // Icebound Fortitude (grows with skill), Guardian Spirit: scripted
        return true;
    SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
    return info && std::any_of(info->Effects.begin(), info->Effects.end(),
                               [](SpellEffectInfo const& effect)
                               {
                                   switch (effect.ApplyAuraName)
                                   {
                                       case SPELL_AURA_SCHOOL_IMMUNITY:
                                       case SPELL_AURA_DAMAGE_IMMUNITY:
                                       case SPELL_AURA_DEFLECT_SPELLS:
                                           return true;
                                       case SPELL_AURA_MOD_DODGE_PERCENT:
                                           return effect.CalcValue() >= 40;
                                       case SPELL_AURA_MOD_DAMAGE_PERCENT_TAKEN:
                                           return effect.CalcValue() <= -40;
                                       default:
                                           return false;
                                   }
                               });
}

// Buffs of a kind of tool, every rank, by the class that may show them: its own tools and what a mate puts on it
struct Buffs
{
    struct Buff
    {
        uint32 spell = 0;
        bool own = true;  // counts only as cast by the player itself: some also mark the enemy they are used on
    };
    std::array<std::vector<Buff>, MAX_CLASSES> of;

    template <typename Take>
    Buffs(uint32 kinds, Take take)
    {
        for (EnemyPictureRules::ToolRow const& row : EnemyPictureRules::TOOLS)
            if (row.kinds & kinds)
                for (uint32 rank = row.spell; rank; rank = sSpellMgr->GetNextSpellInChain(rank))
                    if (take(row, rank))
                    {
                        bool const onMates = OnMates(rank);
                        for (uint32 shower = 1; shower < MAX_CLASSES; ++shower)
                            if (row.playerClass == EnemyPictureRules::AnyClass || row.playerClass == shower || onMates)
                                of[shower].push_back(Buff{rank, !onMates});
                    }
    }

    static bool OnMates(uint32 spellId)
    {
        SpellInfo const* const info = sSpellMgr->GetSpellInfo(spellId);
        return info && std::any_of(info->Effects.begin(), info->Effects.end(),
                                   [](SpellEffectInfo const& effect)
                                   {
                                       if (!effect.IsAura())
                                           return false;
                                       SpellTargetCheckTypes const whom = effect.TargetA.GetCheckType();
                                       return whom == TARGET_CHECK_ALLY || whom == TARGET_CHECK_PARTY ||
                                              whom == TARGET_CHECK_RAID;
                                   });
    }

    bool ShownBy(Player const* player) const
    {
        std::vector<Buff> const& buffs = of[player->getClass()];
        return std::any_of(buffs.begin(), buffs.end(),
                           [player](Buff const& buff)
                           {
                               // Bloodlust and Heroism show on the whole team and count for the one who cast them
                               bool const own = buff.own || buff.spell == 2825 || buff.spell == 32182;
                               return player->HasAura(buff.spell, own ? player->GetGUID() : ObjectGuid::Empty);
                           });
    }
};

// A strong defence or an immunity
bool Defended(Player const* player)
{
    static Buffs const buffs(EnemyPictureRules::Defence | EnemyPictureRules::Immunity,
                             [](EnemyPictureRules::ToolRow const& row, uint32 spellId)
                             { return (row.kinds & EnemyPictureRules::Immunity) || Shields(spellId); });
    return buffs.ShownBy(player);
}

// A burst of its own, or one a mate put on it
bool Bursts(Player const* player)
{
    static Buffs const buffs(EnemyPictureRules::Burst,
                             [](EnemyPictureRules::ToolRow const&, uint32 /*spellId*/) { return true; });
    return buffs.ShownBy(player);
}

bool ShowsProc(Player const* player)
{
    return std::any_of(WindowRules::PROCS.begin(), WindowRules::PROCS.end(),
                       [player](WindowRules::ProcRow const& row)
                       {
                           if (row.playerClass != player->getClass())
                               return false;
                           Aura const* const aura = player->GetAura(row.spell);
                           return aura && aura->GetStackAmount() >= row.stacks;
                       });
}

// How long an aura may still hold a player at most: the time left is not shown, the spell's length and the moment it
// landed are
float AtMostS(Aura const* aura)
{
    int32 const full = aura->GetSpellInfo()->GetMaxDuration();
    int32 const longest = full > 0 ? std::min(full, PLAYER_CONTROL_MS) : PLAYER_CONTROL_MS;
    int32 const age = std::max(aura->GetMaxDuration() - aura->GetDuration(), 0);
    return static_cast<float>(std::max(longest - age, 0)) / 1000.0f;
}

// Out of control for at most so long, 0: free. A silence holds a healer
float HeldS(Unit const* unit, bool healer)
{
    float heldS = 0.0f;
    auto const longest = [unit, &heldS](AuraType type)
    {
        for (AuraEffect const* effect : unit->GetAuraEffectsByType(type))
            if (!effect->GetSpellInfo()->IsPositive())
                heldS = std::max(heldS, AtMostS(effect->GetBase()));
    };
    for (AuraType const type : {SPELL_AURA_MOD_STUN, SPELL_AURA_MOD_FEAR, SPELL_AURA_MOD_CONFUSE, SPELL_AURA_MOD_CHARM})
        longest(type);
    if (healer)
        for (AuraType const type : {SPELL_AURA_MOD_SILENCE, SPELL_AURA_MOD_PACIFY_SILENCE})
            longest(type);
    return heldS;
}

struct Reader
{
    PlayerbotAI* botAI;
    Player* bot;
    std::array<Player*, Rules::MEMBERS_MAX> own{};
    std::size_t ownCount = 0;
    std::array<Player*, Rules::MEMBERS_MAX> enemy{};  // null: not shown now
    std::size_t enemyCount = 0;
    std::size_t unseen = 0;                           // enemies that live and were never shown
    bool healersLast = false;                         // only healers are left of the enemies: one of them is the victim
    std::array<bool, Rules::MEMBERS_MAX> ownHeals{};  // read once: a role costs a walk over talents or habits
    std::array<bool, Rules::MEMBERS_MAX> enemyHeals{};
    Rules::Form form = Rules::Form::Race;
    std::uint64_t about = 0;  // the unit the last phase was about
    uint32 nowMs = 0;

    bool Heals(Player* player, bool mate) const
    {
        return mate ? PlayerbotAI::IsHeal(player)
                    : EnemyPicture::StyleOf(botAI, player) == EnemyPictureRules::Style::Healer ||
                          EnemyPicture::HealsSeen(botAI, player).friendSeen;
    }

    // The attacker has the victim as target and stands where it can hurt it
    bool Reaches(Player const* attacker, Player const* victim, bool attackerIsMate) const
    {
        if (!attacker->IsAlive() || attacker->GetTarget() != victim->GetGUID() ||
            attacker->HasUnitState(UNIT_STATE_CONTROLLED))
            return false;
        bool ranged = false;
        if (attackerIsMate)
            ranged = PlayerbotAI::IsRanged(const_cast<Player*>(attacker));
        else
        {
            EnemyPictureRules::Style const style = EnemyPicture::StyleOf(botAI, const_cast<Player*>(attacker));
            ranged = style == EnemyPictureRules::Style::Ranged || style == EnemyPictureRules::Style::Healer;
        }
        return attacker->IsWithinDistInMap(victim, ranged ? CAST_YARDS : STRIKE_YARDS);
    }

    void ReadRoles(Store& store)
    {
        for (std::size_t i = 0; i < ownCount; ++i)
        {
            auto const end = store.mates.begin() + store.mateCount;
            auto const mate = std::find_if(store.mates.begin(), end,
                                           [this, i](Store::Mate const& m) { return m.guid == own[i]->GetGUID(); });
            if (mate != end)
            {
                ownHeals[i] = mate->heals;
                continue;
            }
            ownHeals[i] = Heals(own[i], true);
            if (store.mateCount < store.mates.size())
                store.mates[store.mateCount++] = Store::Mate{own[i]->GetGUID(), ownHeals[i]};
        }
        healersLast = !unseen;
        for (std::size_t i = 0; i < enemyCount; ++i)
        {
            Store::Foe& foe = store.foes[i];
            if (enemy[i] && (!foe.known || nowMs - foe.knownMs >= KNOWN_MS))
                Know(foe, enemy[i]);
            enemyHeals[i] = enemy[i] && foe.heals;
            healersLast = healersLast && (!foe.alive || enemyHeals[i]);
        }
    }

    // What moves slowly and costs a walk over habits or the list of tools
    void Know(Store::Foe& foe, Player* player) const
    {
        foe.known = true;
        foe.knownMs = nowMs;
        foe.heals = Heals(player, false);
        using enum EnemyPictureRules::Tool;
        using EnemyPictureRules::Chance;
        auto const chance = [this, player](uint32 kinds)
        { return EnemyPicture::Foresee(botAI, player, {kinds, 0, EnemyPictureRules::Whom::Itself}).chance; };
        foe.noBreaker = chance(BreakControl) == Chance::Spent;
        foe.spent = foe.noBreaker || chance(Defence | Immunity) == Chance::Spent;
        foe.answers = chance(Defence | Immunity | Escape) >= Chance::MayBe;
    }

    Rules::Member Read(Store const& store, std::size_t index, bool mate) const
    {
        auto const& side = mate ? own : enemy;
        auto const& heals = mate ? ownHeals : enemyHeals;
        std::size_t const sideCount = mate ? ownCount : enemyCount;
        Player* const player = side[index];
        Rules::Member member;
        member.unit = player->GetGUID().GetRawValue();
        member.alive = player->IsAlive();
        if (!member.alive)
            return member;

        Live::Reading const live = Live::Of(botAI, player);
        member.known = live.known;
        member.liveS = live.liveS;
        member.health = player->GetHealthPct() / 100.0f;
        member.healer = heals[index];
        if (member.healer)  // only a healer's control moves a death
        {
            member.heldS = HeldS(player, true);
            // An interrupt keeps it from its heals as well
            constexpr SpellSchoolMask HEALS = SpellSchoolMask(SPELL_SCHOOL_MASK_HOLY | SPELL_SCHOOL_MASK_NATURE);
            if (mate ? player->GetSpellHistory()->IsSchoolLocked(HEALS)
                     : (EnemyPicture::LockedSchools(botAI, player) & HEALS) != 0)
                member.heldS = std::max(member.heldS, LOCKED_S);
        }
        bool const signs = form == Rules::Form::Signs;
        bool const danger = member.known && member.liveS < Rules::Numbers{}.horizonS;
        // The race asks for the defence of a unit in danger and of the one the phase is about
        if (signs || danger || member.unit == about)
            member.defended = Defended(player);
        if (signs)
            ReadSigns(player, mate, member);
        else
            ReadChance(player, mate ? nullptr : &store.foes[index], member);
        // Only a unit in danger and the window's victim are worth the look for their healer
        if (danger || (!mate && member.unit == store.window.victim))
        {
            bool any = false;
            bool reached = false;
            for (std::size_t i = 0; i < sideCount && !reached; ++i)
            {
                Player* const healer = side[i];
                if (!healer || !heals[i] || !healer->IsAlive())
                    continue;
                any = true;
                reached = healer == player ||
                          (healer->IsWithinDistInMap(player, HEAL_YARDS) && healer->IsWithinLOSInMap(player));
            }
            member.cutOff = any && !reached;
        }
        return member;
    }

    // What a window asks for: who bursts, who of the enemies has spent its answers and who is fought by the bot's side
    void ReadChance(Player* player, Store::Foe const* foe, Rules::Member& member) const
    {
        if (!foe)
        {
            member.bursting = Bursts(player);
            member.proc = ShowsProc(player);
            return;
        }
        // Behind its buff a victim is none, in danger or not
        member.defended = member.defended || ((!member.healer || healersLast) && Defended(player));
        member.spent = foe->spent;
        member.noBreaker = foe->noBreaker;
        member.answers = foe->answers;
        for (std::size_t i = 0; i < ownCount; ++i)
            if (own[i]->IsAlive() && own[i]->GetTarget() == player->GetGUID())
                ++member.reachedBy;
    }

    // What only the counted signs ask for
    void ReadSigns(Player* player, bool mate, Rules::Member& member) const
    {
        member.bursting = EnemyPicture::ShownBurst(botAI, player);
        if (!mate)
            member.spent = EnemyPicture::KindsOf(botAI, player).spent &
                           (EnemyPictureRules::BreakControl | EnemyPictureRules::Defence | EnemyPictureRules::Immunity);
        auto const& others = mate ? enemy : own;
        std::size_t const otherCount = mate ? enemyCount : ownCount;
        for (std::size_t i = 0; i < otherCount; ++i)
            if (others[i] && Reaches(others[i], player, !mate))
                ++member.reachedBy;
    }
};

// Until the first own big cooldown is ready; the list is made once, what a bot knows does not change in a match
uint32 NextOwnMs(Player* bot, Store& store)
{
    if (!store.bigListed)
    {
        store.bigListed = true;
        for (EnemyPictureRules::ToolRow const& row : EnemyPictureRules::TOOLS)
            if (row.kinds & EnemyPictureRules::Burst)
                for (uint32 rank = row.spell; rank && store.bigCount < Store::BIG_MAX;
                     rank = sSpellMgr->GetNextSpellInChain(rank))
                    if (bot->HasActiveSpell(rank))
                        store.big[store.bigCount++] = rank;
    }
    uint32 soonest = Window::NEVER;
    for (std::size_t i = 0; i < store.bigCount; ++i)
        soonest = std::min(soonest, bot->GetSpellHistory()->GetRemainingCooldown(store.big[i]));
    return soonest;
}

// The enemies the bot is shown join the list and stay on it
void NoteFoes(PlayerbotAI* botAI, Battleground* match, Store& store, Reader& reader)
{
    Player* const bot = reader.bot;
    for (auto const& [guid, player] : match->GetPlayers())
    {
        if (!player || !player->IsInWorld() || !player->IsInMap(bot) || player->GetBgTeamId() == bot->GetBgTeamId())
            continue;
        auto const end = store.foes.begin() + store.foeCount;
        auto foe = std::find_if(store.foes.begin(), end,
                                [player](Store::Foe const& f) { return f.guid == player->GetGUID(); });
        bool const shown = EnemyPicture::Shown(bot, player);
        if (foe == end)
        {
            if (!shown || store.foeCount == store.foes.size())
            {
                reader.unseen += player->IsAlive() ? 1 : 0;
                continue;
            }
            *foe = Store::Foe{player->GetGUID(), player->getClass(), true};
            ++store.foeCount;
        }
        // A death is told to everybody in an arena
        foe->alive = player->IsAlive();
        reader.enemy[foe - store.foes.begin()] = shown ? player : nullptr;
    }
    reader.enemyCount = store.foeCount;
}

void Read(PlayerbotAI* botAI, Battleground* match, Store& store, uint32 nowMs)
{
    PerfMonitorOperation* const pmo = sPerfMonitor.start(PERF_MON_TOTAL, "TeamRead::Read");
    Reader reader{botAI, botAI->GetBot()};
    reader.own[reader.ownCount++] = reader.bot;
    for (Player* const member : ReachRule::MembersInReach(reader.bot))
        if (member != reader.bot && reader.ownCount < reader.own.size())
            reader.own[reader.ownCount++] = member;
    NoteFoes(botAI, match, store, reader);
    reader.about = store.state.unit;
    reader.nowMs = nowMs;
    reader.ReadRoles(store);

    Rules::Facts facts;
    facts.enemy.unseen = reader.unseen;
    bool blows = false;
    for (std::size_t i = 0; i < reader.ownCount; ++i)
    {
        facts.own.Add(reader.Read(store, i, true));
        blows = blows || (reader.own[i]->IsAlive() && Live::Of(botAI, reader.own[i]).loss.measured);
    }
    for (std::size_t i = 0; i < reader.enemyCount; ++i)
    {
        Rules::Member member;
        if (reader.enemy[i])
            member = reader.Read(store, i, false);
        member.unit = store.foes[i].guid.GetRawValue();
        member.alive = store.foes[i].alive;
        facts.enemy.Add(member);
        blows = blows || (reader.enemy[i] && member.alive && Live::Of(botAI, reader.enemy[i]).loss.measured);
    }
    if (blows && !store.contact)
    {
        store.contact = true;
        store.contactMs = nowMs;
    }
    facts.contact = store.contact;
    facts.contactAgeMs = store.contact ? nowMs - store.contactMs : 0;

    Rules::State const last = store.state;
    store.race = Rules::RaceOf(facts);
    store.state = Rules::PhaseOf(last, facts, nowMs);
    WindowRules::Window const lastWindow = store.window;
    store.nextOwnMs = NextOwnMs(reader.bot, store);
    store.window = WindowRules::WindowOf(lastWindow, facts.own, facts.enemy, !store.nextOwnMs, nowMs);
    store.shutOutS = 0.0f;
    for (Rules::Member const& member : facts.enemy)
        if (store.window.shutOut && member.unit == store.window.shutOut)
            store.shutOutS = member.heldS;
    if (store.window.open != lastWindow.open || store.window.victim != lastWindow.victim)
        MatchTrace::OnTeamWindow(reader.bot, store.window.open,
                                 ObjectGuid(store.window.open ? store.window.victim : lastWindow.victim),
                                 store.window.points, store.window.why);
    store.readMs = nowMs;
    store.read = true;
    if (!last.any || store.state.phase != last.phase)
        MatchTrace::OnTeamPhase(reader.bot, static_cast<uint8>(store.state.phase), ObjectGuid(store.state.unit),
                                store.race.known ? store.race.own.inS : -1.0f,
                                store.race.known ? store.race.enemy.inS : -1.0f);
    if (pmo)
        pmo->finish();
}

// The store of the running arena, read when it is due; nullptr outside of one
Store* Current(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    Battleground* const match = ArenaOf(bot);
    if (!match)
        return nullptr;
    if (!botAI->teamRead)
        botAI->teamRead = std::make_unique<Store>();
    Store& store = *botAI->teamRead;
    if (store.instanceId != bot->GetInstanceId())
    {
        store = Store{};
        store.instanceId = bot->GetInstanceId();
    }
    uint32 const nowMs = getMSTime();
    if (!store.read || nowMs - store.readMs >= READ_MS)
        Read(botAI, match, store, nowMs);
    return &store;
}

TacticCounter TimeCounterOf(Rules::Phase phase)
{
    switch (phase)
    {
        case Rules::Phase::Opening:
            return TacticCounter::TrOpeningMs;
        case Rules::Phase::Push:
            return TacticCounter::TrPushMs;
        case Rules::Phase::Hold:
            return TacticCounter::TrHoldMs;
        case Rules::Phase::Even:
            break;
    }
    return TacticCounter::TrEvenMs;
}

bool Free(Player const* bot) { return bot->IsAlive() && !bot->HasUnitState(UNIT_STATE_LOST_CONTROL); }

// Whether the mates that are free too read the same
void CountAgreement(PlayerbotAI* botAI, Store const& store)
{
    Player* const bot = botAI->GetBot();
    if (!Free(bot))
        return;
    for (Player* const member : ReachRule::MembersInReach(bot))
    {
        PlayerbotAI* const memberAI = member != bot && Free(member) ? GET_PLAYERBOT_AI(member) : nullptr;
        if (!memberAI || !memberAI->teamRead || !memberAI->teamRead->read ||
            memberAI->teamRead->instanceId != store.instanceId)
            continue;
        botAI->CountTactic(TacticCounter::TrPairs);
        if (memberAI->teamRead->state.phase == store.state.phase)
            botAI->CountTactic(TacticCounter::TrSame);
        // Whether a mate reads the same chance, and on the same victim
        WindowRules::Window const& other = memberAI->teamRead->window;
        if (!store.window.open && !other.open)
            continue;
        botAI->CountTactic(TacticCounter::TrWindowPairs);
        if (store.window.victim == other.victim)
            botAI->CountTactic(TacticCounter::TrWindowSame);
    }
}
}  // namespace

Rules::Phase PhaseOf(PlayerbotAI* botAI)
{
    Store const* const store = Current(botAI);
    return store ? store->state.phase : Rules::Phase::Even;
}

Window WindowOf(PlayerbotAI* botAI)
{
    Window window;
    Store const* const store = Current(botAI);
    if (!store)
        return window;
    window.open = store->window.open;
    window.victim = ObjectGuid(store->window.victim);
    window.shutOut = ObjectGuid(store->window.shutOut);
    window.lockVictim = store->window.lockVictim;
    window.why = store->window.why;
    window.openMs = window.open ? getMSTime() - store->window.sinceMs : 0;
    window.nextOwnMs = store->nextOwnMs;
    return window;
}

void Tick(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (!bot->IsAlive() || !ArenaOf(bot))
        return;
    Store* const store = Current(botAI);
    bool const known = store->counted.any;
    if (known && store->readMs == store->counted.readMs)
        return;
    Store::Counted const before = store->counted;
    store->counted = Store::Counted{true, store->readMs, store->state, store->window, store->shutOutS};

    Rules::State const& last = before.state;
    Rules::State const& now = store->state;
    uint32 const passedMs = known ? std::min<uint32>(store->readMs - before.readMs, 2 * READ_MS) : 0;
    botAI->CountTactic(TimeCounterOf(last.phase), passedMs);

    bool const enemyDied = known && now.enemyDead > last.enemyDead;
    bool const ownDied = known && now.ownAlive < last.ownAlive;
    if (now.phase == Rules::Phase::Push && (!known || last.phase != Rules::Phase::Push))
    {
        botAI->CountTactic(TacticCounter::TrPushes);
        store->pushPaid = false;
    }
    if (known && last.phase == Rules::Phase::Push && enemyDied && !store->pushPaid)
    {
        botAI->CountTactic(TacticCounter::TrPushKills);
        store->pushPaid = true;
    }
    if (known && last.phase == Rules::Phase::Push && now.phase != Rules::Phase::Push && !store->pushPaid)
    {
        botAI->CountTactic(TacticCounter::TrPushFails);
        store->failedMs = std::max<uint32>(store->readMs, 1);
    }
    if (store->failedMs && store->readMs - store->failedMs > PRICE_MS)
        store->failedMs = 0;
    if (store->failedMs && ownDied)
    {
        botAI->CountTactic(TacticCounter::TrPushPrice);
        store->failedMs = 0;
    }
    WindowRules::Window const& was = before.window;
    if (known && was.open)
    {
        botAI->CountTactic(TacticCounter::TrWindowMs, passedMs);
        if (before.shutOutS > 0.0f)
            botAI->CountTactic(TacticCounter::TrWindowHeldMs, passedMs);
        if (bot->GetTarget().GetRawValue() == was.victim)
            botAI->CountTactic(TacticCounter::TrWindowOnMs, passedMs);
        for (std::size_t i = 0; i < store->foeCount; ++i)
            if (store->foes[i].guid.GetRawValue() == was.victim && !store->foes[i].alive)
                botAI->CountTactic(TacticCounter::TrWindowKills);
    }
    if (store->window.open && !(known && was.open))
        botAI->CountTactic(TacticCounter::TrWindows);
    CountAgreement(botAI, *store);
}
}  // namespace TeamRead
