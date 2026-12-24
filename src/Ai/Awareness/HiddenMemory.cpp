/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "HiddenMemory.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>
#include <span>
#include <vector>

#include "AiObjectContext.h"
#include "ArenaInterrupt.h"
#include "Awareness.h"
#include "AwarenessStore.h"
#include "BotTactics.h"
#include "CellImpl.h"
#include "EventLog.h"
#include "EventWanted.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroupPurposeMgr.h"
#include "Log.h"
#include "NamedPlaceRules.h"
#include "NaturalTurn.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "ReachRule.h"
#include "Spell.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Timer.h"
#include "WorldPvp.h"

namespace HiddenMemory
{
struct Store
{
    HiddenRules::Memory memory;
    std::uint32_t mapId = 0;
    std::uint32_t instanceId = 0;
    std::uint32_t lastStepMs = 0;
    std::uint32_t nextStepMs = 0;
    std::uint32_t nextListMs = 0;
    std::uint32_t nextLearnMs = 0;
    bool met = false;              // the last list met an enemy player in the fight: the work goes on
    HiddenRules::EnemyKey target;  // the bot's selection at the last step
    HiddenRules::EnemyKey duel;    // its opponent at the last step
    HiddenSearch::Search search;
    HiddenSearch::Guard guard;
};

void Free::operator()(Store* store) const { delete store; }

namespace
{
using HiddenRules::Change;
using HiddenRules::EnemyKey;
using HiddenRules::Hide;
using HiddenRules::Look;
using HiddenRules::Sample;
using HiddenRules::What;

constexpr float SIGHT_YARDS = 100.0f;  // the picture's; also how far a call reaches
constexpr float CAST_YARDS = 60.0f;
constexpr std::uint32_t LIST_MS = 1000;
constexpr std::size_t REFERENCES_MAX = 16;
constexpr std::size_t LOOKS_MAX = 2 * HiddenRules::WATCH_MAX + HiddenRules::RECORDS_MAX;
constexpr std::uint32_t SPELL_SHADOWMELD = 58984;

// The looks of one step and their enemies; a pointer lives no longer than the step
struct Step
{
    std::array<Look, LOOKS_MAX> looks;
    std::array<Player*, LOOKS_MAX> enemies{};
    std::size_t count = 0;

    bool Has(EnemyKey key) const
    {
        for (std::size_t i = 0; i < count; ++i)
            if (looks[i].key == key)
                return true;
        return false;
    }
    std::span<Look const> Looks() const { return {looks.data(), count}; }
};

EnemyKey KeyOf(ObjectGuid guid) { return EnemyKey::Of(guid.GetRawValue()); }

bool Due(std::uint32_t atMs, std::uint32_t nowMs) { return static_cast<std::int32_t>(nowMs - atMs) >= 0; }

PerformanceData* Meter(char const* name)
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, name) : nullptr;
}

// Another player may fight this one now, by the flags every client shows
bool InPvp(Player* player) { return player->IsPvP() || player->IsFFAPvP() || player->InBattleground(); }

// The two may fight each other. Only for an enemy the bot perceives
bool Attackable(Player* bot, Player* enemy)
{
    bool const duel = bot->duel && bot->duel->Opponent == enemy;
    return (duel || InPvp(bot)) && bot->IsValidAttackTarget(enemy);
}

bool CanHide(Player const* player) { return HiddenRules::CanHide(player->getClass(), player->getRace()); }

Hide HideOf(SpellInfo const* info)
{
    if (info->SpellFamilyName == SPELLFAMILY_ROGUE && (info->SpellFamilyFlags[0] & SPELLFAMILYFLAG_ROGUE_VANISH))
        return Hide::Vanish;
    if (info->Id == SPELL_SHADOWMELD)
        return Hide::Meld;
    if (info->HasAura(SPELL_AURA_MOD_STEALTH))
        return Hide::Stealth;
    return info->HasAura(SPELL_AURA_MOD_INVISIBILITY) ? Hide::Invisible : Hide::None;
}

