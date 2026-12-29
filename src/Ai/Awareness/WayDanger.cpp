/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "Awareness.h"
#include "AwarenessInternal.h"
#include "BotKind.h"
#include "BotTravel.h"
#include "BotWatch.h"
#include "CombatRecord.h"
#include "DangerFold.h"
#include "DungeonCatalog.h"
#include "EventLog.h"
#include "HeldTrip.h"
#include "Map.h"
#include "NewRpgStatusEnd.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PvpCover.h"
#include "RouteService.h"
#include "SidePlan.h"
#include "SpellAuraEffects.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "Upkeep.h"
#include "UpkeepRules.h"
#include "WorldLog.h"
#include "WorldSession.h"

namespace Awareness
{
namespace
{
// The height the ghost takes at the candidate for the map's floor `ground` (AwarenessRules::GhostFloor), INVALID_HEIGHT
// in lava and slime. The bed of a deep sea lies below the search for the floor: the water is looked for at the search's
// end `lowest` then
float GhostFloorAt(Player* bot, Position const& corpse, AwarenessRules::Spot const& spot, float ground, float lowest)
{
    LiquidData const liquid = bot->GetMap()->GetLiquidData(
        bot->GetPhaseMask(), spot.x, spot.y, ground > INVALID_HEIGHT ? ground : lowest, bot->GetCollisionHeight(), {});
    if (!(liquid.Status & MAP_LIQUID_STATUS_SWIMMING))
        return ground;
    if (liquid.Flags & (MAP_LIQUID_TYPE_MAGMA | MAP_LIQUID_TYPE_SLIME))
        return INVALID_HEIGHT;
    return AwarenessRules::GhostFloor(ground, liquid.Level, corpse.GetPositionZ(),
                                      corpse.GetExactDist2d(spot.x, spot.y));
}

// AZ14: with the corpse in deep water the ghost's candidates are judged at the heights GhostFloor gives them over a bed
// that lies deeper (the surface in the reclaim's reach, else the corpse's depth), with one liquid query for all of them
void SeaHeights(Player* bot, Position const& corpse,
                std::array<AwarenessRules::Spot, AwarenessRules::CANDIDATES_MAX> const& spots, std::size_t count,
                WalkCache& cache)
{
    LiquidData const liquid =
        bot->GetMap()->GetLiquidData(bot->GetPhaseMask(), corpse.GetPositionX(), corpse.GetPositionY(),
                                     corpse.GetPositionZ(), bot->GetCollisionHeight(), {});
    if (liquid.Status == LIQUID_MAP_NO_WATER ||
        !AwarenessRules::DeepWater(liquid.Level, liquid.DepthLevel, corpse.GetPositionZ()))
        return;
    cache.deep = true;
    for (std::size_t i = 0; i < count; ++i)
        cache.heights[i] = AwarenessRules::GhostFloor(INVALID_HEIGHT, liquid.Level, corpse.GetPositionZ(),
                                                      corpse.GetExactDist2d(spots[i].x, spots[i].y));
}

// Whether the candidate's floor at height `ground` is one the bot walks to from `from`: the centre, or with `corpse`
// the ghost's place (AX25)
bool FloorWalkable(Player* bot, Position const& from, Position const* corpse, AwarenessRules::Spot const& spot,
                   float ground)
{
    float const fromZ = from.GetPositionZ();
    if (ground <= INVALID_HEIGHT)
        return false;
    bool const nearHeight = std::fabs(ground - fromZ) <= AwarenessRules::WALK_Z_YARDS;
    if (!corpse && !nearHeight)
        return false;
    if (corpse &&
        !AwarenessRules::ReclaimReaches(corpse->GetExactDist2d(spot.x, spot.y), ground - corpse->GetPositionZ()))
        return false;
    // AS9: refuse water a bot would swim in (or lava and slime), not the shallows it wades. A ghost's water is in its
    // floor already (GhostFloorAt)
    if (!corpse)
    {
        LiquidData const liquid =
            bot->GetMap()->GetLiquidData(bot->GetPhaseMask(), spot.x, spot.y, ground, bot->GetCollisionHeight(), {});
        if ((liquid.Status & MAP_LIQUID_STATUS_SWIMMING) &&
            ((liquid.Flags & (MAP_LIQUID_TYPE_MAGMA | MAP_LIQUID_TYPE_SLIME)) ||
             !AwarenessRules::WadeOk(liquid.Level, ground)))
            return false;
    }
    float const straight = AwarenessRules::PlanarDistance(from.GetPositionX(), from.GetPositionY(), spot.x, spot.y);
    if (straight < 1.0f && nearHeight)
        return true;
    PathGenerator path(bot);
    path.CalculatePath(from.GetPositionX(), from.GetPositionY(), fromZ, spot.x, spot.y, ground, false);
    // A complete path on the mesh: no shortcut, no partial or cut path, no end off the mesh
    PathType const type = path.GetPathType();
    if (!(type & PATHFIND_NORMAL) || (type & (PATHFIND_SHORTCUT | PATHFIND_INCOMPLETE | PATHFIND_NOPATH |
                                              PATHFIND_NOT_USING_PATH | PATHFIND_SHORT | PATHFIND_FARFROMPOLY)))
        return false;
    Movement::PointsArray const& points = path.GetPath();
    float length = 0.0f;
    for (std::size_t i = 1; i < points.size(); ++i)
        length += AwarenessRules::PlanarDistance(points[i - 1].x, points[i - 1].y, points[i].x, points[i].y);
    return length <= AwarenessRules::WALK_DETOUR * straight + AwarenessRules::WALK_DETOUR_YARDS;
}

// The search's walkable test of one candidate from `from`; `ground` gets the map's height there. PB15b: in a
// building the highest floor within WALK_Z_YARDS is the storey above or the roof, which no walk reaches: the floor at
// the start's own height comes first, the highest one (a rising slope's) only where that is no way. AX25: for a ghost
// both searches go down to the lowest floor in the reclaim's reach, and the second starts above the corpse too.
// WM9b: over deep water a ghost's floor is the surface or, out of its reach, the corpse's depth (GhostFloorAt)
bool WalkableFrom(Player* bot, Position const& from, Position const* corpse, AwarenessRules::Spot const& spot,
                  float& ground)
{
    constexpr float FLOOR_ABOVE_YARDS = 2.0f;
    constexpr float SAME_FLOOR_YARDS = 0.05f;
    float const fromZ = from.GetPositionZ();
    float highest = fromZ;
    float lowest = fromZ - AwarenessRules::WALK_Z_YARDS;
    if (corpse)
    {
        highest = std::max(highest, corpse->GetPositionZ());
        lowest = std::min(lowest, corpse->GetPositionZ() - AwarenessRules::RECLAIM_YARDS);
    }
    auto const floorBelow = [bot, corpse, &spot, lowest](float top)
    {
        float const floor = bot->GetMap()->GetHeight(bot->GetPhaseMask(), spot.x, spot.y, top, true, top - lowest);
        return corpse ? GhostFloorAt(bot, *corpse, spot, floor, lowest) : floor;
    };
    ground = floorBelow(fromZ + FLOOR_ABOVE_YARDS);
    if (FloorWalkable(bot, from, corpse, spot, ground))
        return true;
    float const nearest = ground;
    ground = floorBelow(highest + AwarenessRules::WALK_Z_YARDS);
    return std::fabs(ground - nearest) >= SAME_FLOOR_YARDS && FloorWalkable(bot, from, corpse, spot, ground);
}
}  // namespace

AwarenessRules::DangerCause RaiseOrderDanger(PlayerbotAI* botAI, AwarenessRules::DangerCause cause, std::uint32_t order)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || !botAI->awareness)
        return cause;
    Store& store = *botAI->awareness;
    std::uint32_t const now = getMSTime();
    std::uint32_t const ran = getMSTimeDiff(order, now);
    // The flight's danger raised while this order ran (its stamp no older than the order's start) is the order's
    // event, unless an earlier order ended on it (AS33)
    AwarenessRules::DangerCause const fled = !store.stretch.dangerSpent &&
                                                     store.stretch.danger != AwarenessRules::DangerCause::None &&
                                                     getMSTimeDiff(store.stretch.dangerMs, now) <= ran
                                                 ? store.stretch.danger
                                                 : AwarenessRules::DangerCause::None;
    AwarenessRules::OrderRaise const raise =
        AwarenessRules::RaiseForOrder(store.orderDanger, order, cause, CareStretch(botAI), fled);
    if (raise.due)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "danger", static_cast<uint32>(raise.cause),
                       static_cast<int64>(ran / 1000));
    return raise.cause;
}

