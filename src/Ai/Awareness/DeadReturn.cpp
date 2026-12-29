/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cstdint>
#include <span>
#include <string_view>
#include <unordered_map>

#include "Awareness.h"
#include "AwarenessInternal.h"
#include "BotTravel.h"
#include "BotWatch.h"
#include "Corpse.h"
#include "EventLog.h"
#include "EventLogFormat.h"
#include "EventWanted.h"
#include "GameGraveyard.h"
#include "HeldTrip.h"
#include "Log.h"
#include "Map.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "PvpFlag.h"
#include "RpgMemos.h"
#include "SidePlan.h"
#include "SpellAuraEffects.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "Upkeep.h"
#include "UpkeepRules.h"
#include "World.h"

namespace Awareness
{
namespace
{
// The rule's last step names the rise when it is at most this old: a Rise is carried out by the next action of the
// same tick or retried every tick, the healer's revive happens inside the step's own call
constexpr std::uint32_t RISE_ORDER_MS = 5000;

// AS.64: this death took the healer at the danger wait's end (the rule's fact dangerHealer)
bool DangerHealer(DeadMemo const& memo)
{
    return memo.healerChosen && memo.healerReason == AwarenessRules::DeadReason::GraveDanger;
}

DeadMemo const& AskAndKeep(DeadMemo& memo)
{
    memo.last = AwarenessRules::NextOfDead(memo.facts);
    // AW50: the bound's steps taken where no way was left stay the death's (a teleport moves the ghost to a grave
    // whose ground no longer closes the way)
    memo.boundTaken = memo.boundTaken || memo.last.reason == AwarenessRules::DeadReason::NoWay ||
                      AwarenessRules::NoWayLeft(memo.facts);
    memo.facts.boundTaken = memo.boundTaken;
    if (AwarenessRules::ChoosesHealer(memo.last) && !memo.healerChosen && !memo.boundTaken)
    {
        memo.healerChosen = true;
        memo.healerReason = memo.last.reason;
    }
    memo.lastMs = std::max<std::uint32_t>(getMSTime(), 1);
    // AW50a: the walked yards count from the first wait (the step's row is written in the same tick)
    memo.waited = memo.waited || memo.last.act == AwarenessRules::DeadAct::Wait;
    // AW33b: a step that does not walk ends the walk's window, unless the walk stalled
    if (!AwarenessRules::WalkOfDead(memo.last.act))
        memo.walk = AwarenessRules::WatchPause(memo.walk, memo.lastMs);
    return memo;
}
}  // namespace

DeadMemo const& NextOfDead(PlayerbotAI* botAI, Corpse const* corpse)
{
    Player* bot = botAI->GetBot();
    Store& store = OwnStore(botAI);
    DeadMemo& memo = store.dead;
    std::uint32_t const nowMs = std::max<std::uint32_t>(getMSTime(), 1);
    // A new death starts a fresh memo; the corpse coming onto the ghost's map does not (AwarenessRules::DeathKey)
    std::uint32_t const corpseTime = corpse ? static_cast<std::uint32_t>(corpse->GetGhostTime()) : 0;
    std::uint32_t const death = AwarenessRules::DeathKey(store.died, memo.death, corpseTime);
    if (memo.death != death)
    {
        memo = DeadMemo{};
        memo.death = death;
        memo.startMs = nowMs;
    }
    AwarenessRules::DeadFacts& facts = memo.facts;
    facts = AwarenessRules::DeadFacts{};
    memo.gate = AwarenessRules::WalkGate::None;
    facts.inBattleground = SidePlans::InMatch(bot);
    facts.released = bot->HasPlayerFlag(PLAYER_FLAGS_GHOST);
    facts.ownedByPlayer = botAI->HasGameClientMaster();
    facts.corpseHere = corpse != nullptr;
    facts.healerChosen = memo.healerChosen;
    facts.dangerHealer = DangerHealer(memo);
    facts.boundTaken = memo.boundTaken;
    facts.lookedAround = memo.lookedAround;
    facts.graveWithoutHealer = memo.graveWithoutHealer;
    facts.deathsInRow = std::max<std::uint32_t>(1, store.row);
    // The grave's facts stay at their defaults here (known, not at it): they decide only which step of the healer's
    // way or of the bound, which the spirit healer action asks again with them (NextOfDeadAtGrave)
    // The seconds as a ghost: from the corpse when it lies here, else from the death edge or the memo's first ask
    std::int64_t const now = static_cast<std::int64_t>(GetEpochTime().count());
    AwarenessRules::GhostClock clock;
    clock.corpse = corpse != nullptr;
    clock.sinceCorpse = corpse ? now - static_cast<std::int64_t>(corpse->GetGhostTime()) : 0;
    clock.edge = store.died != 0;
    clock.sinceEdge = now - static_cast<std::int64_t>(store.died);
    clock.sinceMemo = getMSTimeDiff(memo.startMs, nowMs) / 1000;
    clock.sinceLogin = GetMSTimeDiffToNow(botAI->rpgMemos.loginMs) / 1000;
    std::int64_t const ghostSeconds =
        TestConstraints::DeathAgeSeconds(AwarenessRules::GhostSecondsOf(clock), botAI->testConstraints);
    facts.ghostSeconds = static_cast<std::uint32_t>(std::clamp<std::int64_t>(ghostSeconds, 0, UINT32_MAX));
    if (!corpse)
        return AskAndKeep(memo);

    // AW38a: the corpse's ground for the bot healthy; the grave's as its revive leaves the bot, for a persistent bot
    // (the others keep upstream's choice of grave, GetGrave, and a quiet one)
    facts.corpseGround = GroundAt(corpse->GetMapId(), corpse->GetPositionX(), corpse->GetPositionY(),
                                  corpse->GetPositionZ(), bot->GetLevel(), bot->GetTeamId());
    if (botAI->KeepsPossessions())
    {
        PerfMonitorScope graveScope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "find corpse grave")
                                                             : nullptr);
        facts.graveGround = GraveGround(botAI, GraveOf(botAI));
    }
    facts.corpseYards = bot->GetExactDist2d(corpse);
    facts.reclaimHere = corpse->IsWithinDistInMap(bot, CORPSE_RECLAIM_RADIUS, true);
    Player* leader = botAI->GetGroupLeader();
    if (leader && leader != bot)
    {
        facts.leaderAtCorpse = leader->IsAlive() && corpse->IsWithinDistInMap(leader, AwarenessRules::RISE_YARDS);
        facts.atLeader = bot->IsWithinDistInMap(leader, sPlayerbotAIConfig.SpellDistance);
        facts.leaderDown = !GET_PLAYERBOT_AI(leader) && leader->isDead() && leader->GetCorpse() &&
                           bot->IsWithinDistInMap(leader, sPlayerbotAIConfig.FarDistance);
    }
    // The ghost sees what stands near its corpse only (INTERFACE.md §3.1): its own place and the search around the
    // corpse within GHOST_LOOK_YARDS of it
    if (facts.released && facts.corpseYards <= AwarenessRules::GHOST_LOOK_YARDS)
    {
        static_assert(AwarenessRules::RECLAIM_YARDS == CORPSE_RECLAIM_RADIUS, "the rule reads the core's reach");
        facts.own = JudgePoint(botAI, *bot);
        // AX25: the search tests its points from where the ghost stands; a leader's walk leads to no point of it
        bool const walksToPoint = bot->isMoving() && memo.last.act == AwarenessRules::DeadAct::WalkPoint &&
                                  memo.last.reason != AwarenessRules::DeadReason::Leader;
        float const moved = bot->GetExactDist(memo.lookPlace.x, memo.lookPlace.y, memo.lookPlace.z);
        if (AwarenessRules::LooksAnew(memo.lookPlaceKept, moved, walksToPoint, memo.point.outOfTests))
        {
            memo.lookPlaceKept = true;
            memo.lookPlace = {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
        }
        Position const ghost(memo.lookPlace.x, memo.lookPlace.y, memo.lookPlace.z);
        AwarenessRules::SafePoint const searched = [&]
        {
            PerfMonitorScope safeScope(
                PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "find corpse safe point") : nullptr);
            return FindSafePoint(botAI, *corpse, AwarenessRules::RISE_YARDS - AwarenessRules::ARRIVE_YARDS, &ghost);
        }();
        // AW50, Addendum 3: the wait as the clock stands before this look
        bool const afterWait = memo.unclearStartMs &&
                               getMSTimeDiff(memo.unclearStartMs, nowMs) / 1000 >= AwarenessRules::UNCLEAR_WAIT_SECONDS;
        // AW55: the rise's one line reads the bot's own worth (AW.41), on every way
        facts.worth = WorthNow(botAI);
        // AW50: line 8 looks from the corpse once a death; the bot keeps that it looked, not what it saw
        memo.lookedAround =
            AwarenessRules::LooksAround(memo.lookedAround, searched, memo.point.found, facts.corpseYards);
        facts.lookedAround = memo.lookedAround;
        // AW50: the point the ghost waits at is kept for the death and judged again at each look; the search's winner
        // replaces it only as MovesOn allows. Addendum 3: the clock reads that point, the one lines 7 and 8 read
        if (memo.point.found)
            memo.point.answer = JudgePoint(botAI, Position(memo.point.x, memo.point.y, memo.point.z), memo.point.deep);
        memo.point = AwarenessRules::KeepPoint(memo.point, memo.pointMs, searched, nowMs, afterWait, facts.worth);
        memo.unclearStartMs = AwarenessRules::UnclearStart(memo.unclearStartMs, memo.point, nowMs);
        facts.unclearSeconds = memo.unclearStartMs ? getMSTimeDiff(memo.unclearStartMs, nowMs) / 1000 : 0;
        facts.winnerRises = AwarenessRules::WinnerRises(searched, afterWait, facts.worth);
        facts.best = memo.point;
        facts.atBest = AwarenessRules::AtBest(facts.best, bot->GetPositionX(), bot->GetPositionY());
        // WM9b: a ghost on the water high over a point below the surface is not at it yet: it dives
        if (facts.atBest && bot->GetPositionZ() - facts.best.z > AwarenessRules::ARRIVE_YARDS)
            facts.atBest = !bot->GetMap()->IsUnderWater(bot->GetPhaseMask(), facts.best.x, facts.best.y, facts.best.z,
                                                        bot->GetCollisionHeight());
        // World PvP WP61: a ghost that players keep from its corpse takes its choice to fight back, whatever killed it:
        // its flag then ends by the core's timer, and with it the longer reach
        if (TestConstraints::GiveUpShortened(botAI->testConstraints))
            facts.playerWaitSeconds /= AwarenessRules::PLAYER_WAIT_SHORT;
        if (facts.best.onlyPlayers)
            WorldPvp::Drop(botAI, WorldPvp::FlagReason::Willing);
    }
    return AskAndKeep(memo);
}