void Write(Player* bot, Change const& change)
{
    if (change.what == What::None || !EventLog::Wanted(EventLog::EventType::Hidden))
        return;
    if (change.what == What::Made)
    {
        using HiddenRules::Source;
        char const* const word = change.source == Source::Saw    ? "made saw"
                                 : change.source == Source::Told ? "made told"
                                                                 : "made unseen";
        WorldLogFormat::Place const place{bot->GetMapId(), bot->GetZoneId(), bot->GetAreaId(), change.x, change.y};
        EventLog::EmitAt(bot->GetGUID().GetCounter(), place, EventLog::EventType::Hidden, word, change.playerClass,
                         change.ms);
        return;
    }
    static constexpr std::array<char const*, static_cast<std::size_t>(What::Count)> ENDS{
        "", "", "found", "dead", "empty", "lapsed", "gone", "replaced", "cleared"};
    EventLog::Emit(bot, EventLog::EventType::Hidden, ENDS[static_cast<std::size_t>(change.what)], change.playerClass,
                   change.ms / 100);
}

// The picture's next reader fills it anew: it would show an enemy that hid, or miss one that came back
void StalePicture(PlayerbotAI* botAI, std::uint32_t nowMs)
{
    if (botAI->awareness)
        botAI->awareness->picture.builtMs = nowMs - AwarenessRules::FRESH_OUTSIDE_MS - 1;
}

// The two values that keep guids over time; their readers take the live place of each
void ResetLists(PlayerbotAI* botAI)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    context->GetValue<GuidVector>("attackers")->Reset();
    context->GetValue<GuidVector>("fight enemies")->Reset();
}

void ClearAll(Player* bot, Store& store, std::uint32_t nowMs)
{
    for (HiddenRules::Record const& record : store.memory.records)
        Write(bot, HiddenRules::EndOf(record, What::Cleared, nowMs));
    HiddenRules::Clear(store.memory);
}

// The bot's store, made at need; emptied when the bot has changed its map since
Store& StoreOn(PlayerbotAI* botAI, Player* bot, std::uint32_t nowMs)
{
    bool const made = !botAI->hidden;
    if (made)
        botAI->hidden.reset(new Store);
    Store& store = *botAI->hidden;
    if (made || store.mapId != bot->GetMapId() || store.instanceId != bot->GetInstanceId())
    {
        ClearAll(bot, store, nowMs);
        store = Store{};
        store.mapId = bot->GetMapId();
        store.instanceId = bot->GetInstanceId();
        store.lastStepMs = store.nextStepMs = store.nextListMs = store.nextLearnMs = nowMs;
    }
    botAI->AddWork(BotWork::Hidden);
    return store;
}

// Of an enemy that is not perceived nothing but its key goes in
Look LookAt(Player* bot, Player* enemy, EnemyKey key, EnemyKey lastTarget)
{
    Look look;
    look.key = key;
    look.framed = bot->InArena() || key == KeyOf(bot->GetTarget()) || key == lastTarget;
    if (!enemy || !Perceives(bot, enemy))
        return look;
    look.perceived = true;
    look.dead = !enemy->IsAlive();
    look.stealthed = enemy->HasStealthAura();
    look.front = bot->HasInArc(std::numbers::pi_v<float>, enemy);
    look.fights = bot->GetCombatManager().GetPvPCombatRefs().contains(enemy->GetGUID());
    look.playerClass = enemy->getClass();
    look.race = enemy->getRace();
    look.level = enemy->GetLevel();
    look.yards = bot->GetExactDist(enemy);
    return look;
}

// The second question, only of an enemy that is perceived; the sample is of this very moment
void AskRay(Look& look, Player* bot, Player* enemy, std::uint32_t nowMs)
{
    look.rayed = true;
    look.inSight = bot->IsWithinLOSInMap(enemy);
    if (!look.inSight)
        return;
    look.at = {enemy->GetPositionX(),
               enemy->GetPositionY(),
               enemy->GetPositionZ(),
               enemy->GetOrientation(),
               enemy->isMoving(),
               enemy->GetHealthPct(),
               nowMs};
}