void SpendOrderDanger(PlayerbotAI* botAI)
{
    if (botAI && botAI->awareness)
        AwarenessRules::SpendOrderDanger(botAI->awareness->orderDanger, botAI->awareness->stretch);
}

void RaiseWalkDanger(PlayerbotAI* botAI)
{
    if (Player* const bot = botAI ? botAI->GetBot() : nullptr)
        EventLog::Emit(bot, EventLog::EventType::Retreat, "danger",
                       static_cast<uint32>(AwarenessRules::DangerCause::WayBlocked), 0);
}

AwarenessRules::SafePoint FindSafePoint(PlayerbotAI* botAI, Position const& centre, float radius, Position const* ghost)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness safe", nullptr) : nullptr;
    Picture const& picture = Read(botAI, true);
    Player* bot = botAI->GetBot();
    AwarenessRules::SafePoint safe;
    if (!bot || !bot->IsInWorld())
    {
        if (pmo)
            pmo->finish();
        return safe;
    }
    std::array<AwarenessRules::Spot, AwarenessRules::CANDIDATES_MAX> spots{};
    std::size_t const count =
        AwarenessRules::RingSpots(centre.GetPositionX(), centre.GetPositionY(), radius, spots.data(), spots.size());

    // The kept tests while the centre stays: the same map and instance, place and radius, and the same ghost's place
    Position const& from = ghost ? *ghost : centre;
    Position const* const corpse = ghost ? &centre : nullptr;
    std::unique_ptr<WalkCache>& cache = botAI->awareness->walks;
    if (!cache)
        cache = std::make_unique<WalkCache>();
    if (cache->mapId != bot->GetMapId() || cache->instanceId != bot->GetInstanceId() ||
        cache->x != centre.GetPositionX() || cache->y != centre.GetPositionY() || cache->z != centre.GetPositionZ() ||
        cache->radius != radius || cache->dead != (ghost != nullptr) || cache->fromX != from.GetPositionX() ||
        cache->fromY != from.GetPositionY() || cache->fromZ != from.GetPositionZ())
    {
        *cache = WalkCache{};
        cache->mapId = bot->GetMapId();
        cache->instanceId = bot->GetInstanceId();
        cache->x = centre.GetPositionX();
        cache->y = centre.GetPositionY();
        cache->z = centre.GetPositionZ();
        cache->radius = radius;
        cache->dead = ghost != nullptr;
        cache->fromX = from.GetPositionX();
        cache->fromY = from.GetPositionY();
        cache->fromZ = from.GetPositionZ();
        if (corpse)
            SeaHeights(bot, *corpse, spots, count, *cache);
    }
    WalkCache& kept = *cache;
    auto walkable = [bot, &centre, &from, corpse, &spots, &kept](std::size_t index, bool mayTest)
    {
        if (kept.walk[index] != AwarenessRules::Walk::Unknown)
            return AwarenessRules::WalkAnswer{kept.walk[index], false, kept.ground[index]};
        if (!mayTest)
            return AwarenessRules::WalkAnswer{};
        float ground = centre.GetPositionZ();
        bool const ok = WalkableFrom(bot, from, corpse, spots[index], ground);
        kept.walk[index] = ok ? AwarenessRules::Walk::Yes : AwarenessRules::Walk::No;
        kept.ground[index] = ground;
        return AwarenessRules::WalkAnswer{kept.walk[index], true, ground};
    };
    safe =
        AwarenessRules::FindSafePoint(picture, bot->GetPositionX(), bot->GetPositionY(), spots.data(), count, walkable,
                                      AwarenessRules::WALK_TESTS_MAX, kept.deep ? kept.heights.data() : nullptr);
    if (pmo)
        pmo->finish();
    return safe;
}