DeadMemo const& NextOfDeadWalkFailed(PlayerbotAI* botAI)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    if (AwarenessRules::WaitsWhereItStands(memo.facts, memo.last))
    {
        Player const* const bot = botAI->GetBot();
        memo.facts =
            AwarenessRules::StandingAtPoint(memo.facts, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        memo.point = memo.facts.best;
        memo.pointMs = std::max<std::uint32_t>(getMSTime(), 1);
        memo.walk = {};
        return AskAndKeep(memo);
    }
    // AW50, Addendum 3: line 8's walk to look from the corpse that cannot go on is the look; any other walk has failed
    memo.facts = AwarenessRules::AfterWalkFailed(memo.facts, memo.last);
    memo.lookedAround = memo.lookedAround || memo.facts.lookedAround;
    memo.facts.healerChosen = memo.healerChosen;
    memo.facts.dangerHealer = DangerHealer(memo);
    memo.facts.graveWithoutHealer = memo.graveWithoutHealer;
    memo.walk = AwarenessRules::WatchAfterFailed(memo.walk, memo.last);
    return AskAndKeep(memo);
}

WalkStart NoteWalkOrder(PlayerbotAI* botAI, bool stepChanged, float x, float y, float yards)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    if (!AwarenessRules::WalkStartDue(stepChanged || !(memo.walkStep == memo.last), memo.walkStarted, memo.walkX,
                                      memo.walkY, x, y))
        return {false, memo.walked};
    memo.walkStep = memo.last;
    memo.walkStarted = true;
    memo.walkX = x;
    memo.walkY = y;
    if (memo.waited)
        memo.walked += yards;
    return {true, memo.walked};
}