#ifdef ACORE_DEBUG
// Asked where a sample is written, by the engine's strict question and not by Perceives; no rule reads it. The second
// number must stay 0
void CheckSample(Player* bot, Player* enemy, HiddenRules::Memory& memory, EnemyKey key, std::uint32_t nowMs)
{
    static std::atomic<std::uint64_t> samples{0};
    static std::atomic<std::uint64_t> unlawful{0};
    HiddenRules::Watch const* const watch = HiddenRules::FindWatch(memory, key);
    if (!watch || !watch->hasLast || watch->last.ms != nowMs)
        return;
    bool const shown = enemy && (bot->CanSeeOrDetect(enemy, false, true) || bot->HaveAtClient(enemy));
    bool const lawful = shown && bot->IsWithinLOSInMap(enemy);
    std::uint64_t const count = samples.fetch_add(1, std::memory_order_relaxed) + 1;
    std::uint64_t const bad = unlawful.fetch_add(lawful ? 0 : 1, std::memory_order_relaxed) + (lawful ? 0 : 1);
    if (!lawful)
        LOG_ERROR("playerbots", "Hidden check: {} took an unlawful sample; {} samples, {} unlawful", bot->GetName(),
                  count, bad);
    else if (count % 1024 == 0)
        LOG_INFO("playerbots", "Hidden check: {} samples, {} unlawful", count, bad);
}
#else
void CheckSample(Player*, Player*, HiddenRules::Memory&, EnemyKey, std::uint32_t) {}
#endif

// Once a second: whom to watch from now on. A new one is asked first, and only what is shown is read of it
void ListNew(PlayerbotAI* botAI, Player* bot, Store& store, Step& step, std::uint32_t nowMs)
{
    auto const offer = [&](Player* enemy)
    {
        if (!enemy || enemy == bot || step.count == LOOKS_MAX || step.Has(KeyOf(enemy->GetGUID())))
            return;
        if (!Perceives(bot, enemy) || !CanHide(enemy) || !enemy->IsAlive() || !Attackable(bot, enemy))
            return;
        step.enemies[step.count] = enemy;
        step.looks[step.count++] = LookAt(bot, enemy, KeyOf(enemy->GetGUID()), store.target);
    };
    store.met = false;
    offer(ObjectAccessor::GetPlayer(*bot, bot->GetTarget()));
    if (bot->duel)
        offer(bot->duel->Opponent);
    std::size_t references = 0;
    for (auto const& [guid, reference] : bot->GetCombatManager().GetPvPCombatRefs())
    {
        if (++references > REFERENCES_MAX)
            break;
        Player* const enemy = reference->GetOther(bot)->ToPlayer();
        store.met |= enemy != nullptr;
        offer(enemy);
    }
    Awareness::Store const* const awareness = botAI->awareness.get();
    if (!awareness || !awareness->built ||
        !AwarenessRules::IsFresh(getMSTimeDiff(awareness->picture.builtMs, nowMs), bot->IsInCombat()))
        return;
    for (std::size_t i = 0; i < awareness->picture.count; ++i)
    {
        AwarenessRules::Seen const& seen = awareness->picture.units[i];
        if (seen.type == AwarenessRules::UnitType::Player && seen.side == AwarenessRules::Side::Enemy)
            offer(ObjectAccessor::GetPlayer(*bot, ObjectGuid(seen.guid)));
    }
}

// The bot's own group within reach and alive, itself first
std::vector<Player*> Allies(Player* bot)
{
    std::vector<Player*> allies{bot};
    for (Player* const member : ReachRule::MembersInReach(bot))
        if (member != bot && member->IsAlive() && bot->GetExactDist(member) <= SIGHT_YARDS)
            allies.push_back(member);
    return allies;
}

std::vector<HiddenRules::Mate> MatesOf(std::span<Player* const> allies, bool roles)
{
    std::vector<HiddenRules::Mate> mates;
    mates.reserve(allies.size());
    for (Player* const ally : allies)
        mates.push_back(
            {ally->GetPositionX(), ally->GetPositionY(), ally->GetHealthPct(), roles && PlayerbotAI::IsHeal(ally)});
    return mates;
}

// What a person could have said: the class, and near whom. The enemy's own place only picks that ally
void Tell(Player* bot, Player* enemy, EnemyKey key, Sample const& told, HiddenRules::Memory& memory,
          std::uint32_t nowMs)
{
    HiddenRules::Watch const* const watch = HiddenRules::FindWatch(memory, key);
    std::vector<Player*> const allies = Allies(bot);
    if (!watch || allies.size() < 2)
        return;
    Player const* const ally = allies[HiddenRules::AllyNear(MatesOf(allies, false), {told.x, told.y})];
    HiddenRules::Call const call{
        key,    watch->playerClass, watch->level, ally->GetPositionX(), ally->GetPositionY(), ally->GetPositionZ(),
        told.ms};
    for (Player* const mate : allies)
    {
        PlayerbotAI* const mateAI = mate == bot ? nullptr : GET_PLAYERBOT_AI(mate);
        if (!mateAI || !InPvp(mate) || (enemy && Perceives(mate, enemy)))
            continue;
        Store& store = StoreOn(mateAI, mate, nowMs);
        Write(mate, HiddenRules::Told(store.memory, call, mate->GetGUID().GetCounter(), nowMs));
    }
}