std::uint8_t SideIndex(TeamId side)
{
    return side == TEAM_ALLIANCE ? 0 : side == TEAM_HORDE ? 1 : DangerRules::SIDE_COUNT;
}

DangerRules::CellFacts GroundFactsAt(std::uint32_t mapId, float x, float y, float z, TeamId side)
{
    return DangerRules::ReadPlace(DangerRules::Published(), mapId, x, y, z, SideIndex(side)).read.facts;
}

DangerRules::Ground GroundAt(std::uint32_t mapId, float x, float y, float z, std::uint8_t level, TeamId side,
                             DangerRules::Condition condition)
{
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness ground", nullptr) : nullptr;
    DangerRules::Ground const ground = DangerRules::JudgeGround(GroundFactsAt(mapId, x, y, z, side), level, condition);
    if (pmo)
        pmo->finish();
    return ground;
}

DangerRules::DangerPart WayOf(std::span<TravelRoute::Leg const> legs, TravelRoute::Point const& start,
                              TravelRoute::Point const& goal, TeamId side, std::uint8_t level)
{
    DangerRules::Known const* const known = DangerRules::Published();
    if (!known)
        return {};
    TravelGraph const& graph = TravelGraph::Instance();
    std::vector<std::uint32_t> const walks =
        graph.IsReady() ? DangerRules::WalkLinksOf(graph, legs) : std::vector<std::uint32_t>{};
    return DangerRules::WayDanger(*known, walks, PlaceOf(start), PlaceOf(goal), SideIndex(side), level);
}

