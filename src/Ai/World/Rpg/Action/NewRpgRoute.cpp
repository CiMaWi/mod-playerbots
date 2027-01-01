/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "AreaDefines.h"
#include "Awareness.h"
#include "BankRulesInput.h"
#include "BankVisit.h"
#include "BotMotion.h"
#include "BotStepRows.h"
#include "BotTraitMgr.h"
#include "BotTravel.h"
#include "BroadcastHelper.h"
#include "CellImpl.h"
#include "ChatHelper.h"
#include "CheckMountStateAction.h"
#include "DBCStores.h"
#include "ErrandRules.h"
#include "ErrandTypes.h"
#include "EventLog.h"
#include "G3D/Vector2.h"
#include "GameObjectModel.h"
#include "GameTime.h"
#include "GoToRules.h"
#include "GossipDef.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "GroundRules.h"
#include "IVMapMgr.h"
#include "InventorySlots.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "MailVisit.h"
#include "Map.h"
#include "MapMgr.h"
#include "ModelIgnoreFlags.h"
#include "MotionMaster.h"
#include "MountRules.h"
#include "MoveSpline.h"
#include "MoveSplineInit.h"
#include "NewRpgAction.h"
#include "NewRpgErrandInternal.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgStrategy.h"
#include "NewRpgTriggers.h"
#include "Object.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Pet.h"
#include "PlannerBotState.h"
#include "PlannerIndexes.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotFactory.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestIndex.h"
#include "Random.h"
#include "RandomPlayerbotMgr.h"
#include "RouteService.h"
#include "RpgNavMeshSnap.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "SpellInfo.h"
#include "StartingHistoryRules.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "TestOrders.h"
#include "Timer.h"
#include "Trainer.h"
#include "Transport.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelMgr.h"
#include "TravelProgress.h"
#include "TravelTransportGeometry.h"
#include "UpkeepNeedRules.h"
#include "UpkeepRules.h"
#include "WaypointMovementGenerator.h"
#include "World.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"
#include "WorldTravelRules.h"

using namespace NewRpgInternal;

namespace NewRpgInternal
{
// A route exists only once the graph is ready (the route service answers only then), and it never changes after
TravelRoute::Point GraphNodeAt(std::uint32_t index)
{
    TravelGraphNode const& node = TravelGraph::Instance().GetNode(index);
    return {node.mapId, node.x, node.y, node.z};
}

// The navmesh tile under a point is loaded (PathGenerator::HaveTile): the engine loads a grid's tiles with the grid,
// and a path call to a point on an unloaded tile answers the straight line whatever the ground
bool NavTileLoaded(Player* bot, TravelRoute::Point const& at)
{
    dtNavMesh const* const mesh = bot->GetMap()->GetMapCollisionData().GetMMapData().GetNavMesh();
    if (!mesh)
        return false;
    int tx = -1;
    int ty = -1;
    float const point[3] = {at.y, at.z, at.x};
    mesh->calcTileLoc(point, &tx, &ty);
    return tx >= 0 && ty >= 0 && mesh->getTileAt(tx, ty, 0) != nullptr;
}

TravelLegs::LinkRowOf<std::span<TravelGraphPoint const>> WalkLinkRow(std::uint32_t from, std::uint32_t to)
{
    TravelGraph const& graph = TravelGraph::Instance();
    TravelWalk::Rows<TravelGraphLink> const rows = TravelWalk::PickRows<TravelGraphLink>(
        [&graph](std::uint32_t node) { return graph.LinksOf(node); }, from, to,
        [](TravelGraphLink const& link) { return link.type == TravelLinkType::Walk; });
    if (!rows.link)
        return {};
    return {graph.PathOf(*rows.link), rows.reversed, graph.IndexOfLink(*rows.link)};
}
}  // namespace NewRpgInternal

namespace
{
// Logic cost LG4: the row of a part of the travel step (a literal name, found when PerfMonitor is on)
PerformanceData* TravelRow(std::string_view name)
{
    return PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, name) : nullptr;
}

// WT58: the graph link a walk leg walks now, between waypoints[next - 1] and waypoints[next]; none on the walks
// between the bot, the graph and the goal, and on every other leg
std::pair<std::uint32_t, std::uint32_t> WalkLinkEnds(TravelLegs::Trip const& trip)
{
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != TravelRoute::LegType::Walk)
        return {TravelLegs::NO_NODE, TravelLegs::NO_NODE};
    return TravelLegs::StuckEdge(trip);
}

// The links a walk leg walks along: walk links only (a wait point's link to its stop is part of its ride, WT.56)
bool WalkableLink(TravelGraphLink const& link) { return link.type == TravelLinkType::Walk; }

// A walk leg's order along its graph link (TravelWalkRules.h): the link's next stored point, else target (the far
// node, or a waypoint off the graph). The points stay in the graph; the trip holds an index
TravelRoute::Point WalkLinkTarget(TravelLegs::Trip& trip, TravelRoute::Point const& bot,
                                  TravelRoute::Point const& target)
{
    TravelWalk::LinkWalk& walk = trip.walk;
    auto const [from, to] = WalkLinkEnds(trip);
    if (from == TravelLegs::NO_NODE)
    {
        walk = {};
        return target;
    }
    TravelGraph const& graph = TravelGraph::Instance();
    if (!walk.On(from, to))
    {
        auto const [points, reversed, link] = WalkLinkRow(from, to);
        TravelWalk::Begin(walk, from, to, link, points, reversed, graph.GetNode(from), graph.GetNode(to));
        // PA163: a waypoint standing on the link away from its node (a join at a stored point) starts the walk there:
        // the first point of the link ahead of it, never the points behind
        TravelLegs::Waypoint const& start = trip.waypoints[trip.next - 1];
        if (walk.mode == TravelWalk::Mode::Stored && start.node == from &&
            TravelWalk::Distance(start.at, graph.GetNode(from)) > TravelLegs::SAME_POINT_YARDS)
        {
            std::uint32_t const ahead = TravelLegs::FirstAhead(points, reversed, start.at);
            walk.point = TravelWalk::NextPoint(points, reversed, ahead ? ahead - 1 : TravelWalk::NO_POINT, start.at,
                                               graph.GetNode(to));
            walk.after =
                walk.point == TravelWalk::NO_POINT
                    ? TravelWalk::NO_POINT
                    : TravelWalk::NextPoint(points, reversed, walk.point,
                                            TravelWalk::PointAt(points, reversed, walk.point), graph.GetNode(to));
        }
    }
    if (walk.mode != TravelWalk::Mode::Stored)
        return target;
    std::span<TravelGraphPoint const> const points = graph.PathOf(graph.GetLink(walk.link));
    std::uint32_t const point = TravelWalk::Target(walk, points, bot, graph.GetNode(to));
    if (point == TravelWalk::NO_POINT)
        return target;
    TravelGraphPoint const& at = TravelWalk::PointAt(points, walk.reversed, point);
    return {at.mapId, at.x, at.y, at.z};
}

static_assert(TravelWalk::PATH_NORMAL == PATHFIND_NORMAL && TravelWalk::PATH_INCOMPLETE == PATHFIND_INCOMPLETE &&
                  TravelWalk::PATH_NOPATH == PATHFIND_NOPATH &&
                  TravelWalk::PATH_NOT_USING_PATH == PATHFIND_NOT_USING_PATH &&
                  TravelWalk::PATH_SHORT == PATHFIND_SHORT,
              "TravelWalk::Accepts reads the engine's PathType bits");

