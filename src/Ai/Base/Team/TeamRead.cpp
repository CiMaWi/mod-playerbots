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
#include "BotSkill.h"
#include "CombatTarget.h"
#include "ControlStrategy.h"
#include "EnemyPicture.h"
#include "Group.h"
#include "GroupIntentsBot.h"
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
#include "SplitMix64.h"
#include "Steering.h"
#include "Timer.h"
#include "Tune.h"

namespace TeamRead
{
namespace
{
namespace Rules = TeamReadRules;

constexpr float HEAL_YARDS = 40.0f;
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
        return std::any_of(buffs.begin(), buffs.end(), [player](Buff const& buff)
                           { return player->HasAura(buff.spell, buff.own ? player->GetGUID() : ObjectGuid::Empty); });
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
    std::array<bool, Rules::MEMBERS_MAX> ownHeals{};  // read once: a role costs a walk over talents or habits
    std::array<bool, Rules::MEMBERS_MAX> enemyHeals{};
    std::uint64_t about = 0;  // the unit the last phase was about
    uint32 nowMs = 0;

    bool Heals(Player* player, bool mate) const
    {
        return mate ? PlayerbotAI::IsHeal(player)
                    : EnemyPicture::StyleOf(botAI, player) == EnemyPictureRules::Style::Healer ||
                          EnemyPicture::HealsSeen(botAI, player).friendSeen;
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
        for (std::size_t i = 0; i < enemyCount; ++i)
        {
            Store::Foe& foe = store.foes[i];
            if (enemy[i] && (!foe.known || nowMs - foe.knownMs >= KNOWN_MS))
                Know(foe, enemy[i]);
            enemyHeals[i] = enemy[i] && foe.heals;
        }
    }