char const* FootWord(FootWay way)
{
    return way == FootWay::Quiet ? "quiet" : way == FootWay::Unquiet ? "unquiet" : "none";
}

// QuietWalk's lines in their order, the first that fails answers. The search is asked as the bot's trip asks it
// (NewRpgTravelAction::RequestRoute: its snapshot, the live entries of its record, the stuck edges, the configured
// params) but on foot: no stone, no taxi, no transport, no own flying and no flight maps (contract C3). Map thread
FootWay FootWayOf(PlayerbotAI* botAI, TravelRoute::Point const& goal)
{
    DangerRules::Known const* const known = DangerRules::Published();
    TravelGraph const& graph = TravelGraph::Instance();
    // Without links no link counts, and every way would read quiet
    if (!known || known->links.empty() || !DangerRules::TermOn() || !graph.IsReady())
        return FootWay::None;
    Player* bot = botAI->GetBot();
    TeamId const side = bot->GetTeamId();
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    // Quiet ground is the same for a sick bot (Q2): one lookup, and a bot on other ground asks no search (AW.29)
    if (GroundAt(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), level, side) !=
        DangerRules::Ground::Quiet)
        return FootWay::Unquiet;
    PerfMonitorOperation* pmo =
        PerfMonitor::IsEnabled() ? sPerfMonitor.start(PERF_MON_VALUE, "awareness quiet walk", nullptr) : nullptr;
    TravelRoute::Snapshot snapshot = TravelRoute::FillSnapshot(bot, 0);
    snapshot.hasHearthstone = false;
    snapshot.teleports.clear();
    snapshot.allowTransport = false;
    snapshot.knownTaxi.fill(0);
    snapshot.flyOutland = snapshot.flyNorthrend = false;
    snapshot.flySpeed = 0.0f;
    TravelRoute::Request request{snapshot, goal};
    request.refused = FailedAttempts::LiveEntries(botAI->GetTravel().Failures(), getMSTime());
    static TravelRoute::StuckEdges const noStuck{};
    std::shared_ptr<TravelRoute::StuckEdges const> const stuck = TravelRoute::StuckBook::Instance().Current();
    TravelRoute::Params params = TravelRoute::ConfiguredParams();
    params.flightMaps = nullptr;
    TravelRoute::Result const result = TravelRoute::Search(graph, request, stuck ? *stuck : noStuck, params);
    if (pmo)
        pmo->finish();
    if (!result.ok || std::any_of(result.legs.begin(), result.legs.end(),
                                  [](TravelRoute::Leg const& leg) { return leg.type != TravelRoute::LegType::Walk; }))
        return FootWay::None;
    return DangerRules::QuietWay(WayOf(result.legs, snapshot.position, goal, side, level)) ? FootWay::Quiet
                                                                                           : FootWay::Unquiet;
}