// WT56: a walk leg's walk off the graph (the bot's start to its first node, the last node to the goal, a direct walk)
// is probed on the navmesh once, from where the bot stands when it starts it (NewRpgInternal::ProbeWalkPiece: one
// search, the order's own call to the walk's end, judged as the order; pathing PA115b). A walk to a point
// on an unloaded tile, or on a map without a navmesh, is not probed (the follower's judged order to the waypoint
// itself); the trip's goal walk ends in a region round the goal (pathing PA.40) and is refused as fragment when the
// goal is not reachable from the walk's start (WT64i), and any other end is the search's to judge (pathing PA115b).
// Walked: target becomes the probed point to order next. False: the navmesh refused it. tripId: the trip's id
bool WalkPieceTarget(Player* bot, TravelLegs::Trip& trip, uint32 tripId, TravelRoute::Point const& at,
                     TravelRoute::Point& target)
{
    if (trip.walk.Active() || trip.legIdx >= trip.legs.size() ||
        trip.legs[trip.legIdx].type != TravelRoute::LegType::Walk || trip.next == 0 ||
        trip.next >= trip.waypoints.size())
        return true;
    TravelLegs::Waypoint const& from = trip.waypoints[trip.next - 1];
    TravelLegs::Waypoint const& to = trip.waypoints[trip.next];
    if ((from.node != TravelLegs::NO_NODE && to.node != TravelLegs::NO_NODE) || to.at.mapId != bot->GetMapId() ||
        TravelRoute::Distance(target, to.at) > TravelLegs::WAYPOINT_YARDS)
        return true;  // a graph link (WalkLinkTarget), another map, or an order that is not the waypoint (a quay)
    TravelWalk::PieceWalk& piece = trip.piece;
    if (!piece.For(trip.legIdx, trip.next))
    {
        // The trip's goal walk ends in a region round the goal (pathing PA47, PA.40): searched with the goal's reach
        // from the walk's start, its end on the floor the walk arrives on, and the walk is probed to it; a goal not
        // reachable from there refuses the walk as fragment (TravelWalk::LastWalkEnd). A goal under water has no floor
        // that the region's search reaches: the walk is probed to the goal itself, through the water (WM8b)
        bool const goal = TravelLegs::IsGoalWaypoint(trip, trip.next);
        bool const endLoaded = NavTileLoaded(bot, to.at);
        float const goalReach = TravelLegs::WaypointReach(trip, trip.next);
        NewRpgInternal::RegionEnd region;
        bool searched = false;
        uint32 const now = getMSTime();
        if (goal && endLoaded && NavTileLoaded(bot, at) &&
            !BotMotion::WaterHolds(*bot->GetMap(), bot->GetPhaseMask(), to.at.x, to.at.y, to.at.z))
        {
            // The same occupants and claims as an approach's (NewRpgInternal::StandOccupants, by place)
            StandRules::Target const place = StandRules::ForPlace(to.at.x, to.at.y, to.at.z, goalReach);
            PerfMonitorScope const regionRow(TravelRow("travel walk region"));
            region = NewRpgInternal::AskRegion(bot, {at.x, at.y, at.z}, place,
                                               NewRpgInternal::StandOccupants(bot, place, now),
                                               static_cast<float>(rand_norm()));
            searched = true;
        }
        bool const standFound = searched && region.step == StandRules::RegionStep::Take;
        if (standFound)
            NewRpgInternal::ClaimStand(bot, region.end[0], region.end[1], region.end[2], now);
        TravelWalk::GoalEnd const end = TravelWalk::LastWalkEnd(
            goal, standFound,
            searched && region.step == StandRules::RegionStep::Unreachable &&
                region.way.why != TravelWalk::ProbeWhy::NoStart && !TravelWalk::DiveWord(region.way.why));
        TravelRoute::Point const aim =
            end.atStand ? TravelRoute::Point{to.at.mapId, region.end[0], region.end[1], region.end[2]} : to.at;
        float const reach =
            end.atStand ? std::max(TravelWalk::REACH_YARDS, goalReach - TravelRoute::Distance(aim, to.at)) : goalReach;
        piece = NewRpgInternal::ProbeWalkPiece(bot, at, aim, reach, end.fragment, NavTileLoaded(bot, at) && endLoaded);
        piece.standEnd = end.atStand;
        piece.end = {aim.x, aim.y, aim.z};
        // Not probed: a trip row says why (WT70g, the night checks count such walks and how their trips end); no
        // points, the waypoint itself
        if (piece.probe == TravelWalk::Probe::None)
        {
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "walk_unprobed", "no_tile",
                               TravelRoute::Distance(at, to.at), {{"leg", static_cast<float>(trip.legIdx + 1)}},
                               tripId);
            piece.probe = TravelWalk::Probe::Walk;
        }
        piece.leg = trip.legIdx;
        piece.next = trip.next;
        if (piece.Refused())
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Trip, TravelWalk::RefusalChoice(TravelWalk::RefusalCaller::TripWalk),
                TravelWalk::RefusalReason(piece.probe, piece.why), TravelRoute::Distance(at, to.at),
                {{"to_x", to.at.x}, {"to_y", to.at.y}, {"steps", static_cast<float>(piece.steps)}}, tripId);
        if (piece.Refused())
            LOG_INFO("playerbots",
                     "[Route] {} walk leg {}/{} off the graph from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, "
                     "{:.1f}) refused by the navmesh: {} {}",
                     bot->GetName(), trip.legIdx + 1, trip.legs.size(), at.x, at.y, at.z, to.at.x, to.at.y, to.at.z,
                     TravelWalk::ProbeWord(piece.probe), TravelWalk::WhyWord(piece.why));
    }
    if (piece.Refused())
        return false;
    TravelRoute::Point const end =
        piece.standEnd ? TravelRoute::Point{to.at.mapId, piece.end.x, piece.end.y, piece.end.z} : to.at;
    std::uint32_t const point = TravelWalk::PieceTarget(piece, at, end);
    if (point != TravelWalk::NO_POINT)
        target = {target.mapId, piece.orders[point].x, piece.orders[point].y, piece.orders[point].z};
    else if (piece.standEnd)
        target = end;  // the walk's last yards end at the stand point, not on the goal's spot
    return true;
}

// A portal or static portal leg taken as done (pathing PA164): its trip decision row portal_done with where the bot
// stood when the rule judged it (x, y and z, which no stream carries) and its 3D yards from the leg's arrival (-1 on
// another map); in the debug log the leg's ends with their graph node ids. One row per portal leg, nothing per tick
void LogPortalDone(Player* bot, HeldTrip const& data, uint32 index, TravelRoute::Point const& at)
{
    TravelRoute::Leg const& leg = data.trip.legs[index];
    float const yards = at.mapId == leg.to.mapId ? TravelRoute::Distance(at, leg.to) : -1.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "portal_done", TravelRoute::LegTypeWord(leg.type),
                       yards, {{"x", at.x}, {"y", at.y}, {"z", at.z}}, data.tripId);
    if (!sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        return;
    TravelGraph const& graph = TravelGraph::Instance();
    uint32 const fromNode = leg.nodes.empty() ? 0 : graph.GetNode(leg.nodes.front()).id;
    uint32 const toNode = leg.nodes.empty() ? 0 : graph.GetNode(leg.nodes.back()).id;
    LOG_DEBUG("playerbots",
              "[Route] {} portal_done {} leg {}/{} object {}: judged at map {} ({:.1f}, {:.1f}, {:.1f}), now at map {} "
              "({:.1f}, {:.1f}, {:.1f}); from node {} map {} ({:.1f}, {:.1f}, {:.1f}) to node {} map {} ({:.1f}, "
              "{:.1f}, {:.1f}); {:.1f} yd from the arrival, {:.1f} yd from the departure",
              bot->GetName(), TravelRoute::LegTypeWord(leg.type), index + 1, data.trip.legs.size(), leg.object,
              at.mapId, at.x, at.y, at.z, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
              bot->GetPositionZ(), fromNode, leg.from.mapId, leg.from.x, leg.from.y, leg.from.z, toNode, leg.to.mapId,
              leg.to.x, leg.to.y, leg.to.z, yards,
              at.mapId == leg.from.mapId ? TravelRoute::Distance(at, leg.from) : -1.0f);
}

constexpr float FLY_SAMPLE_YARDS = 50.0f;  // the real-height check samples the ground ahead this far apart
constexpr uint32 FLY_SAMPLES_MAX = 8;      // and at most this often per waypoint

// A landing refused by the landing check (no outdoor point joined to it, PA56): the fly leg's failed row says so
constexpr char const* LANDING_NONE_JOINED = "none_joined";

// The real-height check's samples (WU10): the ground between the bot and its next waypoint in the air, buildings
// included (vmap), searched down from far above the flight line so a roof above it counts too
std::vector<float> SampleFlightGround(Player* bot, TravelRoute::Point const& target)
{
    float const fromX = bot->GetPositionX();
    float const fromY = bot->GetPositionY();
    float const yards = std::hypot(target.x - fromX, target.y - fromY);
    uint32 const count = std::clamp<uint32>(static_cast<uint32>(yards / FLY_SAMPLE_YARDS) + 1, 1, FLY_SAMPLES_MAX);
    float const top = std::max(target.z, bot->GetPositionZ()) + TravelLegs::FLY_RAISE_CAP_YARDS;
    std::vector<float> samples;
    samples.reserve(count);
    for (uint32 i = 1; i <= count; ++i)
    {
        float const share = static_cast<float>(i) / static_cast<float>(count);
        samples.push_back(bot->GetMapHeight(fromX + (target.x - fromX) * share, fromY + (target.y - fromY) * share, top,
                                            true, 2.0f * TravelLegs::FLY_RAISE_CAP_YARDS));
    }
    return samples;
}

// A fly leg's mount (WU10): off a ground mount, then the bot's fastest flying mount (CheckMountStateAction::
// CastFlyingMount; the engine's "check mount state" refused a bot standing still on open ground, WU11b), as the mount
// owner's policy allows (AskMountPolicy, WT44). A try in combat, while casting, while the bot loots or where it cannot
// take off is skipped and does not count (the follower asks again; the last fails the leg at once); so is a try while
// the bot moves or sits: the cast checks refuse it in the tick of the stop (WU11b: Edhoon's "cast result 255, moving
// true"), so it stops or stands up now and casts later. A counted try that starts no cast leaves its word for the
// fly_leg_failed row (the policy's nomount or on_foot; no_strategy; no_mount: no flying mount; refused: every cast)
bool MountToFly(Player* bot, PlayerbotAI* botAI, TravelLegs::Trip& trip, uint32 nowMs)
{
    if (bot->IsInCombat() || bot->IsNonMeleeSpellCast(true) || CheckMountStateAction::NoTakeoffHere(bot))
        return true;
    MountRules::Verdict const verdict = CheckMountStateAction::AskMountPolicy(bot, botAI, MountRules::Kind::Flying);
    auto const step = TravelLegs::TakeFlyTry(trip, verdict, !bot->isMoving() && bot->IsStandState(), nowMs);
    if (step == MountRules::FlyTry::Wait || step == MountRules::FlyTry::Refused)
        return true;
    if (step == MountRules::FlyTry::Settle)
    {
        if (bot->isMoving())
            BotMotion::Stop(botAI, *bot);
        if (!bot->IsStandState())
            bot->SetStandState(UNIT_STAND_STATE_STAND);
        return true;
    }
    CheckMountStateAction::Dismount(bot, MountRules::How::Fly);
    if (!botAI->HasStrategy("mount", BOT_STATE_NON_COMBAT))
        trip.mountWhy = "no_strategy";
    else
        trip.mountWhy = CheckMountStateAction::CastFlyingMount(bot, botAI);
    return true;
}

// Why a fly leg's takeoff failed (the fly_leg_failed row's word): where the bot stands (NoTakeoffHere's words), else
// the last try's refusal, else what the tries left: a ground mount (ground_mount) or none after the cast (no_mount)
char const* TakeoffWord(Player* bot, TravelLegs::Trip const& trip)
{
    if (char const* here = CheckMountStateAction::NoTakeoffHere(bot))
        return here;
    if (*trip.mountWhy)
        return trip.mountWhy;
    return bot->IsMounted() ? "ground_mount" : "no_mount";
}

TravelRoute::Point BotPoint(Player* bot)
{
    return {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
}

// The failed leg or trip as the record of failed attempts keys it (TravelLegs::FailureOf)
FailedAttempts::Failure FailureOf(Player* bot, HeldTrip const& data)
{
    return TravelLegs::FailureOf(
        data.trip, {data.dest.GetMapId(), data.dest.GetPositionX(), data.dest.GetPositionY(), data.dest.GetPositionZ()},
        BotPoint(bot));
}

// Mounted with a flight aura (TravelLegs::Observation::flyingMount)
bool OnFlyingMount(Player* bot)
{
    return bot->IsMounted() && (bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura());
}

// A done or failed walk or fly leg's time into the bot's travel shares (upkeep WU14, the riding ranks' worth); the
// area where it ended tells whether a flying mount would fly there (FlightMap's open areas)
void NoteTravelShares(PlayerbotAI* botAI, Player* bot, TravelRoute::LegType type, uint32 legMs, uint32 nowMs)
{
    constexpr uint32 SPELL_COLD_WEATHER_FLYING = 54197;
    WorldTravel::LegKind const kind = type == TravelRoute::LegType::Walk  ? WorldTravel::LegKind::Walk
                                      : type == TravelRoute::LegType::Fly ? WorldTravel::LegKind::Fly
                                                                          : WorldTravel::LegKind::Other;
    AreaTableEntry const* area = sAreaTableStore.LookupEntry(bot->GetAreaId());
    bool const open = area && area->IsFlyable() && !(area->flags & AREA_FLAG_NO_FLY_ZONE) &&
                      area->ID != AREA_WINTERGRASP && area->zone != AREA_WINTERGRASP;
    uint8 const shares = WorldTravel::LegShares(kind, bot->GetMapId(), open, bot->HasSpell(SPELL_COLD_WEATHER_FLYING));
    WorldTravel::SlotMeasure& measure =
        botAI->GetAiObjectContext()->GetValue<WorldTravel::SlotMeasure>("slot measure")->RefGet();
    WorldTravel::NoteTravelLeg(measure, shares, legMs, nowMs);
}

}  // namespace