// Where Back and Mate are going; asked only when a place is about to move
HiddenRules::Around AroundOf(Player* bot, HiddenRules::Memory const& memory, std::uint32_t nowMs)
{
    HiddenRules::Around around{{bot->GetPositionX(), bot->GetPositionY()}, false, {}};
    if (!HiddenRules::MovesDue(memory, nowMs))
        return around;
    std::vector<Player*> const allies = Allies(bot);
    std::vector<HiddenRules::Mate> const mates = MatesOf(std::span(allies).subspan(1), true);
    HiddenRules::Sample const& last = memory.records.back().last;
    std::size_t const exposed = HiddenRules::MostExposed(mates, {last.x, last.y});
    around.hasMate = exposed < mates.size();
    if (around.hasMate)
        around.mate = {mates[exposed].x, mates[exposed].y};
    return around;
}

// What the bot would have noticed where it looks: its own eyes and free lines to spots, nothing of the enemy
void Learn(Player* bot, HiddenRules::Memory& memory, std::uint32_t nowMs)
{
    HiddenRules::Eyes const eyes{bot->GetPositionX(),
                                 bot->GetPositionY(),
                                 bot->GetPositionZ(),
                                 bot->GetOrientation(),
                                 bot->GetCombatReach(),
                                 bot->GetLevel(),
                                 bot->m_stealthDetect.GetValue(STEALTH_GENERAL),
                                 bot->HasAuraTypeWithMiscvalue(SPELL_AURA_DETECT_STEALTH, STEALTH_GENERAL)};
    HiddenRules::Cells const cells = HiddenRules::CellsToAsk(memory, eyes, nowMs);
    std::uint8_t clear = 0;
    // IsWithinLOS adds the bot's height to the spot's
    for (std::size_t i = 0; i < cells.count; ++i)
        if (bot->IsWithinLOS(cells.at[i].x, cells.at[i].y, cells.at[i].z - bot->GetCollisionHeight()))
            clear |= static_cast<std::uint8_t>(1u << i);
    if (clear)
        HiddenRules::NotSeen(memory, eyes, cells, clear, nowMs);
}

void NoteSapped(PlayerbotAI* botAI, Player* bot, Player* mate)
{
    std::uint32_t const nowMs = getMSTime();
    Store& store = StoreOn(botAI, bot, nowMs);
    std::uint64_t const raw = mate->GetGUID().GetRawValue();
    if (store.memory.evidence.mate != raw)
        if (EventLog::Wanted(EventLog::EventType::Hidden))
            EventLog::Emit(bot, EventLog::EventType::Hidden, "evidence", mate->getClass());
    HiddenRules::NoteEvidence(store.memory, raw, nowMs);
}

// The duel with it is over: what the bot knew of it goes
void EndDuel(Player* bot, Store& store, std::uint32_t nowMs)
{
    EnemyKey const now = bot->duel && bot->duel->Opponent ? KeyOf(bot->duel->Opponent->GetGUID()) : EnemyKey{};
    if (now == store.duel)
        return;
    if (HiddenRules::Record const* const record = HiddenRules::FindRecord(store.memory, store.duel))
        Write(bot, HiddenRules::EndOf(*record, What::Cleared, nowMs));
    HiddenRules::Clear(store.memory, store.duel);
    store.duel = now;
}

// A bot that starts fights by its enthusiasm begins none by a cast at a guess, and guards against none it has not
// fought
bool MayOpen(PlayerbotAI* botAI, Store const& store, HiddenRules::Record const* record)
{
    return !WorldPvp::StartsByRules(botAI) || (record && record->key == store.duel);
}