bool QuietWalk(PlayerbotAI* botAI, TravelRoute::Point const& goal) { return FootWayOf(botAI, goal) == FootWay::Quiet; }

bool WayJudgeDue(PlayerbotAI* botAI)
{
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    if (!trip)
        return false;
    DangerRules::JudgedPair const last = botAI->awareness ? botAI->awareness->judged : DangerRules::JudgedPair{};
    return DangerRules::WayDue(true, trip->route.waiting, !trip->trip.legs.empty(), trip->tripId, trip->route.requestId,
                               last);
}

void JudgeTripWay(PlayerbotAI* botAI)
{
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    if (!trip || trip->trip.legs.empty())
        return;
    std::unique_ptr<Store>& own = botAI->awareness;
    if (!own)
        own = std::make_unique<Store>();
    own->judged = {trip->tripId, trip->route.requestId};
    // `aw term off` (a lab's walk test) judges nothing: the route was searched without the term
    if (!DangerRules::TermOn())
        return;
    Player* const bot = botAI->GetBot();
    TravelRoute::Point const goal{trip->dest.GetMapId(), trip->dest.GetPositionX(), trip->dest.GetPositionY(),
                                  trip->dest.GetPositionZ()};
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    DangerRules::DangerPart const part =
        WayOf(trip->trip.legs, trip->trip.legs.front().from, goal, bot->GetTeamId(), level);
    // Spared: a GM's order (`route go` names its place), the leaving's walk out (§4.5: out of deadly ground the
    // search's price gives the least deadly way) and a gathered dungeon party's walk in (dungeons WD8a)
    bool const spared =
        !trip->place.empty() || LeaveWalks(botAI) || (DangerRules::Refuses(part) && DungeonCatalog::PartyWalksIn(bot));
    DangerRules::WayVerdict const verdict = DangerRules::JudgeWay(part, spared);
    char const* const choice = DangerRules::WayChoice(verdict);
    if (!choice)
        return;
    std::uint32_t const tripId = trip->tripId;
    char const* const goalWord = RpgStatus::TripGoal(botAI, trip->bindInn);
    DangerRules::WayEffects const effects = DangerRules::EffectsOf(verdict);
    for (std::uint8_t i = 0; i < effects.count; ++i)
        switch (effects.order[i])
        {
            case DangerRules::WayEffect::Record:
            {
                // W2: before the end, so the next search and pick for this goal read the entry
                FailedAttempts::Failure failure;
                failure.goal = TravelLegs::FailurePoint(goal);
                failure.spot = TravelLegs::FailurePoint(
                    {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()});
                botAI->GetTravel().NoteFailure(DangerRules::RECORD_WORD, failure, tripId);
                break;
            }
            case DangerRules::WayEffect::Row:
                // The value is the goal's ground (0 quiet, 1 passable, 2 deadly)
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::Way, choice, goalWord, static_cast<float>(part.goal),
                    {{"deadly_yd", part.deadlyYards}, {"deadly_links", static_cast<float>(part.deadlyLinks)}}, tripId);
                break;
            case DangerRules::WayEffect::End:
                // Last: the end releases the trip
                RpgStatus::End(botAI, StatusEnd::Outcome::Danger,
                               {.source = DangerRules::END_SOURCE, .text = "no safe way"});
                return;
        }
}

bool LeaveDue(PlayerbotAI* botAI)
{
    Store const* const store = botAI->awareness.get();
    // AW55: a test's `leavehold` row holds the judgement (not a leaving under way) until the fixture has placed the bot
    bool const judged = store && store->leaveDue && TestConstraints::LeaveJudged(botAI->testConstraints);
    return store && (judged || store->leaving.active) && botAI->GetBot() && botAI->GetBot()->IsAlive();
}