namespace NewRpgInternal
{
// PA117c (pathing PA.26 item 2): on a walk leg the trip leaves its route for the goal near the goal, or joins it at a
// node ahead near its start (TravelLegs::AskLeave, TakeLeave, AskJoin, TakeJoin: each asked once per waypoint, a
// leave first; asked by the route's length, never the straight line: PA.26 item 2). The mesh's way is a corner search
// from the bot bounded at the ask's yards (NewRpgInternal::BoundedWalk; a join's nodes one by one, the farthest first,
// until one is found); nothing is taken into a walk the record of failed attempts refuses. The new piece is then
// probed and walked as every walk off the graph (WalkPieceTarget: the goal walk ends at its stand point); a held graph
// link's walk ends first. Not on a transport, in a taxi or a test's freewalk (its teleport ends the walk leg). Rows:
// the trip decisions leave and join (the walked yards; the route's rest or the join's bound, the graph node not
// walked onto or joined and the nodes skipped, or, at a stored point (PA163), its link's start node and its index).
// Returns whether the leg in hand changed
bool TakeShortcut(PlayerbotAI* botAI, Player* bot, HeldTrip& data)
{
    TravelLegs::Trip& trip = data.trip;
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != TravelRoute::LegType::Walk ||
        trip.next == 0 || trip.next >= trip.waypoints.size() || bot->GetTransport() || bot->IsInFlight() ||
        TestConstraints::WalksFree(botAI->testConstraints))
        return false;
    TravelGraph const& graph = TravelGraph::Instance();
    TravelRoute::Point const at = BotPoint(bot);
    TravelRoute::Point const goal = trip.legs.back().to;
    // A waypoint pair's walked yards: a walk link's stored points; from a node to the goal the goal's nodes by walked
    // yards (EndsByWalk, HeldTrip::goalWalks); -1 (straight) elsewhere
    auto const knownYards = [&graph, &data, &goal](TravelLegs::Waypoint const& from, TravelLegs::Waypoint const& to)
    {
        if (from.node == TravelLegs::NO_NODE)
            return -1.0f;
        if (to.node == TravelLegs::NO_NODE)
        {
            if (TravelRoute::Distance(to.at, goal) > TravelLegs::SAME_POINT_YARDS)
                return -1.0f;
            for (auto const& [node, yards] : data.goalWalks)
                if (node == from.node)
                    return yards;
            return -1.0f;
        }
        TravelWalk::Rows<TravelGraphLink> const rows = TravelWalk::PickRows<TravelGraphLink>(
            [&graph](std::uint32_t node) { return graph.LinksOf(node); }, from.node, to.node, WalkableLink);
        if (!rows.link)
            return -1.0f;
        // A waypoint a join put on the link's stored point (its node kept): the yards from that point on, not the
        // whole link's (PA163b)
        if (TravelWalk::Distance(from.at, graph.GetNode(from.node)) > TravelLegs::SAME_POINT_YARDS)
        {
            std::span<TravelGraphPoint const> const points = graph.PathOf(*rows.link);
            if (!points.empty())
                return TravelLegs::StoredYardsLeft(points, rows.reversed, from.at, graph.GetNode(to.node));
        }
        return rows.link->pathLength;
    };
    // The piece in hand's walked yards on a held walk link: its stored points from the bot onward (pathing G509,
    // TravelLegs::StoredYardsLeft); -1 (straight) off the graph or on a link without points
    auto const pieceYards =
        [&graph](TravelLegs::Waypoint const& from, TravelLegs::Waypoint const& to, TravelRoute::Point const& bot)
    {
        if (from.node == TravelLegs::NO_NODE || to.node == TravelLegs::NO_NODE)
            return -1.0f;
        TravelWalk::Rows<TravelGraphLink> const rows = TravelWalk::PickRows<TravelGraphLink>(
            [&graph](std::uint32_t node) { return graph.LinksOf(node); }, from.node, to.node, WalkableLink);
        if (!rows.link)
            return -1.0f;
        std::span<TravelGraphPoint const> const points = graph.PathOf(*rows.link);
        return points.empty() ? -1.0f : TravelLegs::StoredYardsLeft(points, rows.reversed, bot, graph.GetNode(to.node));
    };
    // A walk link's stored points in walking order, and whether it is a road link (both nodes road nodes, PA.51:
    // TravelNodeKind::Road; PA.26 item 4: a road node links to road neighbours): for the leave's and join's rules
    auto const linkOf = [&graph](TravelLegs::Waypoint const& from, TravelLegs::Waypoint const& to)
    {
        TravelLegs::StoredLinkOf<std::span<TravelGraphPoint const>> link;
        TravelWalk::Rows<TravelGraphLink> const rows = TravelWalk::PickRows<TravelGraphLink>(
            [&graph](std::uint32_t node) { return graph.LinksOf(node); }, from.node, to.node, WalkableLink);
        if (!rows.link)
            return link;
        link.points = graph.PathOf(*rows.link);  // in place: asked per tick, no copy
        link.reversed = rows.reversed;
        link.road = graph.GetNode(from.node).kind == TravelNodeKind::Road &&
                    graph.GetNode(to.node).kind == TravelNodeKind::Road;
        return link;
    };
    // A leave's or join's row (three alternatives at most): the ask's length (first word), then a node, and the nodes
    // skipped; for a stored point (PA163) the link's start node and the point's index in walking order instead
    auto const rowOf = [&graph, &trip](char const* first, float length, TravelLegs::ShortcutAsk const& ask)
    {
        if (ask.point != TravelWalk::NO_POINT)
            return WorldLogFormat::Alternatives{{first, length},
                                                {"node", static_cast<float>(graph.GetNode(ask.linkFrom).id)},
                                                {"point", static_cast<float>(ask.point)}};
        return WorldLogFormat::Alternatives{{first, length},
                                            {"node", static_cast<float>(graph.GetNode(trip.shortcutNode).id)},
                                            {"skipped", static_cast<float>(trip.shortcutSkipped)}};
    };
    // The record's refused walks off the graph (TravelRoute::Refusals), read at the first ask that needs them
    std::optional<TravelRoute::Refusals> refusals;
    auto const refused = [&](TravelRoute::Point const& from, TravelRoute::Point const& to)
    {
        if (!refusals)
        {
            TravelRoute::Request request;
            request.refused = FailedAttempts::LiveEntries(botAI->GetTravel().Failures(), getMSTime());
            request.blocked = botAI->GetTravel().BlockedSpots();
            refusals = TravelRoute::RefusalsOf(request);
        }
        return refusals->AvoidsWalk(from, to);
    };
    std::optional<TravelLegs::ShortcutAsk> ask;
    {
        PerfMonitorScope asks(TravelRow("travel shortcut asks"));
        ask = TravelLegs::AskLeaveOn(trip, at, GraphNodeAt, knownYards, pieceYards, linkOf);
    }
    if (ask)
    {
        float const rest = ask->boundYards;
        // The goal walk's region search is bounded by GoTo::ApproachBound (pathing PA115e): a leave beyond it would be
        // refused there (no_walk); the route goes on instead
        float const bound = std::min(rest, ::GoTo::ApproachBound(TravelRoute::Distance(at, ask->to)));
        std::optional<float> walked;
        if (!refused(trip.waypoints[trip.next - 1].at, ask->to))
        {
            PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Travel::Shortcut")
                                                            : nullptr);
            walked = NewRpgInternal::BoundedWalk(bot, {at.x, at.y, at.z}, {ask->to.x, ask->to.y, ask->to.z}, bound);
        }
        TravelWalk::LinkWalk const held = trip.walk;
        if (TravelLegs::TakeLeave(trip, *ask, walked))
        {
            LogWalkLink(bot, data, held, true);
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "leave", "shorter", *walked,
                               rowOf("rest", rest, *ask), data.tripId);
            LogWalkPiece(bot, trip, "leaves its route");
            return true;
        }
        LOG_DEBUG("playerbots",
                  "[Route] {} stays on its route {:.0f} yd from its goal: the mesh's way {:.0f} yd, the route's rest "
                  "{:.0f} yd, the search's bound {:.0f} yd",
                  bot->GetName(), TravelRoute::Distance(at, ask->to), walked.value_or(-1.0f), rest, bound);
    }
    std::vector<TravelLegs::JoinCandidate> candidates;
    {
        PerfMonitorScope asks(TravelRow("travel shortcut asks"));
        candidates = TravelLegs::AskJoinOn(trip, at, knownYards, linkOf);
    }
    if (candidates.empty())
        return false;
    TravelLegs::BoundGoalJoin(trip, candidates,
                              ::GoTo::ApproachBound(TravelRoute::Distance(at, trip.waypoints.back().at)));
    // Farthest first, as TakeJoin takes them: the first way within its bound ends the asks
    std::vector<std::optional<float>> walked(candidates.size());
    for (std::size_t index = 0; index < candidates.size(); ++index)
    {
        TravelLegs::ShortcutAsk const& join = candidates[index].ask;
        if (refused(trip.waypoints[0].at, join.to))
            continue;

        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Travel::Shortcut")
                                                        : nullptr);
        walked[index] =
            NewRpgInternal::BoundedWalk(bot, {at.x, at.y, at.z}, {join.to.x, join.to.y, join.to.z}, join.boundYards);
        if (walked[index] && *walked[index] <= join.boundYards)
            break;
    }
    if (!TravelLegs::TakeJoin(trip, candidates, walked))
    {
        LOG_DEBUG("playerbots", "[Route] {} keeps its route's start: {} nodes ahead asked, none joined", bot->GetName(),
                  candidates.size());
        return false;
    }
    for (std::size_t index = 0; index < candidates.size(); ++index)
    {
        if (!walked[index] || TravelRoute::Distance(candidates[index].ask.to, trip.waypoints[trip.next].at) > 0.01f)
            continue;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "join", "shorter", *walked[index],
                           rowOf("bound", candidates[index].ask.boundYards, candidates[index].ask), data.tripId);
        break;
    }
    LogWalkPiece(bot, trip, "joins its route");
    return true;
}
}  // namespace NewRpgInternal