void NoteWalkRefused(PlayerbotAI* botAI, AwarenessRules::WalkGate gate, std::uint32_t pathType)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    memo.gate = gate;
    memo.lastGate = gate;
    memo.gatePathType = pathType;
}

bool WalkStalled(PlayerbotAI* botAI, AwarenessRules::WalkKind kind, float x, float y)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    Player const* bot = botAI->GetBot();
    std::uint32_t const nowMs = std::max<std::uint32_t>(getMSTime(), 1);
    // PB15a: a walk begun anew has no way yet, and a way to another target says nothing of this one
    if (memo.walk.kind != kind ||
        AwarenessRules::PlanarDistance(memo.wayX, memo.wayY, x, y) > AwarenessRules::WALK_PROGRESS_YARDS)
        memo.way.clear();
    bool const byWay = !memo.way.empty();
    float const yards =
        byWay ? AwarenessRules::WayLeft(memo.way, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) +
                    AwarenessRules::PlanarDistance(memo.way.back().x, memo.way.back().y, memo.wayX, memo.wayY)
              : bot->GetExactDist2d(x, y);
    memo.walk = AwarenessRules::WatchWalk(memo.walk, kind, x, y, yards, nowMs, byWay);
    return AwarenessRules::WalkStalled(memo.walk, nowMs);
}