bool Leaves(PlayerbotAI const* botAI)
{
    Store const* const store = botAI->awareness.get();
    return store && (store->leaveDue || store->leaving.active);
}

bool WalksFromPlayer(PlayerbotAI* botAI)
{
    Store const* const store = botAI->awareness.get();
    return store && store->leaving.cause == AwarenessRules::LeaveCause::Player && LeaveWalks(botAI);
}

void BeginPlayerLeaving(PlayerbotAI* botAI, std::uint32_t mapId, float x, float y, bool fromRise)
{
    Leaving& leaving = OwnStore(botAI).leaving;
    leaving = Leaving{};
    leaving.active = true;
    leaving.cause = AwarenessRules::LeaveCause::Player;
    leaving.startMs = getMSTime();
    leaving.originMap = mapId;
    leaving.originX = x;
    leaving.originY = y;
    leaving.fromRise = fromRise;
    if (fromRise)
        Steering::Clear(botAI, Steering::Source::Recover);
}

void EndLeaving(PlayerbotAI* botAI)
{
    Store& store = OwnStore(botAI);
    // The recovery's watch is armed anew where the bot is now (RecoveryTick)
    store.recoverArm = store.recoverArm || (store.leaving.fromRise && store.recovery.on);
    store.leaving = Leaving{};
}

bool LeaveWalks(PlayerbotAI* botAI)
{
    Store const* const store = botAI->awareness.get();
    if (!store || !store->leaving.active)
        return false;
    Leaving const& leaving = store->leaving;
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    return trip &&
           AwarenessRules::IsLeaveWalk(leaving.walkBegun, leaving.placeMap, leaving.placeX, leaving.placeY,
                                       trip->dest.GetMapId(), trip->dest.GetPositionX(), trip->dest.GetPositionY());
}

void FindLeavePlace(PlayerbotAI* botAI)
{
    Store* const store = botAI->awareness.get();
    Player* const bot = botAI->GetBot();
    if (!store || !bot || store->leaving.searched)
        return;
    Leaving& leaving = store->leaving;
    leaving.searched = true;
    TravelGraph const& graph = TravelGraph::Instance();
    if (!graph.IsReady() || bot->GetMapId() != leaving.originMap)
        return;
    bool const fromPlayer = leaving.cause == AwarenessRules::LeaveCause::Player;
    WorldPvp::Cover const threats = fromPlayer ? WorldPvp::LookForCover(botAI) : WorldPvp::Cover();
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    float const bx = bot->GetPositionX();
    float const by = bot->GetPositionY();
    float best = AwarenessRules::LEAVE_SEARCH_YARDS;
    WorldPvp::Retreat bestWay = WorldPvp::Retreat::Past;
    for (std::uint32_t const index : graph.NearestNodes(bot->GetMapId(), bx, by, bot->GetPositionZ(), LEAVE_NODES))
    {
        TravelGraphNode const& node = graph.GetNode(index);
        float const yards = AwarenessRules::PlanarDistance(bx, by, node.x, node.y);
        WorldPvp::Retreat const way =
            fromPlayer ? WorldPvp::JudgeRetreat(threats, {bx, by, bot->GetPositionZ()}, {node.x, node.y, node.z},
                                                AwarenessRules::PICTURE_YARDS)
                       : bestWay;
        if (node.waitStop || yards > AwarenessRules::LEAVE_SEARCH_YARDS || way < bestWay ||
            (way == bestWay && yards > best) ||
            AwarenessRules::PlanarDistance(leaving.originX, leaving.originY, node.x, node.y) <
                AwarenessRules::LEAVE_AWAY_YARDS ||
            (leaving.walkedBefore && AwarenessRules::PlanarDistance(leaving.beforeX, leaving.beforeY, node.x, node.y) <
                                         AwarenessRules::LEAVE_AWAY_YARDS) ||
            GroundAt(node.mapId, node.x, node.y, node.z, level, bot->GetTeamId()) == DangerRules::Ground::Deadly)
            continue;
        best = yards;
        bestWay = way;
        leaving.placeFound = true;
        leaving.placeMap = node.mapId;
        leaving.placeX = node.x;
        leaving.placeY = node.y;
        leaving.placeZ = node.z;
    }
}