// The own search: its landed cast takes places, its channel ends, its next cast wakes the engine
void StepSearch(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs)
{
    HiddenSearch::Search& search = store.search;
    HiddenRules::Record const* const record = HiddenRules::Latest(store.memory);
    if (!search.live && (!record || !botAI->TacticEnabledHere(TacticId::Search)))
        return;
    bool const mayOpen = MayOpen(botAI, store, record);
    bool const channels = search.flying && search.channel;
    Spell const* const channel = channels ? bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) : nullptr;
    bool const runs = channel && channel->GetSpellInfo()->Id == search.spell;
    bool const landed = HiddenSearch::Landed(search, nowMs);
    // A channel that broke before its first hit has shown nothing
    if (landed && (runs || !channels))
        HiddenRules::AreaEmpty(store.memory, search.at.x, search.at.y, search.radius);
    bool const over = HiddenSearch::Step(search, store.memory, SearchSkill(botAI), nowMs, mayOpen);
    if (runs && (landed || over))
        bot->InterruptSpell(CURRENT_CHANNELED_SPELL);
    if (over && EventLog::Wanted(EventLog::EventType::Hidden))
        EventLog::Emit(bot, EventLog::EventType::Hidden, "search over", bot->getClass(), search.made);
    if (HiddenSearch::Due(search, nowMs))
        botAI->Wake();
}

// An enemy the bot sees is in its fight: that one is fought
bool SeesEnemy(PlayerbotAI* botAI)
{
    AiObjectContext* const context = botAI->GetAiObjectContext();
    Unit* const target = context->GetValue<Unit*>("current target")->Get();
    if (Shown(botAI, target) && target->IsAlive())
        return true;
    GuidVector const enemies = context->GetValue<GuidVector>("fight enemies")->Get();
    return std::any_of(enemies.begin(), enemies.end(),
                       [botAI](ObjectGuid guid) { return Shown(botAI, botAI->GetUnit(guid)); });
}

// Whether the guard may move the bot: a leader or the task of a battleground has it elsewhere
bool MayWalkGuard(PlayerbotAI* botAI, Player* bot)
{
    if (bot->InBattleground())
        return bot->InArena();
    Player const* const master = botAI->GetMaster();
    Group const* const group = bot->GetGroup();
    return (!master || master == bot) && !botAI->HasStrategy("stay", BOT_STATE_NON_COMBAT) &&
           (!group || group->GetLeaderGUID() == bot->GetGUID() || GroupPurposeMgr::Instance().ServesPurpose(group));
}

void EndGuard(PlayerbotAI* botAI, Player* bot, HiddenSearch::Guard& guard, std::uint32_t nowMs)
{
    if (EventLog::Wanted(EventLog::EventType::Hidden))
        EventLog::Emit(bot, EventLog::EventType::Hidden, "guard over", 0, (nowMs - guard.sinceMs) / 100);
    // The enemy may be back: nothing holds the bot off a turn to it
    if (guard.turning)
        TurnDirectionEnd(botAI->GetTactics().GetTurnState());
    if (HiddenSearch::StandDown(guard))
        Steering::LeavePlace(botAI, Steering::NamedBy::Guard);
}