    // What moves slowly and costs a walk over habits
    void Know(Store::Foe& foe, Player* player) const
    {
        foe.known = true;
        foe.knownMs = nowMs;
        foe.heals = Heals(player, false);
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

        Live::HealedReading const live = Live::Of(botAI, player);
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
        bool const danger = member.known && member.liveS < Rules::Numbers{}.horizonS;
        // The race asks for the defence of a unit in danger and of the one the phase is about
        if (danger || member.unit == about)
            member.defended = Defended(player);
        // Only a unit in danger is worth the look for its healer
        if (danger)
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
};

// The enemies the bot is shown join the list and stay on it
// (`match`; for a test's pair in the open, which has none, those the bot fights)
void NoteFoes(PlayerbotAI* botAI, Battleground* match, Store& store, Reader& reader)
{
    Player* const bot = reader.bot;
    // Who left the match is no longer among its players and counts as dead
    for (std::size_t i = 0; i < store.foeCount; ++i)
        store.foes[i].alive = false;
    std::vector<Player*> players;
    if (match)
    {
        for (auto const& [guid, player] : match->GetPlayers())
            if (player && player->GetBgTeamId() != bot->GetBgTeamId())
                players.push_back(player);
    }
    else
        for (ObjectGuid const& guid : botAI->GetAiObjectContext()->GetValue<GuidVector>("fight enemies")->Get())
            if (Player* const player = ObjectAccessor::GetPlayer(*bot, guid))
                players.push_back(player);
    for (Player* const player : players)
    {
        if (!player->IsInWorld() || !player->IsInMap(bot))
            continue;
        auto const end = store.foes.begin() + store.foeCount;
        auto foe = std::find_if(store.foes.begin(), end,
                                [player](Store::Foe const& f) { return f.guid == player->GetGUID(); });
        bool const shown = EnemyPicture::Shown(bot, player);
        if (foe == end)
        {
            if (!shown || store.foeCount == store.foes.size())
                continue;
            *foe = Store::Foe{player->GetGUID(), true};
            ++store.foeCount;
        }
        // A death is told to everybody in an arena
        foe->alive = player->IsAlive();
        reader.enemy[foe - store.foes.begin()] = shown ? player : nullptr;
    }
    reader.enemyCount = store.foeCount;
}

// VA11: a person is in the team, a mate that is no healer could strike the enemy, and none does
bool AloneOn(Reader const& reader, ObjectGuid enemy)
{
    bool person = false;
    bool could = false;
    for (std::size_t i = 0; i < reader.ownCount; ++i)
    {
        Player* const mate = reader.own[i];
        if (mate == reader.bot || !mate->IsAlive())
            continue;
        person = person || IsPerson(mate);
        if (reader.ownHeals[i])
            continue;
        if (GroupIntents::FoughtBy(reader.bot, mate) == enemy)
            return false;
        could = true;
    }
    return person && could;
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
    // In the open a fight begins with a blow
    bool blows = !match && !reader.bot->GetCombatManager().GetPvPCombatRefs().empty();
    for (std::size_t i = 0; i < reader.ownCount; ++i)
    {
        facts.own.Add(reader.Read(store, i, true));
        blows = blows || (reader.own[i]->IsAlive() && Live::Unhealed(botAI, reader.own[i]).loss.measured);
    }
    for (std::size_t i = 0; i < reader.enemyCount; ++i)
    {
        Store::Foe const& foe = store.foes[i];
        Rules::Member const member = reader.enemy[i] ? reader.Read(store, i, false)
                                                     : Rules::Unseen(foe.guid.GetRawValue(), foe.alive, foe.heals);
        facts.enemy.Add(member);
        blows = blows || (reader.enemy[i] && member.alive && Live::Unhealed(botAI, reader.enemy[i]).loss.measured);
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
    facts.alone = store.race.enemy.known && AloneOn(reader, ObjectGuid(store.race.enemy.unit));
    store.state = Rules::PhaseOf(last, facts, nowMs);
    store.readMs = nowMs;
    store.read = true;
    if (!last.any || store.state.phase != last.phase)
        MatchTrace::OnTeamPhase(reader.bot, static_cast<uint8>(store.state.phase), ObjectGuid(store.state.unit),
                                store.race.known ? store.race.own.inS : -1.0f,
                                store.race.known ? store.race.enemy.inS : -1.0f);
    if (pmo)
        pmo->finish();
}

// The store of the running arena (or a test's pair in the open), read when it is due; nullptr outside of one
Store* Current(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    Battleground* const match = ArenaOf(bot);
    if (!match && (bot->InArena() || !bot->IsInWorld() || !SetsUpHere(botAI)))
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

// An enemy or a mate for the set-up, read anew: a hold is a matter of half a second
Rules::Member SetupMember(Player* player, bool heals)
{
    Rules::Member member;
    member.unit = player->GetGUID().GetRawValue();
    member.healer = heals;
    member.alive = player->IsAlive();
    if (!member.alive)
        return member;
    member.health = player->GetHealthPct() / 100.0f;
    // A silence takes the controls of who casts them by mana, too
    member.heldS = HeldS(player, heals || player->getPowerType() == POWER_MANA);
    return member;
}

// The teams are two against two and the bot knows both enemies; false: no set-up
bool SetupFacts(PlayerbotAI* botAI, Store const& store, uint32 nowMs, SetupRules::Facts& facts)
{
    using GroupClaims::Intent;
    Player* const bot = botAI->GetBot();
    std::array<Player*, SetupRules::PAIR> own{bot, nullptr};
    for (Player* const member : ReachRule::MembersInReach(bot))
        if (member != bot)
            own[1] = member;
    if (!own[1] || store.foeCount != SetupRules::PAIR || store.foes[0].heals == store.foes[1].heals)
        return false;
    facts.ownCount = facts.enemyCount = SetupRules::PAIR;
    facts.contactAgeS = store.contact ? static_cast<float>(nowMs - store.contactMs) / 1000.0f : -1.0f;

    std::array<Player*, SetupRules::PAIR> enemy{};
    Player* healer = nullptr;
    for (std::size_t i = 0; i < enemy.size(); ++i)
    {
        Store::Foe const& foe = store.foes[i];
        Player* const player = ObjectAccessor::GetPlayer(*bot, foe.guid);
        bool const shown = player && EnemyPicture::Shown(bot, player);
        facts.enemy[i] = shown ? SetupMember(player, foe.heals)
                               : Rules::Unseen(foe.guid.GetRawValue(), player && player->IsAlive(), foe.heals);
        if (!facts.enemy[i].alive)
            return false;
        if (!shown)
            continue;
        enemy[i] = player;
        facts.enemy[i].defended = Defended(player);
        if (foe.heals)
            healer = player;
    }

    for (std::size_t i = 0; i < own.size(); ++i)
    {
        Player* const player = own[i];
        auto const end = store.mates.begin() + store.mateCount;
        auto const known = std::find_if(store.mates.begin(), end,
                                        [player](Store::Mate const& m) { return m.guid == player->GetGUID(); });
        SetupRules::Own& one = facts.own[i];
        one.member = SetupMember(player, known != end && known->heals);
        if (!one.member.alive)
            return false;
        Live::HealedReading const live = Live::Of(botAI, player);
        one.member.known = live.known;
        one.member.liveS = live.liveS;
        one.attacked = std::any_of(enemy.begin(), enemy.end(),
                                   [player](Player* foe) { return foe && Live::AimedAt(foe) == player; });
        one.person = IsPerson(player);
        one.goes = GroupIntents::GoalOf(player, Intent::Hold) != nullptr;
        if (uint32 const most = player->GetMaxPower(POWER_MANA))
            one.mana = static_cast<float>(player->GetPower(POWER_MANA)) / static_cast<float>(most);
        one.fights = GroupIntents::FoughtBy(bot, player).GetRawValue();
        GroupClaims::Goal const* const burst = GroupIntents::GoalOf(player, Intent::Burst);
        if (burst && burst->unit == one.fights)
            one.burstAgeS = static_cast<float>(nowMs - burst->sinceMs) / 1000.0f;
        one.sees = healer && Steering::SeesToAct(player, healer);
        one.yards = healer ? player->GetDistance(healer) : SetupRules::NEVER_S;
    }
    if (healer)
        for (std::size_t i = 0; i < own.size(); ++i)
            if (!facts.own[i].person)
                CcSetupControls(botAI, own[i], healer, facts.own[1 - i].fights == healer->GetGUID().GetRawValue(),
                                facts.own[i]);

    // One draw by Teamwork for each set-up
    constexpr std::uint64_t SETUP_SALT = 0xD192E819D6EF5218ULL;
    std::uint64_t const key =
        SetupRules::DrawKey(store.foes[store.foes[0].heals ? 0 : 1].guid.GetCounter(), nowMs) ^ SETUP_SALT;
    facts.thought = botAI->IsSkillExempt() || SplitMix64(SplitMix64(key) ^ bot->GetGUID().GetCounter()) % 100 >=
                                                  botAI->GetBotSkill().GetSkillNoticeMissPercent();
    return true;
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
    }
}
// The match trace's row of the second answer, when its moment, its control or its agreement with the first changes
void TraceSetup(Player* bot, Store& store, SetupRules::Facts const& facts)
{
    SetupRules::Call const& whom = store.setup.whom;
    int const row = whom.control != SetupRules::NO_CONTROL ? facts.own[0].controls[whom.control].row : -1;
    Store::Traced const now{whom.moment, row, whom.moment == store.setup.call.moment};
    Store::Traced& last = store.traced;
    if (now.moment == last.moment && now.row == last.row && now.same == last.same)
        return;
    last = now;
    MatchTrace::OnSetup(bot, static_cast<uint8>(now.moment), now.row, whom.walk, now.same);
}

// By class: what a healer heals with and what it strikes with. A druid in the tree has no strike
struct MainSpells
{
    char const* heal = nullptr;
    char const* strike = nullptr;
};

MainSpells MainSpellsOf(Player const* bot)
{
    switch (bot->getClass())
    {
        case CLASS_PALADIN:
            return {"holy light", "judgement of light"};
        case CLASS_PRIEST:
            return {"flash heal", "smite"};
        case CLASS_SHAMAN:
            return {"lesser healing wave", "lightning bolt"};
        default:
            return {};
    }
}

uint32 SpellOf(PlayerbotAI* botAI, char const* name)
{
    return name ? botAI->GetAiObjectContext()->GetValue<uint32>("spell id", name)->Get() : 0;
}
}  // namespace

bool SetsUpHere(PlayerbotAI* botAI)
{
    return botAI->GetBot()->InArena() || Tune::Value(botAI, Tune::Key::SetupWalk, false);
}

Store* Of(PlayerbotAI* botAI) { return ArenaOf(botAI->GetBot()) ? Current(botAI) : nullptr; }

Setup const* SetupOf(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    Group const* const group = bot->GetGroup();
    if (!group || group->GetMembersCount() != SetupRules::PAIR)
        return nullptr;
    Store* const store = Current(botAI);
    if (!store)
        return nullptr;
    uint32 const nowMs = getMSTime();
    if (store->setupRead && nowMs - store->setupMs < SETUP_MS)
        return &store->setup;

    PerfMonitorScope const scope(sPerfMonitor.acquire(PERF_MON_TOTAL, "TeamRead::SetupOf"));
    store->setupRead = true;
    store->setupMs = nowMs;
    store->setup = Setup{};
    SetupRules::Facts facts;
    if (SetupFacts(botAI, *store, nowMs, facts))
    {
        store->setup.whom = SetupRules::Evaluate(facts, 0);
        store->setup.call = Tune::Value(botAI, Tune::Key::SetupWalk, true)
                                ? store->setup.whom
                                : SetupRules::Evaluate(facts, 0, SetupRules::InReach());
    }
    TraceSetup(bot, *store, facts);
    SetupRules::Call const& call = store->setup.call;
    if (call.control != SetupRules::NO_CONTROL)
        store->setup.row = facts.own[0].controls[call.control].row;
    // Only HoldNow is acted on: a goal for more would keep the mate from his own
    if (call.moment == SetupRules::Moment::HoldNow)
        GroupIntents::WriteHold(botAI, ObjectAccessor::GetUnit(*bot, ObjectGuid(call.healer)));
    else if (facts.own[0].goes)
        GroupIntents::WriteHold(botAI, nullptr);
    return &store->setup;
}

ObjectGuid StrikeVictim(PlayerbotAI* botAI)
{
    Player* const bot = botAI->GetBot();
    if (!bot->InArena() || !Tune::Value(botAI, Tune::Key::SetupStrike, true) || !PlayerbotAI::IsHeal(bot))
        return ObjectGuid::Empty;
    Setup const* const setup = SetupOf(botAI);
    return setup && setup->call.moment == SetupRules::Moment::Strike ? ObjectGuid(setup->call.victim)
                                                                     : ObjectGuid::Empty;
}

bool StrikesAlong(PlayerbotAI* botAI)
{
    ObjectGuid const victim = StrikeVictim(botAI);
    if (!victim)
        return false;
    Player* const bot = botAI->GetBot();
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit const* const target = context->GetValue<Unit*>("current target")->Get();
    SpellInfo const* const heal = sSpellMgr->GetSpellInfo(SpellOf(botAI, MainSpellsOf(bot).heal));
    if (!heal)
        return false;
    SetupRules::Striker striker;
    striker.strikes = true;
    striker.onVictim = target && target->GetGUID() == victim;
    striker.worst = static_cast<float>(context->GetValue<uint8>("health", "party member to heal")->Get()) / 100.0f;
    striker.medium = static_cast<float>(sPlayerbotAIConfig.MediumHealth) / 100.0f;
    striker.mana = static_cast<float>(bot->GetPower(POWER_MANA));
    striker.healCost = static_cast<float>(heal->CalcPowerCost(bot, heal->GetSchoolMask()));
    return SetupRules::StrikesAlong(striker);
}

bool StrikeGoes(PlayerbotAI* botAI)
{
    if (!StrikesAlong(botAI))
        return false;
    uint32 const strike = SpellOf(botAI, MainSpellsOf(botAI->GetBot()).strike);
    Unit* const victim = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    return strike && botAI->CanCastSpell(strike, victim);
}

bool IsPerson(Player* player) { return IsRealPlayer(player) || IsSelfBot(player); }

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
    store->counted = Store::Counted{true, store->readMs, store->state};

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
    CountAgreement(botAI, *store);
}
}  // namespace TeamRead