bool TravelKeepsOnFoot(PlayerbotAI* botAI)
{
    // The engine's facts for TravelLegs::KeepsOnFoot (G411: one rule for every status)
    auto const* const errands = std::get_if<NewRpgInfo::Errands>(&botAI->rpgInfo.data);
    TravelLegs::OnFootFacts facts;
    if (errands && errands->arrived && errands->stop < errands->stops.size())
    {
        std::vector<WorldTravel::ErrandTask> const& tasks = errands->stops[errands->stop].tasks;
        facts.errandVisit = WorldTravel::TaskToDo(tasks, WorldTravel::ErrandStep::Tame) ||
                            WorldTravel::TaskToDo(tasks, WorldTravel::ErrandStep::Stable);
    }
    facts.vesselOff = botAI->GetTravel().VesselOff().trip.offFirst.sinceMs != 0;
    auto const* const data = botAI->GetTravel().Trip();
    facts.trip = data ? &data->trip : nullptr;
    if (TravelLegs::KeepsOnFoot(facts))
        return true;
    facts.followEdge = NewRpgInternal::FollowNearsEdge(botAI, botAI->GetBot());
    return TravelLegs::KeepsOnFoot(facts);
}

bool NewRpgTravelAction::ConsumeScheduledWork(PlayerbotAI* botAI)
{
    using TravelProgress::Overdue;
    using TravelProgress::Work;
    auto* const data = botAI->GetTravel().Trip();
    Overdue const reason = data ? data->progress.Reason() : Overdue::None;
    bool const lootExpired = botAI->GetTravel().LootInteractionExpired();
    if (reason == Overdue::None && !lootExpired)
        return false;

    Player* const bot = botAI->GetBot();
    bool const walkFailure = reason == Overdue::Walk || reason == Overdue::OffMesh || reason == Overdue::RouteDeadline;
    if (reason != Overdue::None && ((walkFailure && PassengerOwnsTravel(botAI->GetTravel(), *bot, *data)) ||
                                    !TransportGeometry::ReadMembership(*bot).Available))
        return false;

    bool const canMove = StatusEnd::FollowerSteps(botAI->GetTravel().TripHolder(), bot->IsAlive()) &&
                         !bot->IsInCombat() && botAI->CanMove();
    Work const work =
        TravelProgress::ScheduledWork(canMove, reason, botAI->GetTravel().HasLootInteraction(), lootExpired);
    if (work == Work::Recover)
    {
        NewRpgTravelAction action(botAI);
        bool const stepped = action.StepTravel(data, data->progress.TakeReason());
        action.NameNextPiece();
        return stepped;
    }
    return work == Work::DeferLoot && botAI->GetTravel().ConsumeLootExpiry();
}

bool NewRpgTravelAction::Execute(Event /*event*/)
{
    auto* data = botAI->GetTravel().Trip();
    if (!data || bot->IsInCombat() || (!bot->IsInFlight() && !botAI->CanMove()))
        return false;
    // A dead bot steps its ghost's own trip only (PI8); a revived one whose engine has not changed yet ends that trip
    if (!StatusEnd::FollowerSteps(botAI->GetTravel().TripHolder(), bot->IsAlive()))
    {
        RpgStatus::GhostRevived(botAI);
        return false;
    }
    if (ConsumeScheduledWork(botAI))
        return true;
    if (botAI->GetTravel().HasLootInteraction() && !PassengerOwnsTravel(botAI->GetTravel(), *bot, *data))
        return false;
    // QT38 (QS.6): a giver the trip passes is visited as the holder's own executor visits one off a trip, and the
    // follower yields for the whole approach and take (Owner::Giver pauses the trip's clocks). The search may end
    // the trip (a giver at its end) or the status, so the trip is read again
    TravelRoute::Leg const* leg = data->CurrentLeg();
    bool const onFoot = !bot->IsInFlight() && !bot->GetTransport() &&
                        !PassengerOwnsTravel(botAI->GetTravel(), *bot, *data) && !data->route.waiting &&
                        !data->trip.descending && !data->trip.offFirst.sinceMs;
    bool aside = false;
    if (takesGivers && StatusEnd::FollowerTakesGivers(botAI->GetTravel().TripHolder(), onFoot,
                                                      !leg || leg->type == TravelRoute::LegType::Walk))
    {
        bool held;
        {
            PerfMonitorScope giverScope(TravelRow("travel giver"));
            held = SearchQuestGiverAndAcceptOrReward();
        }
        data = botAI->GetTravel().Trip();
        if (!data)
        {
            if (GiverApproachByTrip())
                DropApproach();
            return true;
        }
        leg = data->CurrentLeg();
        StatusEnd::TripGiver const giver = StatusEnd::FollowerGiver(held, GiverApproachByTrip());
        if (giver == StatusEnd::TripGiver::Skip)
        {
            SkipApproachedGiver();
            if (data->giversSkipped < std::numeric_limits<uint16>::max())
                ++data->giversSkipped;
        }
        aside = giver == StatusEnd::TripGiver::Aside;
    }
    data->aside = aside;
    if (aside)
        return true;
    // Planner PN48 (PN.56): an order's look due or its target held yields the tick to its executor (3.0)
    if (YieldToOrder(botAI, onFoot, !leg || leg->type == TravelRoute::LegType::Walk, data->aside))
        return false;
    if (botAI->GetTravel().TripHolder() == RPG_DO_QUEST && NewRpgHelpers::OrderLooksOnWay(botAI))
        botAI->LookOnWay(BotEvents::Due::Order);
    uint32 const tripId = data->tripId;
    uint32 const legIdx = data->trip.legIdx;
    uint32 const next = data->trip.next;
    uint32 const casts = BotStepRows::tally.casts;
    uint32 const moves = BotStepRows::tally.moves;
    // LI27k: a piece of way has a look where its last yards begin (NameNextPiece), and its end an event: a look before
    // them only goes on sooner
    bool const sooner = botAI->TimeAhead(BotEvents::Due::Walk) || InLastYards();
    bool const stepped = StepTravel(data, TravelProgress::Overdue::None);
    // LI27h: a step that leaves the trip where it was and orders nothing only waited for the walk or the vessel
    HeldTrip const* const still = botAI->GetTravel().Trip();
    bool const sameLeg = still && still->tripId == tripId && still->trip.legIdx == legIdx;
    BotStepRows::tally.sooner = sooner;
    BotStepRows::tally.onlyWaited =
        stepped && sameLeg && still->trip.next == next && BotStepRows::tally.casts == casts &&
        BotStepRows::tally.moves == moves &&
        (still->trip.lastAct == TravelLegs::Act::Walk || still->trip.lastAct == TravelLegs::Act::Wait);
    if (still && still->tripId == tripId)
        NameNextPiece();
    return stepped;
}

std::size_t NewRpgTravelAction::WayOn(PlayerbotAI* botAI, float endX, float endY, std::span<TravelRoute::Point> points)
{
    HeldTrip const* const travel = botAI->GetTravel().Trip();
    if (!travel || !travel->CurrentLeg() || travel->CurrentLeg()->type != TravelRoute::LegType::Walk ||
        travel->trip.next >= travel->trip.waypoints.size())
        return 0;
    TravelLegs::Trip const& trip = travel->trip;
    TravelRoute::Point const& hand = trip.waypoints[trip.next].at;
    std::uint32_t const mapId = botAI->GetBot()->GetMapId();
    if (hand.mapId != mapId || std::hypot(hand.x - endX, hand.y - endY) > TravelLegs::WAYPOINT_YARDS)
        return 0;
    std::size_t count = 0;
    if (trip.walk.mode == TravelWalk::Mode::Stored && trip.walk.link != TravelWalk::NO_LINK)
    {
        TravelGraph const& graph = TravelGraph::Instance();
        std::span<TravelGraphPoint const> const stored = graph.PathOf(graph.GetLink(trip.walk.link));
        std::uint32_t point = trip.walk.point;
        while (point != TravelWalk::NO_POINT && count < points.size())
        {
            point = TravelWalk::NextPoint(stored, trip.walk.reversed, point,
                                          TravelWalk::PointAt(stored, trip.walk.reversed, point),
                                          graph.GetNode(trip.walk.to));
            if (point == TravelWalk::NO_POINT)
                break;
            TravelGraphPoint const& at = TravelWalk::PointAt(stored, trip.walk.reversed, point);
            points[count++] = {at.mapId, at.x, at.y, at.z};
        }
    }
    for (std::size_t i = trip.next; i < trip.waypoints.size() && count < points.size(); ++i)
    {
        if (trip.waypoints[i].at.mapId != mapId)
            break;
        points[count++] = trip.waypoints[i].at;
    }
    return count;
}

bool NewRpgTravelAction::AtTransport(PlayerbotAI* botAI)
{
    HeldTrip const* const travel = botAI->GetTravel().Trip();
    return travel && AtTransportLeg(travel->trip);
}