// After the search: the bot stands by the teammate the enemy would go for and looks where it may come from
void StepGuard(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs)
{
    using HiddenSearch::Cause;
    HiddenSearch::Guard& guard = store.guard;
    if (!guard.live && store.memory.records.empty() && !store.memory.evidence.mate)
        return;
    bool const able = botAI->TacticEnabledHere(TacticId::Search) && !botAI->IsInVehicle() && !bot->IsMounted() &&
                      !bot->HasStealthAura() && !bot->HasInvisibilityAura();
    bool const mayOpen = MayOpen(botAI, store, HiddenRules::Latest(store.memory));
    Cause const cause =
        able ? HiddenSearch::CauseOf(store.search, store.memory, mayOpen, [botAI] { return SeesEnemy(botAI); })
             : Cause::None;
    if (cause == Cause::None)
    {
        if (guard.live)
            EndGuard(botAI, bot, guard, nowMs);
        return;
    }

    std::vector<Player*> const allies = Allies(bot);
    std::vector<HiddenRules::Mate> const mates = MatesOf(allies, true);
    std::vector<HiddenSearch::Ally> who;
    who.reserve(allies.size());
    for (Player* const ally : allies)
        who.push_back({ally->GetGUID().GetRawValue(), ally->GetOrientation()});
    HiddenSearch::GuardFacts facts;
    facts.bot = {bot->GetPositionX(), bot->GetPositionY()};
    facts.facing = bot->GetOrientation();
    facts.still = !bot->isMoving() && !bot->IsSitState() && !bot->IsNonMeleeSpellCast(false) &&
                  !bot->HasUnitState(UNIT_STATE_CONTROLLED);
    facts.mayWalk = MayWalkGuard(botAI, bot);
    facts.away = guard.named && Steering::PlaceHeld(botAI, Steering::NamedBy::Guard) == NamedPlaceRules::Holding::Away;
    facts.mates = mates;
    facts.allies = who;
    bool const turning = guard.turning;
    HiddenSearch::Post const post = HiddenSearch::Watch(guard, cause, store.memory, mayOpen, facts, nowMs);
    if (post.leaves)
        Steering::LeavePlace(botAI, Steering::NamedBy::Guard);
    if (post.names)
    {
        Steering::NamedPlace place;
        place.spot = allies[post.anchor]->GetPosition();
        place.radius = HiddenSearch::GUARD_YARDS;
        place.hasWatch = post.hasWatch;
        if (HiddenRules::Record const* const record = HiddenSearch::Guarded(store.memory, mayOpen))
            place.watch.Relocate(post.watch.x, post.watch.y, record->disc.z);
        if (Steering::HoldPlace(botAI, Steering::NamedBy::Guard, place))
            HiddenSearch::Named(guard, post, mates[post.anchor], nowMs);
    }
    if (post.turns)
        guard.turning = !botAI->Face(TurnGoal::To(guard.goal), TurnSnapSite::Guard);
    else if (turning)
        TurnDirectionEnd(botAI->GetTactics().GetTurnState());
    if (post.begins && EventLog::Wanted(EventLog::EventType::Hidden))
    {
        // 360: no side is likelier
        std::uint32_t const degrees =
            post.faces ? static_cast<std::uint32_t>(TurnWrap(post.facing) / TURN_RAD_PER_DEG) : 360;
        EventLog::Emit(bot, EventLog::EventType::Hidden, "guard",
                       post.anchor ? allies[post.anchor]->GetGUID().GetCounter() : 0, degrees);
    }
}

void TakeStep(PlayerbotAI* botAI, Player* bot, Store& store, std::uint32_t nowMs)
{
    HiddenRules::Memory& memory = store.memory;
    std::uint32_t const self = bot->GetGUID().GetCounter();
    EndDuel(bot, store, nowMs);

    // Watches and records together; the lookup is by the key, and Perceives decides what may be read of it
    bool const lists = Due(store.nextListMs, nowMs);
    Step step;
    auto const known = [&](EnemyKey key)
    {
        if (step.Has(key))
            return;
        Player* const enemy = ObjectAccessor::GetPlayer(*bot, ObjectGuid(key.RawForWriter()));
        Look const look = LookAt(bot, enemy, key, store.target);
        // It may no longer be fought: the watch ends; a record ends as found
        if (lists && look.perceived && !look.dead && !Attackable(bot, enemy))
        {
            HiddenRules::DropWatch(memory, key);
            if (!HiddenRules::FindRecord(memory, key))
                return;
        }
        step.enemies[step.count] = enemy;
        step.looks[step.count++] = look;
    };
    std::array<EnemyKey, HiddenRules::WATCH_MAX + HiddenRules::RECORDS_MAX> keys;
    std::size_t keyCount = 0;
    for (std::size_t i = 0; i < memory.watchCount; ++i)
        keys[keyCount++] = memory.watches[i].key;
    for (HiddenRules::Record const& record : memory.records)
        keys[keyCount++] = record.key;
    for (std::size_t i = 0; i < keyCount; ++i)
        known(keys[i]);
    if (lists)
    {
        store.nextListMs = nowMs + LIST_MS;
        ListNew(botAI, bot, store, step, nowMs);
    }

    for (std::size_t ray = 0; ray < HiddenRules::RAYS_MAX; ++ray)
    {
        std::size_t const at = HiddenRules::RayFor(memory, step.Looks(), ray, nowMs);
        if (at == step.count)
            break;
        AskRay(step.looks[at], bot, step.enemies[at], nowMs);
    }

    bool lost = false;
    for (Look const& look : step.Looks())
        lost |= HiddenRules::LostNow(memory, look, store.lastStepMs);
    bool changed = lost;
    auto const row = [&](Look const&, Change const& change)
    {
        changed |= change.what != What::None;
        Write(bot, change);
    };
    HiddenRules::SeeAll(memory, step.Looks(), self, nowMs, row);
    for (std::size_t i = 0; i < step.count; ++i)
    {
        Look const& look = step.looks[i];
        // Not of every look: a cast's sample may be of this very millisecond, and its enemy hidden by now
        if (look.inSight)
            CheckSample(bot, step.enemies[i], memory, look.key, nowMs);
        Sample told;
        // A duel is nobody else's
        if (HiddenRules::CallDue(memory, look, nowMs, told) && !(look.key == store.duel))
            Tell(bot, step.enemies[i], look.key, told, memory, nowMs);
    }

    std::array<Change, HiddenRules::CHANGES_MAX> ends{};
    std::size_t const ended = HiddenRules::Advance(memory, AroundOf(bot, memory, nowMs), nowMs, ends);
    for (std::size_t i = 0; i < ended; ++i)
        row({}, ends[i]);
    if (!memory.records.empty() && Due(store.nextLearnMs, nowMs))
    {
        store.nextLearnMs = nowMs + HiddenRules::LEARN_MS;
        Learn(bot, memory, nowMs);
    }
    StepSearch(botAI, bot, store, nowMs);

    if (lost)
        ResetLists(botAI);
    StepGuard(botAI, bot, store, nowMs);
    if (changed)
        StalePicture(botAI, nowMs);
    store.target = KeyOf(bot->GetTarget());
    store.lastStepMs = nowMs;
    store.nextStepMs = nowMs + HiddenRules::SAMPLE_MS;
}
}  // namespace