void JudgeLeave(PlayerbotAI* botAI)
{
    Store* const store = botAI->awareness.get();
    Player* const bot = botAI->GetBot();
    if (!store || !bot || !bot->IsAlive())
        return;
    store->leaveDue = false;
    // The walk a death cut ends first, so the judgement reads no trip: Interrupted records no failed attempt, and the
    // Status row and the trip's abort row name why
    if (HeldTrip const* const walk = botAI->GetTravel().Trip(); walk && walk->tripId == store->droppedWalk)
    {
        StatusEnd::Note note;
        note.word = "leave_died";
        RpgStatus::End(botAI, StatusEnd::Outcome::Interrupted, note);
    }
    store->droppedWalk = 0;
    AwarenessRules::LeaveFacts facts;
    facts.sick = bot->HasAura(Upkeep::SPELL_RESURRECTION_SICKNESS);
    std::uint8_t const level = static_cast<std::uint8_t>(std::min<std::uint32_t>(bot->GetLevel(), 255));
    facts.ground = GroundAt(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), level,
                            bot->GetTeamId(), facts.sick ? DangerRules::SICK : DangerRules::HEALTHY);
    facts.deathsInRow = DeathsInRow(botAI);
    facts.ownedByPlayer = BotKind::StandsWithPerson(botAI);  // GC5: a company member stays where it was raised
    facts.inBattleground = SidePlans::InMatch(bot);
    AwarenessRules::LeaveCause const cause = AwarenessRules::LeaveAtRise(facts);
    if (cause == AwarenessRules::LeaveCause::Stay)
        return;
    HeldTrip const* const trip = botAI->GetTravel().Trip();
    TravelRoute::Point const spot{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    TravelRoute::Point goal = spot;
    std::uint32_t tripId = 0;
    bool sickEndRecords = false;
    if (trip)
    {
        goal = {trip->dest.GetMapId(), trip->dest.GetPositionX(), trip->dest.GetPositionY(), trip->dest.GetPositionZ()};
        tripId = trip->tripId;
        // The sickness rule's end of this trip writes the goal itself after the trip's third death (AbortTrip)
        sickEndRecords = facts.sick && TravelLegs::SickEndFailure(trip->trip, goal, spot).has_value();
    }
    AwarenessRules::LeaveEffects const effects =
        AwarenessRules::LeaveEffectsOf(cause, facts.sick, trip != nullptr, sickEndRecords);
    for (std::uint8_t i = 0; i < effects.count; ++i)
        switch (effects.order[i])
        {
            case AwarenessRules::LeaveEffect::Record:
            {
                // Before the end, so the planner's next pick and the next search read the entry (V7)
                FailedAttempts::Failure failure;
                failure.goal = TravelLegs::FailurePoint(goal);
                failure.spot = TravelLegs::FailurePoint(spot);
                botAI->GetTravel().NoteFailure(DangerRules::RECORD_WORD, failure, tripId);
                break;
            }
            case AwarenessRules::LeaveEffect::Row:
                // The value is the row's deaths; the ground where the bot rose (0 quiet, 1 passable, 2 deadly)
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Leave, "leave", AwarenessRules::LeaveWord(cause),
                                   static_cast<float>(facts.deathsInRow),
                                   {{"ground", static_cast<float>(facts.ground)}, {"sick", facts.sick ? 1.0f : 0.0f}},
                                   tripId);
                break;
            case AwarenessRules::LeaveEffect::End:
                // Last: the goal is given up, the bot rests and recovers (the held trip's abort: abort:danger)
                RpgStatus::Start(botAI, NewRpgInfo::Rest{}, "leave", StatusEnd::Outcome::Danger);
                // The leaving's steps follow from the next tick (LeaveStep, the action `leave danger`)
                store->leaving = Leaving{};
                store->leaving.active = true;
                store->leaving.cause = cause;
                store->leaving.startMs = store->roseMs;
                store->leaving.originMap = store->roseMap;
                store->leaving.originX = store->roseX;
                store->leaving.originY = store->roseY;
                return;
        }
}
}  // namespace Awareness