bool NewRpgTravelAction::StepTravel(HeldTrip* data, TravelProgress::Overdue overdue)
{
    using TravelProgress::Overdue;
    auto const membership = TransportGeometry::ReadMembership(*bot);
    if (!membership.Available && !bot->IsInFlight())
        return true;
    data->stepped = true;  // the trip's walk clock runs from the follower's first step (TravelProgress::OwnerOf)
    // A trip operation requested aboard waits for an acknowledged exit within one period.
    if (data->trip.offFirst.sinceMs)
    {
        TravelLegs::OffStep const step = GetOffFirst(botAI, bot, *data);
        if (step == TravelLegs::OffStep::Wait || step == TravelLegs::OffStep::Deck ||
            step == TravelLegs::OffStep::Disembark)
            return true;
        if (step == TravelLegs::OffStep::GiveUp || step == TravelLegs::OffStep::Lost)
        {
            bool const expired = step == TravelLegs::OffStep::GiveUp;
            botAI->GetTravel().TraceTravelInteraction("route_recovery", expired ? "stuck_aboard" : "transport_lost");
            EndTrip(*data, expired ? StatusEnd::Outcome::Stuck : StatusEnd::Outcome::Abandoned,
                    expired ? "stuck aboard" : "transport lost",
                    expired ? "abort:stuck_aboard" : "abort:transport_lost");
            return true;
        }
        TravelLegs::OffFirst const& off = data->trip.offFirst;
        if (off.end == TravelLegs::OffFirstEnd::Arrive)
            return Arrive(*data);
        if (off.end == TravelLegs::OffFirstEnd::Abort)
            EndTrip(*data, off.outcome, off.why, off.source, true);
        return true;
    }
    Transport* const ridden = bot->GetTransport();
    TravelLegs::Trip const& trip = data->trip;
    // A route may have been superseded aboard. Only the route whose boarding the ride is may use it: its own boarding
    // result, or the leg's vessel docked under the bot at the wait point and attached by the passenger check (WT62)
    PassengerMotion const* const crossing = botAI->GetTravel().StepInHand().Of(TravelLegs::CrossFor::Trip);
    bool const ownsBoard = crossing && crossing->Kind == MotionKind::Board && crossing->Transport == membership.Guid;
    bool const boardedByIntent = ridden && TravelLegs::BoardedByIntent(trip, membership.Guid);
    if (ridden && !boardedByIntent && (!AtTransportLeg(trip) || (!trip.passengerGuid && !ownsBoard)))
    {
        OffFirstBegins(bot, *data);
        return true;
    }
    // A node an order ran through is passed before anything below can fail the leg: a failure names the link the bot is
    // on (pathing-2 PB11). The walk on the next link has begun
    if (auto const left = TravelLegs::NotePassed(data->trip, BotPoint(bot), WalkLinkRow))
        BookWaypoint(*data, *left, data->progress.WaypointPassed(), trip.legIdx, trip.legStartMs);
    if (overdue == Overdue::RouteDeadline)
    {
        botAI->GetTravel().TraceTravelInteraction("route_recovery", "deadline");
        EndTrip(*data, StatusEnd::Outcome::TimedOut, "deadline", "abort:deadline");
        return true;
    }
    if (overdue == Overdue::Walk || overdue == Overdue::OffMesh)
    {
        // A walk off the graph that never moved or stalled fails no_walk and replans without it (WT.56)
        bool const attempted = data->progress.AttemptedWalk();
        bool offMesh = false;
        char const* cause = nullptr;
        if (attempted)
        {
            if (data->progress.Owns(bot->movespline->GetId()) && !bot->movespline->Finalized())
                BotMotion::ForceStop(botAI, *bot);
            WorldTravel::StuckCause const stuck = GiveUpWalk(data->walkTo);
            offMesh = stuck == WorldTravel::StuckCause::OffMesh;
            // The give-up's cause is the stuck leg's word in the record; a waypoint beyond reach is no goal's fault
            if (stuck != WorldTravel::StuckCause::UnreachablePoi)
                cause = WorldTravel::StuckCauseWord(stuck);
            data->walkTo = WorldPosition();
            if (!offMesh && !data->CurrentLeg() && data->bindInn)
            {
                botAI->GetTravel().TraceTravelInteraction("route_recovery", "stuck");
                return Arrive(*data, true);
            }
            // The mover gave a boarding row's dock point up (WT70c): the row is spent, the leg goes on with the next
            if (!offMesh && DockPointGivenUp(bot, *data))
                return true;
        }
        TravelLegs::FailReason const reason = TravelLegs::OverdueWalkReason(data->trip, attempted, offMesh);
        if (reason == TravelLegs::FailReason::None)
        {
            botAI->GetTravel().TraceTravelInteraction("route_recovery", "stalled");
            // A replan that asked for no route again (pathing G543): the row says who owned the bot meanwhile
            if (data->trip.replans && data->trip.legs.empty())
            {
                float const askedS =
                    data->route.requestedMs ? GetMSTimeDiffToNow(data->route.requestedMs) / 1000.0f : -1.0f;
                WorldLog::Decision(
                    bot, WorldLogFormat::DecisionKind::Trip, "stalled", "no_route_row", askedS,
                    {{"owner", static_cast<float>(data->progress.CurrentOwner())},
                     {"motion", data->progress.HasMotion() ? 1.0f : 0.0f},
                     {"generator", static_cast<float>(bot->GetMotionMaster()->GetCurrentMovementGeneratorType())},
                     {"moving", bot->isMoving() ? 1.0f : 0.0f},
                     {"waiting", data->route.waiting ? 1.0f : 0.0f}},
                    data->tripId);
            }
            EndTrip(*data, StatusEnd::Outcome::Stuck, "stalled", "abort:stalled");
            return true;
        }
        return LegFailed(*data, reason, cause);
    }
    // Awareness AS18c (AS.33, AS.55): the walk found no way round a creature (WalkWatch::ReadBlocked): awareness's
    // `way_blocked` danger, and the leg fails as a stretch given up (the replan leaves it out; after MAX_REPLANS the
    // trip ends `danger`). A trip held for an order fails its leg; the order is not ended by the event. Only a
    // current leg takes it: while the replan's route is pending (no leg) it is not asked (lab10: a second give-up
    // 0.5 s after a replan failed "leg 1/0" and spent a replan). The layer lets the bot go then after its turn, with no
    // order left. A fly leg takes it too, which ends the hold, and flies on
    std::vector<BlockedWay::Spot> shut;
    TravelRoute::Leg const* const leg = data->CurrentLeg();
    if (leg && WalkWatch::ReadBlocked(data->walkWatch, botAI, &shut))
    {
        WalkWatch::Drop(data->walkWatch);
        if (TravelLegs::BlockedFailsLeg(leg->type))
        {
            botAI->GetTravel().NoteBlocked(shut);
            NewRpgHelpers::NoteOrderShutBy(botAI, shut);
            Awareness::RaiseWalkDanger(botAI);
            return LegFailed(*data, TravelLegs::FailReason::WayBlocked);
        }
    }
    // Killed twice on the leg or three times on the trip (PlayerbotAI::ChangeEngine counts it, the follower runs
    // again once the bot is back): the leg fails, its edge is avoided; the third death ends the trip
    if (TravelLegs::DiedTooOften(data->trip))
        return LegFailed(*data, TravelLegs::FailReason::Death);
    // A fly leg failed in the air: down to the floor before the replan
    if (data->trip.descending)
        return FlyDown(*data, TravelLegs::StepDescent(data->trip, BotPoint(bot), OnFlyingMount(bot), getMSTime()));
    if (data->route.waiting)
    {
        uint32 const tripId = data->tripId;
        bool taken = false;
        {
            PerfMonitorScope const takeRow(TravelRow("travel take route"));
            taken = TakeRoute(*data);
        }
        // PD23: a route taken is walked in this same check, or the bot goes on by its old order until the next one.
        // TakeRoute may have ended the trip, failed the leg or asked again
        HeldTrip const* const held = botAI->GetTravel().Trip();
        if (held != data || held->tripId != tripId || held->route.waiting || held->trip.legs.empty())
            return taken;
    }
    if (data->trip.legs.empty())
    {
        // The trip's start, or a new route once the failed leg's stuck report has reached the published book; none
        // while a taxi carries the bot (WT64b: the request's place falls behind it, its answer is refused as moved)
        if (bot->IsInFlight() || (data->failedMs && GetMSTimeDiffToNow(data->failedMs) < TravelLegs::REPLAN_DELAY_MS))
            return true;
        // Nor on the way of a rescue's jump: the route starts where it lands (jump-movement JM12a)
        if (botAI->GetTravel().RescueJumpRuns())
            return true;
        // No route is asked from the air (pathing PA31): the bot gets to ground first
        if (GetToGround(Ground::Origin::Route, data->tripId))
            return true;
        // A trip's first ask, however it began (pathing G547): none from a spot a live entry refuses a start at. A
        // replan is not asked: its failed walk's own entry would refuse it
        std::string_view const refused =
            data->failedMs
                ? std::string_view()
                : FailedAttempts::StartRefusedBy(
                      botAI->GetTravel().Failures(),
                      {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()}, getMSTime());
        if (!refused.empty())
        {
            EndTrip(*data, StatusEnd::Outcome::Abandoned, "start refused", FailedAttempts::RefusedBeginSource(refused),
                    true);
            return true;
        }
        return RequestRoute(*data);
    }
    TravelLegs::Observation seen;
    seen.bot = BotPoint(bot);
    seen.inFlight = bot->IsInFlight();
    seen.flyingMount = OnFlyingMount(bot);
    // Flying flags count only on the flying mount: a dismount in the air can leave them (no client sends the landing)
    seen.flying = seen.flyingMount && bot->IsFlying() && !seen.inFlight;
    // Before a fly leg's takeoff: may the bot mount a flyer and lift off here (a no-fly spot fails the leg at once).
    // Read also on the walk leg before it, so the tick that ends the walk and starts the flight already knows
    auto const isFly = [&](size_t idx)
    { return idx < data->trip.legs.size() && data->trip.legs[idx].type == TravelRoute::LegType::Fly; };
    if (!data->trip.seenInFlight && (isFly(data->trip.legIdx) || isFly(data->trip.legIdx + 1)))
        seen.takeoffHere = !CheckMountStateAction::NoTakeoffHere(bot);
    seen.money = bot->GetMoney();
    seen.nowMs = getMSTime();
    seen.legMs = data->progress.LegMs();
    seen.aboard = membership.Entry;
    seen.aboardGuid = membership.Guid;
    seen.membershipAvailable = membership.Available;
    seen.boardMotion = ownsBoard;
    seen.passengerOutcome = TakePassengerOutcome(*bot, TravelLegs::CrossFor::Trip);
    {
        PerfMonitorScope const transportRow(TravelRow("travel transport"));
        FillCrossings(*bot, trip, seen);
    }
    FillFollowers(bot, trip, seen);
    KeepOnFootAtTransport(bot, trip);
    {
        PerfMonitorScope const transportRow(TravelRow("travel transport"));
        WatchDeckMove(bot, *data);
    }
    // The transport scan (WT19): at the scan's pace while a transport leg is past its approach (ScanPaceMs: fast only
    // around a docking, WT70e; ScanDue: also at the check aimed at the docking, WT70e-d), on the bot's map only, and on
    // the tick a crossing's outcome is taken (a cancelled crossing's verdict is read from a scan at or after it). The
    // Transport* lives for this tick only
    Transport* transport = nullptr;
    if (AtTransportLeg(trip) &&
        (seen.passengerOutcome || TravelLegs::ScanDue(trip, seen.boardAt, seen.leaveAt, bot->GetMapId(),
                                                      getMSTimeDiff(data->transportScanMs, seen.nowMs), seen.nowMs)))
    {
        data->transportScanMs = seen.nowMs;
        seen.transport.scanned = true;
        PassengerMotion const* const step = botAI->GetTravel().StepInHand().Of(TravelLegs::CrossFor::Trip);
        uint64 const expected = step ? step->Transport : trip.sight.guid;
        PerfMonitorScope const transportRow(TravelRow("travel transport"));
        transport = FindLegTransport(bot, trip.legs[trip.legIdx], expected);
        if (transport)
            SeeTransport(bot, transport, seen.transport);
    }
    TravelLegs::NoteTick(data->trip, bot->IsMounted());
    TravelLegs::LegRecord const recordBefore = trip.record;  // Advance starts a new leg's record
    uint32 const legBefore = trip.legIdx;
    uint32 const legStartBefore = trip.legStartMs;
    uint32 const waypointBefore = trip.next;
    uint16 const climbsBefore = trip.climbs;
    float const peakBefore = trip.peakZ;
    bool const wasWalk = data->CurrentLeg() && data->CurrentLeg()->type == TravelRoute::LegType::Walk &&
                         !TravelLegs::IsNoOp(*data->CurrentLeg());
    TravelWalk::LinkWalk const walkBefore = trip.walk;
    uint32 const sightBefore = trip.sightMs;
    TravelLegs::PassGoneRound(data->trip, bot->GetMapId(),
                              [this](TravelRoute::Point const& at) { return Steering::GoneRound(botAI, at.x, at.y); });
    TravelLegs::Decision next = [&]
    {
        PerfMonitorScope advanceScope(TravelRow("travel advance"));
        return TravelLegs::Advance(data->trip, seen, GraphNodeAt);
    }();
    bool const legChanged = trip.legIdx != legBefore;
    // The graph link walked until now ends with its row once the walk moved on past it (WT58)
    TravelWalk::LinkWalk walked;
    auto const [linkFrom, linkTo] = WalkLinkEnds(trip);
    if (walkBefore.Active() && (legChanged || !walkBefore.On(linkFrom, linkTo)))
    {
        walked = walkBefore;
        data->trip.walk = {};
    }
    bool const waypointReached =
        wasWalk && (legChanged || trip.next > waypointBefore) && data->progress.WaypointReached();
    BookWaypoint(*data, walked, waypointReached, legBefore, legStartBefore);
    if (legChanged)
    {
        data->progress.StartLeg(!wasWalk || waypointReached);
        LogWalkPiece(bot, trip, "starts");
    }
    // A move of the leg's that the rules track no more (CROSS_MAX_MS passed, the leg changed) is discarded
    if (legChanged || !TravelLegs::CrossUnderWay(trip))
        botAI->GetTravel().DiscardStep(TravelLegs::CrossFor::Trip);
    if (trip.legIdx == legBefore)
        TraceTransportStep(bot, trip, seen, next.act, sightBefore);
    LogMisses(bot, trip);
    SendTransportNotes(bot, data->trip);
    if (seen.transport.scanned && ridden && trip.legIdx == legBefore &&
        (trip.boarding == TravelLegs::Boarding::Ride || trip.boarding == TravelLegs::Boarding::Leave) &&
        sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        LogAboardScan(bot, trip, seen, next.act);
    // The legs passed this tick (no-op walks are no legs to a reader): id the trip, amount the leg's seconds
    for (uint32 i = legBefore; i < trip.legIdx && i < trip.legs.size(); ++i)
    {
        if (TravelLegs::IsNoOp(trip.legs[i]))
            continue;
        uint32 const seconds = i == legBefore ? (seen.nowMs - legStartBefore) / IN_MILLISECONDS : 0;
        EventLog::Emit(bot, EventLog::EventType::Travel, TravelLegs::LegDoneSource(trip.legs[i].type), data->tripId,
                       seconds);
        if (trip.legs[i].type == TravelRoute::LegType::Portal ||
            trip.legs[i].type == TravelRoute::LegType::StaticPortal)
            LogPortalDone(bot, *data, i, seen.bot);
        // `route transport` (PA166b): the trip ends here, as arrived, at the vessel's arrival
        if (trip.legs[i].type == TravelRoute::LegType::Transport && TravelOrders::EndsAtArrival(bot, data->tripId))
        {
            RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Arrived);
            return true;
        }
        if (i == legBefore &&
            (trip.legs[i].type == TravelRoute::LegType::Walk || trip.legs[i].type == TravelRoute::LegType::Fly))
            NoteTravelShares(botAI, bot, trip.legs[i].type, seen.nowMs - legStartBefore, seen.nowMs);
        if (i == legBefore && trip.legs[i].type == TravelRoute::LegType::Walk)
            LogWalkLeg(bot, *data, i, recordBefore, seen.nowMs, seen.nowMs - legStartBefore, "done", true);
        if (i == legBefore && trip.legs[i].type == TravelRoute::LegType::Fly)
        {
            LogFlyLeg(bot, *data, i, recordBefore, seen.nowMs, seen.nowMs - legStartBefore, climbsBefore, peakBefore,
                      "done", true);
            if (TravelLegs::LandsAfter(trip, i))
                CheckMountStateAction::LandAndDismount(bot);
        }
    }
    // A test's flyfail or flyabort row: past the leg's middle and in the air the fly leg fails as its timeout would
    // (the way down after a failure in the air, upkeep WU26b); flyabort spends the trip's replans first. One bit test
    // outside such a test
    TestConstraints::Set const constraints = botAI->testConstraints;
    if (next.act == TravelLegs::Act::Fly && (constraints & TestConstraints::FLY_FAILS))
    {
        TravelRoute::Leg const& leg = trip.legs[trip.legIdx];
        auto const [groundZ, waterZ] = CheckMountStateAction::FloorBelow(bot);
        bool const inTheAir = TravelLegs::BodyZ(seen.bot.z, groundZ, waterZ) < seen.bot.z;
        if (TestConstraints::FlyLegFails(constraints, std::hypot(seen.bot.x - leg.from.x, seen.bot.y - leg.from.y),
                                         std::hypot(leg.to.x - leg.from.x, leg.to.y - leg.from.y), inTheAir))
        {
            if (TestConstraints::FlyFailAborts(constraints))
                data->trip.replans = TravelLegs::MAX_REPLANS;
            LOG_INFO("playerbots", "[Route] {} fly leg {}/{} fails in the air by the test constraint {}",
                     bot->GetName(), trip.legIdx + 1, trip.legs.size(),
                     TestConstraints::Format(constraints & TestConstraints::FLY_FAILS));
            return LegFailed(*data, TravelLegs::FailReason::Timeout);
        }
    }
    // Once per waypoint in the air: the real ground ahead (the flight map has no buildings) may lift it
    if (next.act == TravelLegs::Act::Fly && TravelLegs::NeedsHeightCheck(trip))
    {
        TravelLegs::CheckHeight(data->trip, SampleFlightGround(bot, trip.waypoints[trip.next].at));
        next.target = trip.waypoints[trip.next].at;
    }
    // Once per fly leg near its end: a landing not under the open sky (an inn's floor under its roof, a cave under
    // rock or ice) moves to the open spot nearest to it back along the flight that the mesh joins to it, else to the
    // nearest graph node under open sky the mesh joins to it, and the bot walks in from there; with neither the leg
    // fails `landing` before its descent (PA56, PA73) and the replan leaves that landing out
    if (next.act == TravelLegs::Act::Fly && TravelLegs::NeedsLandingCheck(trip, seen.bot))
    {
        TravelLegs::LandingCheck const landing = CheckLanding(bot, data->trip, data->tripId);
        if (landing == TravelLegs::LandingCheck::Refused)
            return LegFailed(*data, TravelLegs::FailReason::Landing, LANDING_NONE_JOINED);
        if (landing == TravelLegs::LandingCheck::Moved || landing == TravelLegs::LandingCheck::Node)
            next.target = trip.waypoints[trip.next].at;
    }
    // And once more, closer (awareness-supervised AV5c): a landing at a creature the bot does not take moves the same
    // way, or the leg fails `landing`. In the air the walk source asks about no creature (Steering::StepWalk)
    if (next.act == TravelLegs::Act::Fly && TravelLegs::NeedsLandingLook(trip, seen.bot))
    {
        std::vector<TravelLegs::LandingCircle> const creatures = Steering::LandingCircles(botAI);
        TravelLegs::LandingCheck const landing = CheckLanding(bot, data->trip, data->tripId, &creatures);
        if (landing == TravelLegs::LandingCheck::Refused)
            return LegFailed(*data, TravelLegs::FailReason::Landing, LANDING_NONE_JOINED);
        if (landing != TravelLegs::LandingCheck::Kept)
            next.target = trip.waypoints[trip.next].at;
    }
    // A transport leg's first tick wakes the bot's followers (their checks at the scan's pace from now on)
    NewRpgInternal::WakeFollowers(bot, data->trip);
    // PA117c: near its goal a walk leaves its route for the goal, near its start it joins the route at a node ahead
    // (TakeShortcut); the order goes to the new waypoint in hand
    if (next.act == TravelLegs::Act::Walk && TakeShortcut(botAI, bot, *data))
        next.target = trip.waypoints[trip.next].at;
    // For the case's hold line: what the follower did last, and when
    data->trip.lastAct = next.act;
    data->trip.lastTarget = next.target;
    data->trip.lastActMs = seen.nowMs;
    switch (next.act)
    {
        case TravelLegs::Act::Arrived:
            return Arrive(*data);
        case TravelLegs::Act::Walk:
            // A long walk on foot starts with the mount check: its own timer entry (relevance 1) gets a tick only when
            // the follower yields one, which left a rider or a travelling druid on foot for up to 32 s (PB19b)
            if (!bot->IsMounted() && bot->GetShapeshiftForm() != FORM_TRAVEL &&
                !TestConstraints::WalksFree(constraints) && trip.legIdx < trip.legs.size() &&
                TravelRoute::Distance(seen.bot, trip.legs[trip.legIdx].to) > sPlayerbotAIConfig.SightDistance &&
                botAI->DoSpecificAction("check mount state", Event("timer"), true))
                return true;
            // A transport leg's approach: on the world mesh to the boarding row's dock point (no graph link, no
            // probe of a walk piece)
            if (trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == TravelRoute::LegType::Transport)
            {
                PerfMonitorScope moveScope(TravelRow("travel move"));
                return MoveFarTo(WorldPosition(next.target.mapId, next.target.x, next.target.y, next.target.z));
            }
            // A test's freewalk (test design, the user 2026-11-25): the walk leg's rest is one teleport to its last
            // waypoint, and the step again in this tick ends the leg as a walk's (a fight right after the landing
            // keeps the follower from a next tick, and the walk's clock would fail the leg). While a teleport is
            // under way the next walk leg waits for it
            if (TestConstraints::WalksFree(constraints))
            {
                if (bot->IsBeingTeleported())
                    return true;
                if (auto const end = TravelLegs::FreeWalkEnd(data->trip))
                {
                    bot->TeleportTo(end->mapId, end->x, end->y, end->z + 0.5f, bot->GetOrientation());
                    return StepTravel(data, TravelProgress::Overdue::None);
                }
            }
            // Along a graph link: its stored points (WT58); the engine's "no path" at its far node refused it
            if (trip.walk.mode == TravelWalk::Mode::Refused)
                return LegFailed(*data, TravelLegs::FailReason::NoPath);
            next.target = WalkLinkTarget(data->trip, seen.bot, next.target);
            // Off the graph: the navmesh probe's points (WT56); a walk the navmesh refused fails the leg at once, and
            // the replan leaves it out, also where the bot stands off the mesh (WT.56: one path for a refused walk)
            if (!WalkPieceTarget(bot, data->trip, data->tripId, seen.bot, next.target))
            {
                // No polygon under the bot is the route's no_start met on foot: the same booking and rescue
                // (pathing G546); every other walk from here would be refused the same
                if (data->trip.piece.why == TravelWalk::ProbeWhy::NoStart)
                    return StartRefused(*data, true);
                return LegFailed(
                    *data, TravelLegs::WaterReason(data->trip, data->trip.piece.why, TravelLegs::FailReason::NoWalk));
            }
            // AT61b: the order is a piece of the walk to its own end (WalkOwnEnd)
            {
                PerfMonitorScope moveScope(TravelRow("travel move"));
                return MoveFarTo(WorldPosition(next.target.mapId, next.target.x, next.target.y, next.target.z),
                                 WalkOwnEnd(*data, next.target));
            }
        case TravelLegs::Act::UseTrigger:
            return UsePortal(*data);
        case TravelLegs::Act::UseObject:
            return UseStaticPortal(*data);
        case TravelLegs::Act::TalkFlightMaster:
            return TalkFlightMaster(*data);
        case TravelLegs::Act::UseHearth:
            return UseHearth(*data);
        case TravelLegs::Act::CastTeleport:
            return CastTeleport(*data);
        case TravelLegs::Act::Mount:
            return MountToFly(bot, botAI, data->trip, seen.nowMs);
        case TravelLegs::Act::Fly:
            // On the flying mount FlyTo gives the bot the flying flags and a straight line to the point, no path;
            // a move still running keeps the follower in charge
            FlyTo(next.target.mapId, next.target.x, next.target.y, next.target.z);
            return true;
        case TravelLegs::Act::Ride:
            // As the random flight status does: nothing else to do in the air
            ContinueCrossMapTaxi();
            return false;
        case TravelLegs::Act::Board:
        {
            PerfMonitorScope const transportRow(TravelRow("travel transport"));
            // Onto the vessel by the current boarding row (between scans the vessel is looked up by its guid)
            if (!transport)
                transport = FindLegTransport(bot, trip.legs[trip.legIdx], trip.sight.guid);
            if (transport)
                CrossByRow(bot, *data, *transport, seen);
            SendTransportNotes(bot, data->trip);
            return true;
        }
        case TravelLegs::Act::Stand:
        {
            PerfMonitorScope const transportRow(TravelRow("travel transport"));
            TakePlace(botAI, bot, *data, seen);
            SendTransportNotes(bot, data->trip);
            return true;
        }
        case TravelLegs::Act::Deck:
        {
            PerfMonitorScope const transportRow(TravelRow("travel transport"));
            WalkDeckToRow(botAI, bot, *data, seen);
            SendTransportNotes(bot, data->trip);
            return true;
        }
        case TravelLegs::Act::Disembark:
        {
            PerfMonitorScope const transportRow(TravelRow("travel transport"));
            // Off the vessel by the current leaving row (the far stop's, or after a no_exit the from-stop's)
            if (ridden)
                CrossByRow(bot, *data, *ridden, seen);
            SendTransportNotes(bot, data->trip);
            return true;
        }
        case TravelLegs::Act::Fail:
            return LegFailed(*data, next.reason);
        case TravelLegs::Act::Descend:  // StartDescent's and StepDescent's only (FlyDown)
        case TravelLegs::Act::Fall:
        case TravelLegs::Act::Wait:
        case TravelLegs::Act::Done:
            return true;
    }
    return false;
}