void NoteWalkWay(PlayerbotAI* botAI, std::span<G3D::Vector3 const> way, float x, float y)
{
    if (way.size() < 2)
        return;
    DeadMemo& memo = OwnStore(botAI).dead;
    memo.way.clear();
    memo.way.reserve(way.size());
    for (G3D::Vector3 const& point : way)
        memo.way.push_back({point.x, point.y, point.z});
    memo.wayX = x;
    memo.wayY = y;
}

DeadMemo const& NextOfDeadAtGrave(PlayerbotAI* botAI, GraveFacts const& grave)
{
    DeadMemo& memo = OwnStore(botAI).dead;
    // AW33b: the searches at the grave, for the healer_wait row
    if (grave.looked)
        memo.healerFound = grave.healerInRange ? 1 : 0;
    memo.healerSearched = memo.healerSearched || grave.searched;
    memo.facts.graveKnown = grave.known;
    memo.facts.atGravePoint = grave.atGravePoint;
    memo.facts.healerInRange = grave.healerInRange;
    memo.facts.graveWalkFailed = grave.walkFailed;
    memo.facts.teleportSeen = grave.seen;
    memo.facts.healerChosen = memo.healerChosen;
    memo.facts.dangerHealer = DangerHealer(memo);
    // AW30b: the ghost stood at its grave and a search near its point found no living spirit healer: this death's
    // healer's way is closed while its corpse lies on this map (AwarenessRules::NextOfDead, line 3)
    memo.graveWithoutHealer =
        AwarenessRules::GraveWithoutHealer(memo.graveWithoutHealer, grave.atGrave, grave.searched, grave.healerInRange);
    memo.facts.graveWithoutHealer = memo.graveWithoutHealer;
    return AskAndKeep(memo);
}

DeadMemo const* LastOfDead(PlayerbotAI* botAI) { return botAI->awareness ? &botAI->awareness->dead : nullptr; }

namespace
{
// AW38a: the sides each grave serves (bit 0 the Alliance, bit 1 the Horde), written once by LoadGraveSides before the
// world runs and only read afterwards
std::unordered_map<std::uint32_t, std::uint8_t> graveSides;

bool SideMayUse(std::uint32_t graveId, TeamId side)
{
    auto const it = graveSides.find(graveId);
    return side < TEAM_NEUTRAL && it != graveSides.end() && ((it->second >> side) & 1u) != 0;
}

// As the spirit healer's revive leaves the bot (ReviveAtGrave): half its health, sick where it pays for the revive at a
// level the sickness reaches (Player::ResurrectPlayer)
DangerRules::Condition ReviveCondition(Player* bot)
{
    bool const pays = !Upkeep::Granted(bot, UpkeepKind::Resurrect);
    std::int32_t const sickFrom = sWorld->getIntConfig(CONFIG_DEATH_SICKNESS_LEVEL);
    return {static_cast<std::uint8_t>(AwarenessRules::RISE_HEALTH_PCT),
            pays && static_cast<std::int32_t>(bot->GetLevel()) >= sickFrom};
}

// The nearest grave of the ghost's map its side may use whose ground is not deadly as the revive leaves it; 0 for none
std::uint32_t SurvivableGrave(Player* bot)
{
    DangerRules::Condition const condition = ReviveCondition(bot);
    std::uint32_t best = 0;
    float bestYards = 0.0f;
    for (auto const& [id, grave] : sGraveyard->GetGraveyardData())
    {
        if (grave.Map != bot->GetMapId() || !SideMayUse(id, bot->GetTeamId()))
            continue;
        float const yards = bot->GetExactDist2d(grave.x, grave.y);
        if ((best && yards >= bestYards) || GroundAt(grave.Map, grave.x, grave.y, grave.z, bot->GetLevel(),
                                                     bot->GetTeamId(), condition) == AwarenessRules::Ground::Deadly)
            continue;
        best = id;
        bestYards = yards;
    }
    return best;
}
}  // namespace

