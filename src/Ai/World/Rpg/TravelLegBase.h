/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRAVELLEGBASE_H
#define PLAYERBOTS_TRAVELLEGBASE_H

// The leg rules' shared declarations: what TravelLegRules.h and VesselRules.h both read. Include TravelLegRules.h

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "RouteRules.h"
#include "TravelLegTypes.h"
#include "TravelLifecycle.h"
#include "TravelWalkRules.h"

namespace TravelLegs
{
using TravelRoute::Distance;

static_assert(TravelGraph::NO_NODE == NO_NODE, "TravelLegs and TravelWalk share the graph's NO_NODE");
constexpr float SAME_POINT_YARDS = 0.5f;  // a leg end this close to a graph node is that node
constexpr float WAYPOINT_YARDS = 5.0f;    // a walk waypoint is reached this close
constexpr float GOAL_YARDS = 10.0f;       // the route's last waypoint
constexpr float LEAVE_YARDS = 150.0f;     // a trip leaves or joins its route by a walk this long (AskLeave)
constexpr float ROAD_JOIN_FACTOR =
    5.0f;  // PA.51: a road link's yards count so many times in a join against LEAVE_YARDS
constexpr float ROAD_LEAVE_FACTOR = 3.0f;      // ... and in a leave (tuning values: read from the nights)
constexpr float NOOP_SECONDS = 1.0f;           // a walk leg this short with ends within WAYPOINT_YARDS is no step
constexpr float PORTAL_EXIT_YARDS = 50.0f;     // a portal within one map lands the bot this close to its exit at most
constexpr float FLIGHT_MASTER_YARDS = 15.0f;   // the flight leg's node stands at the master: talk from here
constexpr float LANDING_YARDS = 30.0f;         // a flight has landed at its leg's end
constexpr float WALK_FLOOR_SPEED = 7.0f;       // yd/s: a walk leg's time is at least its straight line at run speed
constexpr float WALK_TIMEOUT_FACTOR = 3.0f;    // walk: estimate x 3 + slack
constexpr float FLIGHT_TIMEOUT_FACTOR = 2.0f;  // flight: path seconds x 2 + slack
constexpr std::uint32_t LEG_SLACK_MS = 60 * 1000;
constexpr std::uint32_t PORTAL_TIMEOUT_MS = 20 * 1000;
constexpr std::uint32_t TRIP_SLACK_MS = 10 * 60 * 1000;  // the current route's estimate x 3 + this
constexpr std::uint8_t MAX_REPLANS = 3;       // new routes per trip after failed legs; then the trip is given up
constexpr std::uint8_t MAX_SPOT_FAILS = 4;    // takeoffs refused where the bot stands that replan outside MAX_REPLANS
constexpr float HEARTH_ARRIVE_YARDS = 40.0f;  // a hearth leg is done within this of the bind point
constexpr std::uint32_t HEARTH_SLACK_MS = 30 * 1000;    // a hearth leg's time beyond its cooldown wait and cast
constexpr float TELEPORT_ARRIVE_YARDS = 40.0f;          // a class teleport leg is done within this of its landing
constexpr std::uint32_t TELEPORT_SLACK_MS = 30 * 1000;  // a class teleport leg's time beyond its cooldown and cast
constexpr std::uint32_t REPLAN_DELAY_MS = 2000;  // the failed leg's stuck report reaches the published book first
constexpr std::uint32_t LEGS_PER_TICK = 4;       // finished legs passed in one tick at most
constexpr std::uint32_t WAYPOINTS_PER_TICK = 4;  // reached waypoints passed in one tick at most
constexpr std::uint8_t MAX_RESUBMITS = 3;        // route requests asked again per trip after a late or lost answer
constexpr std::uint8_t LEG_DEATHS = 2;           // deaths on one leg fail it (FailReason::Death)
constexpr std::uint8_t TRIP_DEATHS = 3;          // deaths on one trip end it
// Fly legs (own flying mount, WU10)
constexpr float FLY_WAYPOINT_YARDS = 25.0f;    // a flight waypoint is reached this close (3D)
constexpr float FLY_CLIMB_YARDS = 30.0f;       // the climb after the takeoff and the descent before the landing
constexpr float LANDING_CHECK_YARDS = 150.0f;  // the landing spot is checked from this close (2D; NeedsLandingCheck)
// The creatures at the landing are looked at from this close (2D; NeedsLandingLook): the awareness picture ends 100 yd
// (2D) from the bot at any height, so it then holds what stands up to 40 yd beyond the landing
constexpr float LANDING_LOOK_YARDS = 60.0f;
constexpr float LANDING_CLEAR_YARDS = 5.0f;    // a landing keeps this off a creature's circle
constexpr float LANDING_BAND_YARDS = 1.0f;     // a circle's height band is this much wider, as the walk has it
constexpr float LANDING_SEARCH_YARDS = 60.0f;  // an indoor landing moves at most this far back along the flight
constexpr float LANDING_STEP_YARDS = 4.0f;     // the outdoor search's step
constexpr float LANDING_SKY_YARDS = 3.0f;      // a surface this far above a landing's floor covers it (OpenSky)
constexpr std::size_t LANDING_NODES = 4;       // open graph nodes a walk is asked from once the line has no landing
constexpr std::size_t LANDING_NODE_SCAN = 16;  // nodes nearest the end looked at for them (a cave's own nodes first)
constexpr float LANDING_NODE_YARDS = 450.0f;   // and only within this (2D): a cave's mouth lies up to 390 yd out
constexpr std::uint8_t FLY_MOUNT_TRIES = 3;    // real mount tries (NoteMountTry) before the takeoff fails
constexpr std::uint32_t FLY_MOUNT_RETRY_MS = 5 * 1000;  // a mount cast is tried again after this
constexpr float FLY_MIN_CLEARANCE_YARDS = 15.0f;        // the real-height check: at least this above the ground ahead
constexpr float FLY_RAISE_CAP_YARDS = 250.0f;           // a raise lifts a waypoint at most this far above the plan
constexpr float FLY_NO_GROUND = -50000.0f;              // a height sample at or below: no ground found there
constexpr float AIRBORNE_YARDS = 5.0f;                  // a bot on its flyer this far above the floor flies

// The flight down after a fly leg failed in the air takes at most this (StepDescent)
constexpr std::uint32_t DESCENT_TIMEOUT_MS = 90 * 1000;

// What the follower sees of the bot this tick
struct Observation
{
    Point bot;
    bool inFlight{false};      // on a taxi
    bool flyingMount{false};   // on a mount that flies here (a fly leg's takeoff)
    bool flying{false};        // in the air on it (MOVEMENTFLAG_FLYING); no taxi
    bool takeoffHere{true};    // a fly leg: the bot may mount a flyer and lift off where it stands (outdoors, a flying
                               // area by its real area, not in water, no battle)
    std::uint32_t money{0};    // copper
    std::uint32_t nowMs{0};    // getMSTime()
    std::uint32_t aboard{0};   // the gameobject entry of the transport the bot is a passenger of; 0 none
    TransportSight transport;  // transport legs only
    std::uint64_t aboardGuid{0};
    bool membershipAvailable{true};
    bool boardMotion{false};     // the bot's own boarding move onto the transport it is aboard has not reported yet
    bool followersAtDock{true};  // PA170: the bot's near followers stand at its boarding stop's dock (FillFollowers)
    std::optional<TravelLifecycle::Outcome> passengerOutcome;
    std::uint32_t legMs{0};  // the leg clock (TravelProgress::State::LegMs): the time the bot could act on the leg
    // WT70c: the leg's two stop records (Leg::crossFrom, crossTo in the graph's crossing index; null without one) and,
    // aboard, the bot's own offset in the vessel's frame (the deck walk's reach test)
    TravelCrossing::Stop const* boardAt{nullptr};
    TravelCrossing::Stop const* leaveAt{nullptr};
    std::uint32_t leaveIndex{TravelCrossing::NO_STOP};  // the get-off: leaveAt's index
    TravelLifecycle::Point offset;
};

struct Decision
{
    Act act{Act::Wait};
    // Walk, Fly: where to; UseTrigger, TalkFlightMaster, Mount: the leg's start; Ride: the leg's end. A transport
    // leg's acts name no deck point: the follower reads the row from the leg's stop record (RowNow). Its Walk goes to
    // the row's dock point; Board, Deck and Disembark carry that dock point and Stand the leg's end, for the hold line
    Point target;
    FailReason reason{FailReason::None};
};

// Routes begin and end with walks of 0 seconds (start or goal on a node); a 0-second walk whose ends lie apart is
// walked, not skipped
inline bool IsNoOp(Leg const& leg)
{
    return leg.type == LegType::Walk && leg.seconds < NOOP_SECONDS && leg.from.mapId == leg.to.mapId &&
           Distance(leg.from, leg.to) <= WAYPOINT_YARDS;
}

inline std::uint32_t LegTimeoutMs(Leg const& leg)
{
    switch (leg.type)
    {
        case LegType::Walk:
        {
            float seconds = leg.seconds;
            if (leg.from.mapId == leg.to.mapId)
                seconds = std::max(seconds, Distance(leg.from, leg.to) / WALK_FLOOR_SPEED);
            return static_cast<std::uint32_t>(seconds * WALK_TIMEOUT_FACTOR * 1000.0f) + LEG_SLACK_MS;
        }
        case LegType::Portal:
        case LegType::StaticPortal:
            return PORTAL_TIMEOUT_MS;
        case LegType::Flight:
        case LegType::Fly:
            return static_cast<std::uint32_t>(leg.seconds * FLIGHT_TIMEOUT_FACTOR * 1000.0f) + LEG_SLACK_MS;
        case LegType::Hearth:
            // The route's seconds hold the cooldown wait, the cast and the stone's worth, which is no time
            return static_cast<std::uint32_t>(std::max(0.0f, leg.seconds - TravelRoute::HEARTH_WORTH_SECONDS) *
                                              1000.0f) +
                   HEARTH_SLACK_MS;
        case LegType::Teleport:
            // The route's seconds hold the cast and the cooldown left when it was asked
            return static_cast<std::uint32_t>(std::max(0.0f, leg.seconds) * 1000.0f) + TELEPORT_SLACK_MS;
        default:  // a transport leg runs on its vessel's bounds (NextDeadlineMs)
            return LEG_SLACK_MS;
    }
}

// The probed walk off the graph the bot heads along now (Trip::piece, WT56): the yards it runs beyond its straight
// line, from the piece's start through its ordered points to its end; 0 without a Walk probe for the waypoint in hand.
// The orders lie at least SPACING_YARDS apart, so the length falls a little short of the path's; the leg clock's
// factor covers that (G203). O(orders), no allocation
inline float ProbedDetourYards(Trip const& trip)
{
    TravelWalk::PieceWalk const& piece = trip.piece;
    if (piece.probe != TravelWalk::Probe::Walk || !piece.For(trip.legIdx, trip.next) || trip.next == 0 ||
        trip.next >= trip.waypoints.size())
        return 0.0f;
    Point const& from = trip.waypoints[trip.next - 1].at;
    Point const& to = trip.waypoints[trip.next].at;
    float yards = 0.0f;
    float x = from.x;
    float y = from.y;
    float z = from.z;
    auto const walk = [&](float nx, float ny, float nz)
    {
        yards += std::sqrt((nx - x) * (nx - x) + (ny - y) * (ny - y) + (nz - z) * (nz - z));
        x = nx;
        y = ny;
        z = nz;
    };
    for (TravelWalk::ProbePoint const& point : piece.orders)
        walk(point.x, point.y, point.z);
    walk(to.x, to.y, to.z);
    return std::max(0.0f, yards - Distance(from, to));
}

// A walk leg's limit (G203): LegTimeoutMs from its straight line and estimate, plus the probed walks' detours at
// WALK_FLOOR_SPEED and the same factor: those of the waypoints passed on the leg (Trip::detourYards) and the one in
// hand. Only the leg's clock widens; a walk that stalls still ends, by its progress (TravelProgress) or at this
// bound, which stays finite
inline std::uint32_t WalkTimeoutMs(Trip const& trip, Leg const& leg)
{
    float const detour = trip.detourYards + ProbedDetourYards(trip);
    float const ms = std::min(detour / WALK_FLOOR_SPEED * WALK_TIMEOUT_FACTOR * 1000.0f, 1.0e9f);
    return LegTimeoutMs(leg) + static_cast<std::uint32_t>(ms);
}

// Defined in VesselRules.h: a transport leg's limits, read by NextDeadlineMs
inline std::uint32_t TransportWaitMs(Trip const& trip, Leg const& leg);
inline std::uint32_t TransportRideMs(Trip const& trip, Leg const& leg);

constexpr std::int64_t NO_DEADLINE = std::numeric_limits<std::int64_t>::max();

// The trip's one expiry, read by the follower (StepLeg, StepOffFirst, TakeRoute) and the progress guard (Maintain): the
// ms left before the current state is overdue, negative once it is. A pending route answer, the get-off and a transport
// leg run on the wall clock (the service's keep, the vessel's timetable), every other leg on the leg clock legMs (the
// time the bot could act on it, TravelProgress::State::LegMs). route: the request the follower waits for, if any
inline std::int64_t NextDeadlineMs(Trip const& trip, std::uint32_t nowMs, std::uint32_t legMs,
                                   RouteWait const* route = nullptr)
{
    auto const left = [](std::uint32_t elapsedMs, std::uint32_t boundMs)
    { return static_cast<std::int64_t>(boundMs) - static_cast<std::int64_t>(elapsedMs); };
    if (route && route->waiting)
        return left(nowMs - route->requestedMs, TravelRoute::ANSWER_KEEP_MS);
    if (trip.offFirst.sinceMs)
        return left(nowMs - trip.offFirst.sinceMs, trip.offFirst.boundMs);
    if (trip.legIdx >= trip.legs.size())
        return NO_DEADLINE;
    Leg const& leg = trip.legs[trip.legIdx];
    if (leg.type == LegType::Transport)
        return trip.passengerGuid ? left(nowMs - trip.boardedMs, TransportRideMs(trip, leg))
                                  : left(nowMs - trip.legStartMs, TransportWaitMs(trip, leg));
    return left(legMs, leg.type == LegType::Walk ? WalkTimeoutMs(trip, leg) : LegTimeoutMs(leg));
}
}  // namespace TravelLegs

#endif