void NewRpgTravelAction::BookWaypoint(HeldTrip const& data, TravelWalk::LinkWalk const& walked, bool reached,
                                      uint32 leg, uint32 legStartMs)
{
    LogWalkLink(bot, data, walked, true);
    if (reached)
        botAI->GetTravel().TraceTravelInteraction("route_progress", "waypoint", ObjectGuid::Empty, 0, "none", 0.0f,
                                                  std::pair{leg, legStartMs});
}

bool NewRpgTravelAction::LegFailed(HeldTrip& data, TravelLegs::FailReason reason, char const* cause)
{
    botAI->GetTravel().TraceTravelInteraction("route_recovery", TravelLegs::FailWord(reason));
    // The leg's typed end in the record of failed attempts, keyed by the leg as it failed; an off_mesh end is noted by
    // the recovery where it leaves the bot (RecoverOffMesh), a start refused at the bot's spot by the route's answer
    // (TakeRoute: no_start, PA160; shut_in, planner-8 PQ14)
    bool const notedBefore = reason == TravelLegs::FailReason::OffMesh ||
                             (cause && (std::string_view(cause) == FailedAttempts::NO_START_WORD ||
                                        std::string_view(cause) == FailedAttempts::SHUT_IN_WORD));
    if (!notedBefore)
        botAI->GetTravel().NoteFailure(
            reason == TravelLegs::FailReason::Stuck && cause ? cause : TravelLegs::FailWord(reason),
            reason == TravelLegs::FailReason::WayBlocked ? TravelLegs::BlockedFrom(FailureOf(bot, data))
                                                         : FailureOf(bot, data),
            data.tripId);
    // The trip's third death also writes its goal's place, on any leg (the leg's own entry is none on a ride)
    if (auto const ended = TravelLegs::TripDeathsFailure(
            data.trip, reason,
            {data.dest.GetMapId(), data.dest.GetPositionX(), data.dest.GetPositionY(), data.dest.GetPositionZ()},
            BotPoint(bot)))
        botAI->GetTravel().NoteFailure(TravelLegs::TRIP_DEATHS_WORD, *ended, data.tripId);
    // A refused order on a transport's approach or a taxi's walk: its walk too (WT.59)
    if (auto const walk = TravelLegs::RefusedOrderWalk(data.trip, reason, BotPoint(bot)))
        botAI->GetTravel().NoteFailure(TravelLegs::FailWord(reason), *walk, data.tripId);
    botAI->GetTravel().LeaveStep(TravelLegs::CrossFor::Trip);
    TravelLegs::Trip& trip = data.trip;
    LOG_DEBUG("playerbots", "[Route] {} leg {}/{} failed: {}", bot->GetName(), trip.legIdx + 1, trip.legs.size(),
              TravelLegs::FailWord(reason));
    uint32 const legSeconds =
        trip.legIdx < trip.legs.size() ? GetMSTimeDiffToNow(trip.legStartMs) / IN_MILLISECONDS : 0;
    EventLog::Emit(bot, EventLog::EventType::Travel, TravelLegs::LegFailedSource(reason), data.tripId, legSeconds);
    if (trip.legIdx < trip.legs.size() && (trip.legs[trip.legIdx].type == TravelRoute::LegType::Walk ||
                                           trip.legs[trip.legIdx].type == TravelRoute::LegType::Fly))
    {
        uint32 const now = getMSTime();
        NoteTravelShares(botAI, bot, trip.legs[trip.legIdx].type, now - trip.legStartMs, now);
    }
    // A failed walk's row before AfterFailure starts the next record
    if (trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == TravelRoute::LegType::Walk)
    {
        uint32 const now = getMSTime();
        LogWalkLeg(bot, data, trip.legIdx, trip.record, now, now - trip.legStartMs,
                   reason == TravelLegs::FailReason::Timeout ? "timed out" : TravelLegs::FailWord(reason), false);
        LogWalkPiece(bot, trip, "failed");
        bool const noStart = cause && std::string_view(cause) == FailedAttempts::NO_START_WORD;
        if ((reason == TravelLegs::FailReason::NoWalk || noStart) && trip.next == 1)
            LogWalkStart(bot, data.tripId);
    }
    // A failed fly leg's rows; down away from its end after the takeoff is a fall (or a dismount in the air): its
    // height above the ground now. A bot that fails in the air comes down before the replan (StartDescent, below)
    if (trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == TravelRoute::LegType::Fly)
    {
        uint32 const now = getMSTime();
        LogFlyLeg(bot, data, trip.legIdx, trip.record, now, now - trip.legStartMs, trip.climbs, trip.peakZ,
                  reason == TravelLegs::FailReason::Timeout ? "timed out" : TravelLegs::FailWord(reason), false,
                  reason == TravelLegs::FailReason::Takeoff   ? TakeoffWord(bot, trip)
                  : reason == TravelLegs::FailReason::Landing ? cause
                                                              : nullptr);
        // A landing the check refused (cause none_joined) fails in the air before the descent: no fall
        if (reason == TravelLegs::FailReason::Landing && !cause)
        {
            float const ground = bot->GetMapHeight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
            float const height = ground > INVALID_HEIGHT ? std::max(0.0f, bot->GetPositionZ() - ground) : 0.0f;
            char const* const word = TravelLegs::LandingWord(trip, height);
            EventLog::Emit(bot, EventLog::EventType::FlightFall, word, data.tripId, std::lround(height));
            // What brought it down (WU11b fix 7: Elyvia and Meldel, both in Zul'Drak's area 4310): a fight after the
            // takeoff (combat) or not (fall), the mount, its flight aura and the flying flag now, the core's indoor
            // state (its vmap indoor check takes an outdoor-only mount: fix 10's lead for area 4310), the height and
            // area
            LOG_INFO("playerbots",
                     "[Route] {} came down on fly leg {}/{} ({}): mounted {}, flight aura {}, flying {}, outdoors {}, "
                     "{:.0f} yd above the ground in area {} at ({:.0f}, {:.0f}, {:.0f})",
                     bot->GetName(), trip.legIdx + 1, trip.legs.size(), word, bot->IsMounted(),
                     bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura(), bot->IsFlying(), bot->IsOutdoors(),
                     height, bot->GetAreaId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        }
    }
    // The graph link the leg failed on (WT58): its row; a refusal's line names the link's ends
    if (trip.walk.Active())
    {
        if (reason == TravelLegs::FailReason::NoPath)
        {
            TravelGraph const& graph = TravelGraph::Instance();
            LOG_DEBUG("playerbots", "[Route] {} walk leg {}/{} link {} ({}) -> {} ({}) refused: no path",
                      bot->GetName(), trip.legIdx + 1, trip.legs.size(), graph.GetNode(trip.walk.from).id,
                      graph.GetName(trip.walk.from), graph.GetNode(trip.walk.to).id, graph.GetName(trip.walk.to));
        }
        LogWalkLink(bot, data, trip.walk, false);
        trip.walk = {};
    }
    // A takeoff refused where the bot stands keeps flying: the record refuses the spot, the replan takes off elsewhere
    bool const spotClosed =
        reason == TravelLegs::FailReason::Takeoff && CheckMountStateAction::NoTakeoffHere(bot) != nullptr;
    bool const leaveFailedBefore = trip.leaveFailed;
    bool const joinFailedBefore = trip.joinFailed;
    bool const aborts = TravelLegs::AfterFailure(trip, reason, spotClosed) == TravelLegs::Recovery::Abort;
    // PA117c: a leave's or a join's walk failed (TravelLegs::ShortcutFailed): its row; no more of its kind on the trip
    if (trip.leaveFailed != leaveFailedBefore || trip.joinFailed != joinFailedBefore)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip,
                           trip.leaveFailed != leaveFailedBefore ? "leave_failed" : "join_failed",
                           TravelLegs::FailWord(reason), static_cast<float>(legSeconds),
                           {{"leg", static_cast<float>(trip.legIdx + 1)}}, data.tripId);
    // A fly leg failed in the air (no client gravity holds a bot up where it failed, and every walk replan failed at
    // that spot): on its flying mount it flies straight down to the floor, without one it falls; then the replan. An
    // aborting trip comes down too and ends once it is down (FlyDown; WU12b: it hovered where the leg failed)
    if (trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == TravelRoute::LegType::Fly)
    {
        auto const [groundZ, waterZ] = CheckMountStateAction::FloorBelow(bot);
        bool const flyingMount = OnFlyingMount(bot);
        TravelLegs::Decision const down =
            aborts ? TravelLegs::AbortDescent(trip, reason, BotPoint(bot), groundZ, waterZ, flyingMount, getMSTime())
                   : TravelLegs::StartDescent(trip, BotPoint(bot), groundZ, waterZ, flyingMount, getMSTime());
        if (down.act != TravelLegs::Act::Done)
        {
            LOG_INFO("playerbots",
                     "[Route] {} fly leg {}/{} failed ({}) {:.0f} yd above the floor in area {} at ({:.0f}, {:.0f}, "
                     "{:.0f}): {}",
                     bot->GetName(), trip.legIdx + 1, trip.legs.size(), TravelLegs::FailWord(reason),
                     bot->GetPositionZ() - down.target.z, bot->GetAreaId(), bot->GetPositionX(), bot->GetPositionY(),
                     bot->GetPositionZ(), down.act == TravelLegs::Act::Descend ? "flies down" : "falls");
            FlyDown(data, down);
            if (aborts)
                return true;  // the trip ends in FlyDown, now or once it is down
        }
    }
    if (aborts)
    {
        TravelLegs::FailReason const end = TravelLegs::EndsAs(trip, reason);
        EndTrip(data, TravelLegs::FailOutcome(end), TravelLegs::FailWord(end), TravelLegs::AbortSource(end), true);
        return true;
    }
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "replan", TravelLegs::FailWord(reason),
                       static_cast<float>(legSeconds), {{"leg", static_cast<float>(trip.legIdx + 1)}}, data.tripId);
    AskRouteAgain(data);
    return true;
}