GraveyardStruct const* GraveOf(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    GraveyardStruct const* grave = sGraveyard->GetClosestGraveyard(bot, bot->GetTeamId());
    DeadMemo& memo = OwnStore(botAI).dead;
    // AX28: on the healer's way the ghost keeps its grave, whoever chose that way
    GraveyardStruct const* kept = memo.healerGrave ? sGraveyard->GetGraveyard(memo.healerGrave) : nullptr;
    if (kept && AwarenessRules::HealerGrave(kept->ID, kept->Map == bot->GetMapId(), grave ? grave->ID : 0) == kept->ID)
        grave = kept;
    if (memo.healerChosen)
        memo.healerGrave = grave ? grave->ID : 0;
    // AW50: the bound's grave also for the bound's steps taken before it where no way was left
    if (memo.facts.ghostSeconds < AwarenessRules::GHOST_BOUND_SECONDS && !memo.boundTaken)
        return grave;
    if (!memo.boundGraveChosen)
    {
        memo.boundGraveChosen = true;
        memo.boundGrave = SurvivableGrave(bot);
    }
    GraveyardStruct const* bound = memo.boundGrave ? sGraveyard->GetGraveyard(memo.boundGrave) : nullptr;
    return bound ? bound : grave;
}

AwarenessRules::Ground GraveGround(PlayerbotAI* botAI, GraveyardStruct const* grave)
{
    if (!grave)
        return AwarenessRules::Ground::Quiet;
    DeadMemo& memo = OwnStore(botAI).dead;
    if (memo.groundGrave != grave->ID)
    {
        Player* bot = botAI->GetBot();
        memo.groundGrave = grave->ID;
        memo.graveGround =
            GroundAt(grave->Map, grave->x, grave->y, grave->z, bot->GetLevel(), bot->GetTeamId(), ReviveCondition(bot));
    }
    return memo.graveGround;
}

void LoadGraveSides()
{
    std::uint32_t const started = getMSTime();
    graveSides.clear();
    std::size_t links = 0;
    if (QueryResult result = WorldDatabase.Query("SELECT ID, Faction FROM graveyard_zone"))
    {
        do
        {
            Field* fields = result->Fetch();
            std::uint32_t const faction = fields[1].Get<uint16>();
            // The core's links (Graveyard::LoadGraveyardZones): 0 serves both sides, a player faction its own
            std::uint8_t const sides = faction == 0          ? 3
                                       : faction == ALLIANCE ? 1u << TEAM_ALLIANCE
                                       : faction == HORDE    ? 1u << TEAM_HORDE
                                                             : 0;
            if (!sides)
                continue;
            graveSides[fields[0].Get<uint32>()] |= sides;
            ++links;
        } while (result->NextRow());
    }
    LOG_INFO("server.loading", ">> Loaded the sides of {} graves from {} graveyard links (awareness) in {} ms",
             graveSides.size(), links, GetMSTimeDiffToNow(started));
}

AwarenessRules::SelfRiseAct SelfRise(PlayerbotAI* botAI, std::uint32_t* bodySeconds)
{
    Store& store = OwnStore(botAI);
    Player* bot = botAI->GetBot();
    std::uint32_t const nowMs = std::max<std::uint32_t>(getMSTime(), 1);
    if (store.selfRiseAskMs != nowMs)
    {
        // The seconds since the death edge; a death without its stamp counts from the body's first ask
        if (!store.died && !store.selfRiseStartMs)
            store.selfRiseStartMs = nowMs;
        std::uint32_t const wall = static_cast<std::uint32_t>(GetEpochTime().count());
        AwarenessRules::SelfRiseFacts& facts = store.selfRiseFacts;
        facts.inBattleground = SidePlans::InMatch(bot) || bot->InArena();
        facts.ownedByPlayer = botAI->HasGameClientMaster();
        facts.inDungeonParty = bot->GetGroup() && bot->GetMap()->IsNonRaidDungeon();
        facts.bodySeconds =
            store.died ? wall - std::min(wall, store.died) : getMSTimeDiff(store.selfRiseStartMs, nowMs) / 1000;
        facts.own = JudgePoint(botAI, *bot);
        store.selfRiseAct = AwarenessRules::SelfRiseStep(facts);
        store.selfRiseAskMs = nowMs;
    }
    if (bodySeconds)
        *bodySeconds = store.selfRiseFacts.bodySeconds;
    return store.selfRiseAct;
}