bool Perceives(Player* bot, Unit* enemy)
{
    return enemy->IsInWorld() && bot->IsInMap(enemy) && bot->CanSeeOrDetect(enemy) &&
           bot->GetExactDist(enemy) <= SIGHT_YARDS;
}

void Meet(PlayerbotAI* botAI, Unit* unit)
{
    Player* const bot = botAI->GetBot();
    Player* const other = unit->ToPlayer();
    if (!other || !InPvp(other))
    {
        // A duel's opponent carries no flag
        if (!other || !bot->duel || bot->duel->Opponent != other)
            return;
    }
    if (other->HasUnitState(UNIT_STATE_STUNNED) && bot->IsAlive() && bot->IsInSameGroupWith(other) &&
        other->HasAuraWithMechanic(1ULL << MECHANIC_SAPPED))
        NoteSapped(botAI, bot, other);
    else if (!(botAI->GetWork() & BotWork::Hidden) && CanHide(other) && Perceives(bot, other) && Attackable(bot, other))
        botAI->AddWork(BotWork::Hidden);
}

void Update(PlayerbotAI* botAI, Player* bot)
{
    std::uint32_t const nowMs = getMSTime();
    if (!bot->IsAlive())
    {
        if (botAI->hidden)
            ClearAll(bot, *botAI->hidden, nowMs);
        botAI->hidden.reset();
        botAI->EndWork(BotWork::Hidden);
        return;
    }
    Store& store = StoreOn(botAI, bot, nowMs);
    if (!Due(store.nextStepMs, nowMs))
        return;
    PerfMonitorScope const scope(Meter("Hidden::Step"));
    TakeStep(botAI, bot, store, nowMs);
    if (store.met || store.memory.watchCount || !store.memory.records.empty() || store.memory.evidence.mate)
        return;
    botAI->hidden.reset();
    botAI->EndWork(BotWork::Hidden);
}

void NoteCast(Player* caster, Spell const* spell)
{
    Hide const hide = HideOf(spell->GetSpellInfo());
    if (hide == Hide::None || !caster->IsInWorld() || !(InPvp(caster) || caster->duel))
        return;
    PerfMonitorScope const scope(Meter("Hidden::Cast"));
    std::uint32_t const nowMs = getMSTime();
    std::vector<Player*> seers;
    Acore::AnyPlayerInObjectRangeCheck check(caster, CAST_YARDS);
    Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(caster, seers, check);
    Cell::VisitObjects(caster, searcher, CAST_YARDS);
    EnemyKey const key = KeyOf(caster->GetGUID());
    for (Player* const seer : seers)
    {
        PlayerbotAI* const botAI = seer == caster ? nullptr : GET_PLAYERBOT_AI(seer);
        if (!botAI || !seer->IsAlive() || !Perceives(seer, caster) || !Attackable(seer, caster))
            continue;
        Look look = LookAt(seer, caster, key, {});
        AskRay(look, seer, caster, nowMs);
        if (!look.inSight)
            continue;
        Store& store = StoreOn(botAI, seer, nowMs);
        HiddenRules::Act(store.memory, look, hide, nowMs);
        CheckSample(seer, caster, store.memory, key, nowMs);
        store.nextStepMs = nowMs;  // the next update sees it gone
    }
}