void NewRpgTravelAction::AskRouteAgain(HeldTrip& data)
{
    botAI->GetTravel().LeaveStep(TravelLegs::CrossFor::Trip);
    TravelLegs::Trip& trip = data.trip;
    trip.walk = {};
    trip.legs.clear();
    trip.legIdx = 0;
    trip.waypoints.clear();
    data.route.waiting = false;
    data.progress.Recover();
    data.failedMs = std::max<uint32>(getMSTime(), 1);  // 0 = no failed leg
}

bool NewRpgTravelAction::Arrive(HeldTrip& data, bool stuck)
{
    // Not on a ship's deck: the bot gets off first, then arrives (WT19-d)
    if (OffFirstBegins(bot, data, TravelLegs::OffFirstEnd::Arrive))
        return true;
    uint32 const seconds = GetMSTimeDiffToNow(data.tripStartMs) / IN_MILLISECONDS;
    uint32 const replans = data.trip.replans;
    if (data.bindInn)
    {
        // The route ends at the innkeeper's own place. He is approached as every visit's NPC (questing 4 QU.16, NQ34):
        // the stand round him on whichever side the bot's way brings it, where it turns to him; there it binds
        // directly (not through the "home" action, which needs a cleared target and a cached npc list). A failed bind
        // is tried again a few times; an approach that fails or goes far round (a trip of its own) still tries within
        // INN_REACH_YARDS, else gives up. Without him in sight the bot walks to his place, and its bind finds no one
        if (!data.innKeeper && data.innEntry)
            if (Creature* found = bot->FindNearestCreature(data.innEntry, WorldTravel::INN_REACH_YARDS))
                data.innKeeper = found->GetGUID();
        Unit* keeper = data.innKeeper ? botAI->GetUnit(data.innKeeper) : nullptr;
        float const yards = keeper ? bot->GetExactDist(keeper) : bot->GetExactDist(data.dest);
        bool there = false;
        bool lost = stuck;
        if (keeper && !stuck)
        {
            uint32 const tripId = data.tripId;
            ::GoTo::Answer const approach = Approach(keeper->GetGUID());
            // The approach may step this very trip to its end (StepHeld): `data` is gone then
            HeldTrip const* const held = botAI->GetTravel().Trip();
            if (held != &data || held->tripId != tripId)
                return true;
            if (approach == ::GoTo::Answer::Going && !GiverApproachByTrip())
                return true;
            there = approach == ::GoTo::Answer::There;
            lost = !there;
            // There, the walk's last move ends first: the bot binds as it stands, turned to him
            if (there && IsWaitingForLastMove(MovementPriority::MOVEMENT_NORMAL))
                return true;
        }
        WorldTravel::InnStep const step =
            WorldTravel::InnNext(there ? 0.0f : yards, lost, data.bindTries, keeper != nullptr);
        if (step == WorldTravel::InnStep::Walk)
        {
            PerfMonitorScope moveScope(TravelRow("travel move"));
            return MoveFarTo(data.dest);
        }
        bool bound = false;
        char const* why = "stuck out of reach";
        if (step == WorldTravel::InnStep::Bind)
        {
            ++data.bindTries;
            bound = NewRpgInternal::BindAtInn(botAI, why, data.innKeeper);
            if (!bound && data.bindTries < WorldTravel::INN_BIND_TRIES)
            {
                LOG_DEBUG("playerbots", "[Route] {} bind try {} failed ({}), {:.1f} yd from the {}", bot->GetName(),
                          static_cast<uint32>(data.bindTries), why, yards, keeper ? "innkeeper" : "inn spot");
                WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Inn, "retry", WorldTravel::InnAvoidWord(why),
                                   yards, {}, data.tripId);
                return true;
            }
        }
        LOG_INFO("playerbots", "[Route] {} {} at the inn after {} s ({} replans, {} binds, {:.1f} yd{}{})",
                 bot->GetName(), bound ? "bound its hearthstone" : "could not bind", seconds, replans,
                 static_cast<uint32>(data.bindTries), yards, bound ? "" : ": ", bound ? "" : why);
        float const bindYards = data.dest.GetExactDist(bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ);
        EventLog::Emit(bot, EventLog::EventType::Travel, bound ? "inn_bound" : "inn_failed", data.tripId,
                       bound ? static_cast<uint32>(std::lround(bindYards)) : seconds);
        // A spot where the bot stood but could not bind (no usable innkeeper, a bind that did not take) is refused to
        // its next inn trips for a while: the trip's not_bound end writes its place to the record of failed attempts.
        // The unbound trip is given up, which stamps the planner's hearth retry (WT63d-b: an arrived end cleared it,
        // and the planner sent the bot to the inn again)
        WorldTravel::InnEnd const end = WorldTravel::InnEndOf(bound, step);
        if (end.avoid)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Inn, "avoid", WorldTravel::InnAvoidWord(why), yards,
                               {}, data.tripId);
        if (!bound)
        {
            EndTrip(data, end.outcome, why, end.avoid ? "abort:not_bound" : "abort:stuck");
            return true;
        }
        // The planner hears the new bind at once (questing-3 QT11): a plan taken before it is stale
        Planner::SituationChanged(botAI, Planner::Asker::Arrive);
    }
    BotMotion::NoteDiveReached(*botAI);
    // The trip's arrive arm (the log line, the arrived Travel event); only travel's own status ends with it (WT64b)
    RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Arrived);
    return true;
}

void NewRpgTravelAction::EndTrip(HeldTrip& data, StatusEnd::Outcome outcome, char const* why, char const* source,
                                 bool noted)
{
    // The trip's own typed end in the record of failed attempts (its source's cause word: abort:no_route, ...)
    if (!noted)
        botAI->GetTravel().NoteFailure(source, FailureOf(bot, data), data.tripId);
    // An inn trip's no_walk end also writes the inn's place (NE3): the inn list drops it while the entry lives
    if (!noted && data.bindInn && std::string_view(source) == TravelLegs::AbortSource(TravelLegs::FailReason::NoWalk))
        botAI->GetTravel().NoteFailure("inn_no_walk", FailureOf(bot, data), data.tripId);
    // Not on a ship's deck: the bot gets off first, then the trip ends (WT19-d)
    if (OffFirstBegins(bot, data, TravelLegs::OffFirstEnd::Abort, why, source, outcome))
        return;
    // The status core's abort arm: the log line, the Travel event and the trip's abort decision
    RpgStatus::TripEnded(botAI, outcome, {.word = "abort", .source = source, .text = why});
}