void OrderSelfRise(PlayerbotAI* botAI) { OwnStore(botAI).selfRiseOrderedMs = std::max<std::uint32_t>(getMSTime(), 1); }

void ChooseHealer(PlayerbotAI* botAI) { OwnStore(botAI).dead.healerChosen = true; }

std::uint32_t DeathsInRow(PlayerbotAI* botAI)
{
    return std::max<std::uint32_t>(1, botAI->awareness ? botAI->awareness->row : 0);
}

std::uint32_t SecondsSinceDeath(PlayerbotAI* botAI)
{
    if (!botAI->awareness || !botAI->awareness->died)
        return 0;

    std::uint32_t const wall = static_cast<std::uint32_t>(GetEpochTime().count());
    return wall - std::min(wall, botAI->awareness->died);
}

bool RecoverFactsOf(PlayerbotAI* botAI, AwarenessRules::RecoverFacts& facts)
{
    Store const* store = botAI->awareness.get();
    Player* bot = botAI->GetBot();
    if (!store || !bot || !bot->IsAlive() || SidePlans::InMatch(bot) || botAI->HasGameClientMaster())
        return false;
    // AS15: the recovery runs after a flight's end as after a rise; the sickness counts for a bot that rose (AW41)
    // World PvP WP61: a bot that rose near a player it keeps away from walks off first
    facts.resting = store->recovery.on && !(store->leaving.active && store->leaving.fromRise);
    facts.sick = store->rose && bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    return true;
}

void OnRise(Player* bot, std::string_view how)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI)
        return;
    // AW9: every rise is the store's, a rule reads it (the row, the recovery)
    Store& store = OwnStore(botAI);
    // AW8: where the bot rose by the rule of the dead, from the return's memo, which ends here
    {
        DeadMemo& memo = store.dead;
        if (EventLog::Wanted(EventLog::EventType::Rise))
        {
            bool const ordered = memo.lastMs && GetMSTimeDiffToNow(memo.lastMs) <= RISE_ORDER_MS;
            // AW33b: a self-resurrection the self-rise rule ordered
            bool const self = store.selfRiseOrderedMs && GetMSTimeDiffToNow(store.selfRiseOrderedMs) <= RISE_ORDER_MS;
            AwarenessRules::RiseRow row;
            row.ghostSeconds = memo.lastMs ? memo.facts.ghostSeconds : 0;
            row.corpseYards = memo.lastMs && memo.facts.corpseHere
                                  ? std::min(Rounded(memo.facts.corpseYards), AwarenessRules::YARDS_NONE)
                                  : AwarenessRules::YARDS_NONE;
            row.deathsInRow = std::max<std::uint32_t>(1, store.row);
            row.reaching = JudgePoint(botAI, *bot).reaching;
            EventLog::Emit(bot, EventLog::EventType::Rise,
                           AwarenessRules::RiseWord(memo.last, ordered, how == EventLog::RESURRECT_CORPSE, self), 0,
                           static_cast<int64>(AwarenessRules::RiseAmount(row)));
        }
        memo = DeadMemo{};
    }
    store.selfRiseAskMs = 0;
    store.selfRiseStartMs = 0;
    store.selfRiseOrderedMs = 0;
    store.row = AwarenessRules::RowAtRise(store.row);
    store.died = 0;
    store.rose = true;
    AwarenessRules::StretchAtRise(store.stretch);  // AS13: the rise is the careful stretch's newest start
    // AS15 (AS.30): a rise begins the recovery at once; the layer's watch arms at its first update alive
    // (RecoveryTick)
    if (RecoversHere(botAI, bot))
    {
        AwarenessRules::RecoveryAtRise(store.recovery, getMSTime());
        store.recoverArm = true;
    }
    store.roseMs = getMSTime();
    store.roseMap = bot->GetMapId();
    store.roseX = bot->GetPositionX();
    store.roseY = bot->GetPositionY();
    // AW38b: the leaving judges the rise on the first tick alive, where the sickness is on (LeaveDue)
    store.leaveDue = true;
}