void NoteAura(Unit* unit, Aura const* aura)
{
    if (aura->GetSpellInfo()->Mechanic != MECHANIC_SAPPED)
        return;
    Player* const sapped = unit->ToPlayer();
    if (!sapped || !sapped->IsInWorld() || !InPvp(sapped))
        return;
    for (Player* const mate : Allies(sapped))
        if (PlayerbotAI* const mateAI = mate == sapped ? nullptr : GET_PLAYERBOT_AI(mate))
            NoteSapped(mateAI, mate, sapped);
}

std::optional<HiddenRules::Recalled> Recall(PlayerbotAI const* botAI, ObjectGuid enemy)
{
    Store const* const store = botAI->hidden.get();
    return store ? HiddenRules::Recall(store->memory, KeyOf(enemy), getMSTime()) : std::nullopt;
}

HiddenRules::Memory const* Read(PlayerbotAI const* botAI)
{
    Store const* const store = botAI->hidden.get();
    return store ? &store->memory : nullptr;
}

HiddenRules::Judged Judge(PlayerbotAI* botAI, Unit* unit)
{
    bool const perceived = !unit->IsControlledByPlayer() || Perceives(botAI->GetBot(), unit);
    return HiddenRules::Judge(Read(botAI), KeyOf(unit->GetGUID()), perceived, getMSTime());
}

bool Shown(PlayerbotAI* botAI, Unit* unit) { return unit && Judge(botAI, unit).by == HiddenRules::Answer::Live; }

bool SearchDue(PlayerbotAI const* botAI)
{
    Store const* const store = botAI->hidden.get();
    return store && HiddenSearch::Due(store->search, getMSTime());
}

HiddenSearch::Skill SearchSkill(PlayerbotAI* botAI)
{
    BotTactics& tactics = botAI->GetTactics();
    if (tactics.HasFullSkillAbility())
        return HiddenSearch::SkillOf(0, 0);
    ReactionParams const& reaction = sPlayerbotAIConfig.NaturalReaction;
    std::uint32_t const noticeMs =
        ArenaInterrupt::HoldReactionMs(tactics.GetReactionState(), tactics.GetReactionTypes(), ReactionEase::Common,
                                       reaction.PingMs + reaction.DisplayMs, reaction.MinMs);
    return HiddenSearch::SkillOf(botAI->GetPvpSkill(), noticeMs);
}

void NoteSearch(PlayerbotAI* botAI, HiddenSearch::Order const& order, HiddenSearch::Area const& area, bool channel)
{
    Store* const store = botAI->hidden.get();
    if (!store)
        return;
    Player* const bot = botAI->GetBot();
    HiddenSearch::Pressed(store->search, order, area, channel, {bot->GetPositionX(), bot->GetPositionY()}, getMSTime());
    if (!EventLog::Wanted(EventLog::EventType::Hidden))
        return;
    std::uint32_t const share = std::min(static_cast<std::uint32_t>(order.share * 1000.0f), 999u);
    WorldLogFormat::Place const place{bot->GetMapId(), bot->GetZoneId(), bot->GetAreaId(), order.x, order.y};
    EventLog::EmitAt(bot->GetGUID().GetCounter(), place, EventLog::EventType::Hidden, "search", area.spell,
                     store->search.made * 1000 + share);
}

void NoteNoSearch(PlayerbotAI* botAI, HiddenSearch::Answer answer)
{
    if (Store* const store = botAI->hidden.get())
        HiddenSearch::Refused(store->search, answer, getMSTime());
}

bool GuardStays(PlayerbotAI* botAI)
{
    Store const* const store = botAI->hidden.get();
    if (!store || !store->guard.live)
        return false;
    if (store->guard.anchor == botAI->GetBot()->GetGUID().GetRawValue())
        return true;
    using NamedPlaceRules::Holding;
    Holding const held = Steering::PlaceHeld(botAI, Steering::NamedBy::Guard);
    return held == Holding::Coming || held == Holding::There;
}
}  // namespace HiddenMemory
