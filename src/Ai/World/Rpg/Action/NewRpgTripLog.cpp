/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "CheckMountStateAction.h"
#include "GameTime.h"
#include "HeldTrip.h"
#include "Log.h"
#include "Map.h"
#include "NewRpgInternal.h"
#include "Player.h"
#include "RpgNavMeshSnap.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelWalkRules.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

// The trip's decision rows and debug traces, split from NewRpgRoute.cpp by concern (CS13's ceiling, logic-cost LGL1):
// the route follower writes them at a leg's or a link's end, a refused walk start and a walk leg's pieces
namespace NewRpgInternal
{
// A walk leg's end (WT.23): its trip decision row, walk_leg when done or walk_leg_failed (how the bot went: foot, part
// or mounted; its seconds in combat; its seconds against the estimate), and in the debug log its speed: its path
// through the waypoints, its straight line, the time taken
void LogWalkLeg(Player* bot, HeldTrip const& data, uint32 index, TravelLegs::LegRecord const& record, uint32 nowMs,
                uint32 elapsedMs, char const* how, bool done)
{
    TravelRoute::Leg const& leg = data.trip.legs[index];
    float const seconds = static_cast<float>(elapsedMs) / 1000.0f;
    float const combat = TravelLegs::CombatSeconds(record, nowMs);
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::Trip, done ? "walk_leg" : "walk_leg_failed", TravelLegs::MountWord(record),
        combat, {{"seconds", seconds}, {"estimate", leg.seconds}, {"leg", static_cast<float>(index + 1)}}, data.tripId);
    if (!sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        return;
    std::vector<TravelLegs::Waypoint> const points = TravelLegs::Waypoints(leg, GraphNodeAt);
    float path = 0.0f;
    for (size_t i = 1; i < points.size(); ++i)
        path += TravelRoute::Distance(points[i - 1].at, points[i].at);
    TravelRoute::Point const at{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    LOG_DEBUG("playerbots",
              "[Route] {} walk leg {}/{} {}: {:.0f} yd straight, {:.0f} yd path in {:.0f} s ({:.1f} yd/s), estimate "
              "{:.0f} s, {:.0f} yd from its end, {} ({} of {} ticks mounted), {:.0f} s in combat",
              bot->GetName(), index + 1, data.trip.legs.size(), how, TravelRoute::Distance(leg.from, leg.to), path,
              seconds, seconds > 0.0f ? path / seconds : 0.0f, leg.seconds, TravelRoute::Distance(at, leg.to),
              TravelLegs::MountWord(record), record.mountedTicks, record.ticks, combat);
}

// A graph link's walk (WT58): its trip decision row, walk_link once the walk moved on past it or walk_link_failed when
// the leg failed on it: how (stored, nodes, fallback, refused), its moves, its ends' node ids, its hops and whether an
// order ran through its far node (pathing-2 PB11)
void LogWalkLink(Player* bot, HeldTrip const& data, TravelWalk::LinkWalk const& walk, bool done)
{
    if (!walk.Active())
        return;
    TravelGraph const& graph = TravelGraph::Instance();
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, done ? "walk_link" : "walk_link_failed",
                       TravelWalk::RowWord(walk), static_cast<float>(walk.moves),
                       {{"from", static_cast<float>(graph.GetNode(walk.from).id)},
                        {"to", static_cast<float>(graph.GetNode(walk.to).id)},
                        {"hops", static_cast<float>(walk.hops)},
                        {"through", walk.through ? 1.0f : 0.0f}},
                       data.tripId);
    // PA54 trace (debug log, once per failed link; Vetteri's walk_link_failed stored): the stored point the walk had
    // ordered and the bot's spot when the leg failed on it
    if (!done)
        LOG_DEBUG("playerbots",
                  "[Route] {} walk_link_failed {} on link {}>{}: point {}/{}, {} moves, {} hops, {} strikes; at "
                  "({:.1f}, {:.1f}, {:.1f})",
                  bot->GetName(), TravelWalk::RowWord(walk), graph.GetNode(walk.from).id, graph.GetNode(walk.to).id,
                  walk.point == TravelWalk::NO_POINT ? -1 : static_cast<int64>(walk.point) + 1,
                  walk.link == TravelWalk::NO_LINK ? 0 : graph.PathOf(graph.GetLink(walk.link)).size(), walk.moves,
                  walk.hops, walk.strikes, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
}

// A fly leg's end (WU10): its trip rows, fly_leg when done or fly_leg_failed (as walk_leg: how the bot went, its
// seconds in combat, its seconds against the estimate; a failed takeoff's row has why instead of how the bot went),
// then fly_height (raised when the real-height check lifted a waypoint, else planned): the highest z flown, against
// the plan's highest z, its levels and the raises
void LogFlyLeg(Player* bot, HeldTrip const& data, uint32 index, TravelLegs::LegRecord const& record, uint32 nowMs,
               uint32 elapsedMs, uint16 climbs, float peakZ, char const* how, bool done, char const* why)
{
    TravelRoute::Leg const& leg = data.trip.legs[index];
    float const seconds = static_cast<float>(elapsedMs) / 1000.0f;
    float const combat = TravelLegs::CombatSeconds(record, nowMs);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, done ? "fly_leg" : "fly_leg_failed",
                       why ? why : TravelLegs::MountWord(record), combat,
                       {{"seconds", seconds}, {"estimate", leg.seconds}, {"leg", static_cast<float>(index + 1)}},
                       data.tripId);
    float plannedZ = leg.to.z;
    for (TravelRoute::Point const& point : leg.flightPoints)
        plannedZ = std::max(plannedZ, point.z);
    WorldLog::Decision(
        bot, WorldLogFormat::DecisionKind::Trip, "fly_height", climbs ? "raised" : "planned", peakZ,
        {{"max_z", plannedZ}, {"levels", static_cast<float>(leg.flightLevels)}, {"climbs", static_cast<float>(climbs)}},
        data.tripId);
    // Where it ended (PA57's open point): the bot's z, the floor below it (FloorBelow's ground) and which test ended a
    // done leg: its landing waypoint reached (waypoint) or down near the end (landed, TravelLegs::LandedAtEnd). The
    // fly_end row (PA73, G418): that word, the height above the end (signed), the yards across, the height above the
    // floor (-1: no floor found)
    TravelRoute::Point const at{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    char const* const ended = !done                                                             ? "failed"
                              : TravelRoute::Distance(at, leg.to) <= TravelLegs::WAYPOINT_YARDS ? "waypoint"
                                                                                                : "landed";
    float const floorZ = CheckMountStateAction::FloorBelow(bot).first;
    float const across = std::hypot(at.x - leg.to.x, at.y - leg.to.y);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "fly_end", ended, at.z - leg.to.z,
                       {{"across", across},
                        {"above_floor", floorZ > INVALID_HEIGHT ? at.z - floorZ : -1.0f},
                        {"leg", static_cast<float>(index + 1)}},
                       data.tripId);
    if (!sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        return;
    // The across and height distances to the end are TravelLegs::LandedAtEnd's two tests (LANDING_YARDS across,
    // AIRBORNE_YARDS in height), so a landing that failed one of them can be told from the other
    LOG_DEBUG("playerbots",
              "[Route] {} fly leg {}/{} {}: {:.0f} yd straight, {:.0f} yd planned at {} levels up to z {:.0f}, flown "
              "up to z {:.0f} with {} raises in {:.0f} s, estimate {:.0f} s, {:.0f} s in combat; ended by {} at z "
              "{:.1f}, floor z {:.1f}, end z {:.1f}, {:.1f} yd across and {:.1f} yd in height from the end",
              bot->GetName(), index + 1, data.trip.legs.size(), how, TravelRoute::Distance(leg.from, leg.to),
              leg.flightYards, leg.flightLevels, plannedZ, peakZ, climbs, seconds, leg.seconds, combat, ended, at.z,
              floorZ, leg.to.z, across, std::fabs(at.z - leg.to.z));
}

// PA17a: a refused walk that starts at the bot's own spot says where the bot was (the walk_start row): choice
// walk_start, reason <movement word>:<takeoff word or may_take_off>, value the height above the engine's ground, alt1
// poly_dz (the nearest walkable polygon's height minus the bot's within 8 yd across and 60 up or down: 999 none,
// -999 tile not loaded), alt2 login_s (seconds since the login). Once per refused start; nothing per tick
void LogWalkStart(Player* bot, uint32 tripId)
{
    float const ground = bot->GetMapHeight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    float const height = ground > INVALID_HEIGHT ? std::max(0.0f, bot->GetPositionZ() - ground) : 0.0f;
    float x = bot->GetPositionX();
    float y = bot->GetPositionY();
    float z = bot->GetPositionZ();
    NavMeshSnap::Result const found = NavMeshSnap::Nearest(bot->GetMap(), x, y, z, 8.0f, 60.0f);
    float const polyDz = found == NavMeshSnap::Result::Found  ? z - bot->GetPositionZ()
                         : found == NavMeshSnap::Result::None ? 999.0f
                                                              : -999.0f;
    char const* const takeoff = CheckMountStateAction::NoTakeoffHere(bot);
    std::string const reason =
        std::string(TravelLegs::WalkStartMovement(bot->IsFlying(), bot->Unit::IsFalling(), bot->IsInWater(),
                                                  bot->GetTransport() != nullptr, bot->IsMounted())) +
        ":" + (takeoff ? takeoff : "may_take_off");
    float const loginSeconds =
        static_cast<float>(getMSTimeDiff(bot->GetInGameTime(), GameTime::GetGameTimeMS().count())) / 1000.0f;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "walk_start", reason, height,
                       {{"poly_dz", polyDz}, {"login_s", loginSeconds}}, tripId);
}

// The trace of a walk leg's pieces (WT70g-c, debug log only): at its start, its first and last piece, each off the
// graph (the bot's start to a node, the last node to the goal, a direct walk) or a graph link, and its end; when it
// fails, the piece it failed on. A walk leg's leg timeout off the graph fails no_walk (OverdueWalkReason)
void LogWalkPiece(Player* bot, TravelLegs::Trip const& trip, char const* when)
{
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != TravelRoute::LegType::Walk ||
        trip.waypoints.size() < 2 || !sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        return;
    auto const kind = [&trip](size_t index)
    {
        return trip.waypoints[index - 1].node == TravelLegs::NO_NODE ||
                       trip.waypoints[index].node == TravelLegs::NO_NODE
                   ? "off the graph"
                   : "a graph link";
    };
    size_t const count = trip.waypoints.size() - 1;
    size_t const piece = std::clamp<size_t>(trip.next, 1, count);
    TravelRoute::Point const& to = trip.legs[trip.legIdx].to;
    TravelRoute::Point const& at = trip.waypoints[piece].at;
    LOG_DEBUG("playerbots",
              "[Route] {} walk leg {}/{} {}: piece {}/{} {} to ({:.1f}, {:.1f}, {:.1f}); first {}, last {}; leg end "
              "({:.1f}, {:.1f}, {:.1f})",
              bot->GetName(), trip.legIdx + 1, trip.legs.size(), when, piece, count, kind(piece), at.x, at.y, at.z,
              kind(1), kind(count), to.x, to.y, to.z);
}
}  // namespace NewRpgInternal