void OnDeath(Player* bot, Unit* killer, std::uint32_t killerEntry)
{
    PlayerbotAI* botAI = bot ? GET_PLAYERBOT_AI(bot) : nullptr;
    if (!botAI || !bot->IsInWorld())
        return;
    Store& store = OwnStore(botAI);
    std::uint32_t const nowMs = getMSTime();
    EndWait(store, bot, AwarenessRules::ClockEvent::Death);
    // AW9: the row of deaths (INTERFACE.md §3.5) against the last rise and (AW55) the last death's place, and the
    // death's stamp (the return's key), whether or not the DeathScene row is wanted. A battleground's death is not of
    // the row and leaves the place as it was
    if (!SidePlans::InMatch(bot))
    {
        AwarenessRules::RowDeath death;
        death.rose = store.rose;
        death.sinceRiseSeconds = store.rose ? getMSTimeDiff(store.roseMs, nowMs) / 1000 : 0;
        death.sameMap = store.deathPlaced && store.deathMap == bot->GetMapId();
        death.deathYards =
            AwarenessRules::PlanarDistance(store.deathX, store.deathY, bot->GetPositionX(), bot->GetPositionY());
        store.row = AwarenessRules::RowAfterDeath(store.row, death);
        store.deathPlaced = true;
        store.deathMap = bot->GetMapId();
        store.deathX = bot->GetPositionX();
        store.deathY = bot->GetPositionY();
    }
    store.died = std::max<std::uint32_t>(static_cast<std::uint32_t>(GetEpochTime().count()), 1);
    store.leaveDue = false;
    // The death ends the leaving; its walk is not the bot's own goal and is not walked again after the rise, also
    // after the leaving's `done` (AS33)
    HeldTrip const* const held = botAI->GetTravel().Trip();
    if (std::uint32_t const drop =
            AwarenessRules::TripDeathDrops(held ? held->tripId : 0, LeaveWalks(botAI), store.leaveTrip))
        store.droppedWalk = drop;
    store.leaveTrip = 0;
    store.leaving = Leaving{};
    store.selfRiseAskMs = 0;
    store.selfRiseStartMs = 0;
    store.selfRiseOrderedMs = 0;
    if (!EventLog::Wanted(EventLog::EventType::DeathScene))
        return;
    Picture const& picture = Look(botAI);
    AwarenessRules::DeathRow row;
    if (killer && killer != bot)
    {
        Seen const seen = DescribeOne(bot, store, killer);
        row.killerLevelDiff = seen.levelDiff;
        row.killerRank = seen.rank;
        row.killerType = static_cast<std::uint32_t>(seen.type);
    }
    // The fight's enemies still alive (the core ends the bot's combat before this hook, so no link names it)
    bool killerCounted = false;
    std::uint8_t const fought =
        AwarenessRules::DeathReadsFight(store.fightOpen, getMSTimeDiff(store.fightCloseMs, nowMs))
            ? store.fightEnemyCount
            : 0;
    for (std::uint8_t i = 0; i < fought; ++i)
    {
        Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(store.fightEnemies[i]));
        if (unit && unit->IsAlive())
        {
            ++row.enemies;
            killerCounted = killerCounted || unit == killer;
        }
    }
    if (killer && killer != bot && !killerCounted && killer->IsAlive())
        ++row.enemies;
    row.roseSeconds = RoseSeconds(store, nowMs);
    if (store.rose && store.roseMap == bot->GetMapId())
        row.roseYards = std::min(
            Rounded(AwarenessRules::PlanarDistance(store.roseX, store.roseY, bot->GetPositionX(), bot->GetPositionY())),
            AwarenessRules::YARDS_NONE);
    AwarenessRules::Helper const helper = AwarenessRules::NearestHelper(picture, store.fightEnemies.data(), fought);
    if (helper.found)
        row.helperYards = std::min(Rounded(helper.yards), AwarenessRules::HELPER_NONE - 1);
    EventLog::Emit(bot, EventLog::EventType::DeathScene, AwarenessRules::Word(helper), killerEntry,
                   static_cast<int64>(AwarenessRules::DeathAmount(row)));
}
}  // namespace Awareness
