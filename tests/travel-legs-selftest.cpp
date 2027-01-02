/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of RPG_TRAVEL's leg sequencing (src/Ai/World/Rpg/TravelLegRules.h) with scripted observations:
// a route walk -> portal -> walk -> flight -> walk with no-op walks at both ends, the timeouts per leg type, a stuck
// walk with its edge and the replans up to the abort, a wrong map, an unaffordable fare, the leg predicates, the
// waypoints of a leg, the judgement of route answers, what survives the AI's full reset (a far teleport keeps a
// trip) and the whole trip's deadline; then the flight leg's failure (taxi) and its reported hop, the deadline in
// flight and after a replan, the Travel event sources, and the named places of `playerbots route go` (TravelPlaces.h;
// their graph check is in route-rules-selftest). Also what a failed leg writes into the record of failed attempts and
// the replan's copy of it leaves out (a direct walk, the first hop, the goal hop, a link, a ride, a takeoff spot,
// flying; a second stuck walk at one waypoint ends the trip), the walk of a refused order on a ride's or a flight's
// approach (WT.59, with its mutants) and the late answers asked again. Deaths on a leg (the second fails it, the third
// ends the trip) and a leg's mount and combat record. Fly legs (own flying mount): their waypoints, takeoff, height
// check, landing, failures and the replan without flying. Transport legs by stored crossings (WT70c, PLAN 3.21 (10)): a
// ship across maps through its states by the rows of its two stop records (case 1), the vessel leaving under a boarding
// walk or jump (3), a row that fails while it stands and the next one (4), a stop or vessel without a crossing (5), the
// wait clock (6), a crossing without an outcome (7), a lost ride (8), the far stop's rows spent and the way back (9), a
// missed exit that rides round (10), the place aboard (12), a fight past the far stop (13) and the get-off by the rows
// of the stop the vessel stands at (13, 14); the stand test (a ship's window, a car's second scan) and the crossing's
// time; the Transport event words.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "MountRules.h"
#include "TravelLegRules.h"
#include "TravelPlaces.h"

using TravelLegs::Act;
using TravelLegs::Decision;
using TravelLegs::FailReason;
using TravelLegs::Observation;
using TravelLegs::Trip;
using TravelRoute::Leg;
using TravelRoute::LegType;
using TravelRoute::Point;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }

    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

// A fake graph: node index -> position
std::vector<Point> const NODES = {
    {0, 0.0f, 0.0f, 0.0f},        // 0 start node
    {0, 100.0f, 0.0f, 0.0f},      // 1
    {0, 200.0f, 0.0f, 0.0f},      // 2 the portal's trigger
    {1, 1000.0f, 1000.0f, 0.0f},  // 3 the portal's exit
    {1, 1100.0f, 1000.0f, 0.0f},  // 4
    {1, 1200.0f, 1000.0f, 0.0f},  // 5 a flight master
    {1, 5000.0f, 5000.0f, 0.0f},  // 6 the landing
    {0, 40.0f, 0.0f, 0.0f},       // 7 the wait point of pier A (node 1), beyond a ship's dock reach of it
    {1, 1000.0f, 950.0f, 0.0f},   // 8 the wait point of pier B (node 3)
};
Point const START{0, -2.0f, 0.0f, 0.0f};
Point const GOAL{1, 5055.0f, 5000.0f, 0.0f};
std::uint32_t const FARE = 500;

Point NodeAt(std::uint32_t index) { return NODES[index]; }

Leg MakeLeg(LegType type, Point from, Point to, std::vector<std::uint32_t> nodes, float seconds, std::uint32_t fare = 0)
{
    Leg leg;
    leg.type = type;
    leg.from = from;
    leg.to = to;
    leg.nodes = std::move(nodes);
    leg.seconds = seconds;
    leg.fareCopper = fare;
    if (type == LegType::Portal)
        leg.object = 99;
    if (type == LegType::StaticPortal)
        leg.object = 190960;
    if (type == LegType::Flight)
        leg.taxiNodes = {10, 11};
    return leg;
}

std::vector<Leg> FullRoute()
{
    return {
        MakeLeg(LegType::Walk, START, NODES[0], {0}, 0.0f),            // a 0-second start walk
        MakeLeg(LegType::Walk, NODES[0], NODES[2], {0, 1, 2}, 30.0f),  // two graph links
        MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f),    // onto map 1
        MakeLeg(LegType::Walk, NODES[3], NODES[5], {3, 4, 5}, 30.0f),  // to the flight master
        MakeLeg(LegType::Flight, NODES[5], NODES[6], {5, 6}, 200.0f, FARE),
        MakeLeg(LegType::Walk, NODES[6], GOAL, {6}, 8.0f),  // off the graph to the goal
        MakeLeg(LegType::Walk, GOAL, GOAL, {}, 0.0f),       // a 0-second end walk
    };
}

Observation At(Point bot, std::uint32_t nowMs, std::uint32_t money = 10000, bool inFlight = false)
{
    Observation seen;
    seen.bot = bot;
    seen.nowMs = nowMs;
    seen.money = money;
    seen.inFlight = inFlight;
    return seen;
}

Trip StartedTrip(std::vector<Leg> legs, std::uint32_t nowMs = 1000)
{
    Trip trip;
    trip.legs = std::move(legs);
    TravelLegs::StartLeg(trip, 0, nowMs, NodeAt);
    return trip;
}

// The record of failed attempts as the follower writes it at a leg's typed end (NewRpgTravelAction::LegFailed): the
// leg's key (TravelLegs::FailureOf) under its fail word and the walk of a refused order (RefusedOrderWalk), then
// AfterFailure. The replan's request carries the plain copy of the live entries (NextRequest), read as the search
// reads it (TravelRoute::RefusalsOf)
constexpr std::uint32_t RECORD_NOW_MS = 1000;
constexpr std::uint32_t RECORD_BASE_MS = 600 * 1000;

using OrderWalk = std::optional<FailedAttempts::Failure> (*)(Trip const&, FailReason, Point const&);

void WriteFailure(FailedAttempts::Record& record, Trip const& trip, FailReason reason, Point const& spot,
                  OrderWalk orderWalk = TravelLegs::RefusedOrderWalk)
{
    FailedAttempts::NoteFailure(record, TravelLegs::FailWord(reason), TravelLegs::FailureOf(trip, GOAL, spot),
                                RECORD_NOW_MS, RECORD_BASE_MS);
    if (std::optional<FailedAttempts::Failure> const walk = orderWalk(trip, reason, spot))
        FailedAttempts::NoteFailure(record, TravelLegs::FailWord(reason), *walk, RECORD_NOW_MS, RECORD_BASE_MS);
}

TravelLegs::Recovery Failed(FailedAttempts::Record& record, Trip& trip, FailReason reason, Point const& spot = START,
                            bool spotClosed = false)
{
    WriteFailure(record, trip, reason, spot);
    return TravelLegs::AfterFailure(trip, reason, spotClosed);
}

TravelRoute::Refusals Refused(FailedAttempts::Record const& record)
{
    return TravelRoute::RefusalsOf(
        TravelLegs::NextRequest({}, GOAL, FailedAttempts::LiveEntries(record, RECORD_NOW_MS)));
}

bool RefusesNothing(TravelRoute::Refusals const& refused)
{
    return refused.links.empty() && refused.walks.empty() && refused.takeoffs.empty() && refused.places.empty() &&
           !refused.flying && !refused.hearth;
}

// The follower's leg clock (TravelProgress::State::LegMs) on a leg nothing interrupts: the time since the leg began
Decision Step(Trip& trip, Observation seen)
{
    seen.legMs = seen.nowMs - trip.legStartMs;
    return TravelLegs::StepLeg(trip, seen);
}

template <class NodeAtFn>
Decision Go(Trip& trip, Observation seen, NodeAtFn const& nodeAt)
{
    seen.legMs = trip.legIdx < trip.legs.size() ? seen.nowMs - trip.legStartMs : 0;
    return TravelLegs::Advance(trip, seen, nodeAt);
}

// The whole route with a simulated bot that does what it is told: walks arrive at once, the trigger takes the bot
// through one tick after it is sent, the taxi takes off one tick after it is taken and lands after one tick of riding
void CheckFullRoute()
{
    Trip trip = StartedTrip(FullRoute());
    Check(trip.legIdx == 1, "the 0-second start walk is skipped");
    Check(trip.waypoints.size() == 3 && trip.waypoints[0].node == 0 && trip.waypoints[2].node == 2,
          "the first walk's waypoints are its nodes 0, 1, 2");

    Point bot = START;
    std::uint32_t money = 10000;
    std::uint32_t nowMs = 1000;
    bool inFlight = false;
    bool portalSent = false;
    bool taxiTaken = false;
    std::string trace;
    std::vector<Point> walked;
    for (int tick = 0; tick < 40; ++tick)
    {
        nowMs += 1000;
        Decision const next = Go(trip, At(bot, nowMs, money, inFlight), NodeAt);
        trace += std::string(trace.empty() ? "" : " ") + ActWord(next.act);
        if (next.act == Act::Arrived || next.act == Act::Fail)
            break;
        switch (next.act)
        {
            case Act::Walk:
                walked.push_back(next.target);
                bot = next.target;
                break;
            case Act::UseTrigger:
                trip.triggered = true;
                portalSent = true;
                break;
            case Act::TalkFlightMaster:
                trip.taxiActivated = true;
                money -= FARE;
                taxiTaken = true;
                break;
            case Act::Ride:
                inFlight = false;
                bot = NODES[6];
                break;
            case Act::Wait:
                if (portalSent)
                {
                    bot = NODES[3];
                    portalSent = false;
                }
                if (taxiTaken)
                {
                    inFlight = true;
                    taxiTaken = false;
                }
                break;
            default:
                break;
        }
    }
    std::string const expected = "walk walk trigger wait walk walk talk wait ride walk arrived";
    Check(trace == expected, "full route: got \"" + trace + "\", want \"" + expected + "\"");
    bool const order = walked.size() == 5 && walked[0].x == 100.0f && walked[1].x == 200.0f && walked[2].x == 1100.0f &&
                       walked[3].x == 1200.0f && walked[4].x == GOAL.x;
    Check(order, "full route: walk targets are nodes 1, 2, 4, 5 and the goal in order");
    Check(money == 10000 - FARE, "full route: the fare is paid once");
    Check(trip.legIdx == trip.legs.size() && trip.replans == 0, "full route: all legs passed without a replan");
}

// A test's freewalk (TestConstraints::FREEWALK): the walk leg's rest is one move to its last waypoint, the next step
// ends the leg wherever the bot stands (a fight after the landing may have moved it), and a portal leg has none
void CheckFreeWalk()
{
    Trip trip = StartedTrip(FullRoute());
    std::uint32_t const leg = trip.legIdx;
    Check(trip.legs[leg].type == LegType::Walk && trip.next + 1 < trip.waypoints.size(),
          "freewalk: a walk leg with waypoints ahead");
    std::optional<Point> const end = TravelLegs::FreeWalkEnd(trip);
    Check(end && end->x == trip.waypoints.back().at.x && end->y == trip.waypoints.back().at.y &&
              trip.next == trip.waypoints.size(),
          "freewalk: the last waypoint, every waypoint passed");
    Decision const next = Go(trip, At(START, 2000), NodeAt);
    Check(trip.legIdx > leg && next.act != Act::Fail, "freewalk: the next step ends the walk leg, the bot elsewhere");
    Check(trip.legs[trip.legIdx].type != LegType::Walk && !TravelLegs::FreeWalkEnd(trip),
          "freewalk: none on the portal leg after it");
}

// World PvP WP67a: the waypoints a walk leaves out for a player it keeps away from count as reached, from the one in
// hand on, and never the leg's last one
void CheckGoneRound()
{
    auto const onWalk = [](std::uint32_t next)
    {
        Trip trip = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[2], {0, 1, 2}, 30.0f)});
        trip.waypoints.clear();
        for (float x : {0.0f, 100.0f, 200.0f, 300.0f, 400.0f})
            trip.waypoints.push_back({{0, x, 0.0f, 0.0f}, TravelLegs::NO_NODE});
        trip.next = next;
        return trip;
    };
    auto const upTo = [](float yards) { return [yards](Point const& at) { return at.x <= yards; }; };
    Trip trip = onWalk(1);
    Check(TravelLegs::PassGoneRound(trip, 0, upTo(0.0f)) == 0 && trip.next == 1, "gone round: none, and none passed");
    Check(TravelLegs::PassGoneRound(trip, 0, upTo(250.0f)) == 2 && trip.next == 3, "gone round: those named, in a row");
    trip = onWalk(1);
    TravelLegs::PassGoneRound(trip, 0, [](Point const& at) { return at.x == 300.0f; });
    Check(trip.next == 1, "gone round: the one in hand is not, so it is walked to first");
    Check(TravelLegs::PassGoneRound(trip, 0, upTo(1000.0f)) == 3 && trip.next == 4,
          "gone round: the leg's last waypoint stays");
    trip = onWalk(1);
    Check(!TravelLegs::PassGoneRound(trip, 1, upTo(1000.0f)), "gone round: nothing on another map");
    Trip portal = StartedTrip({MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)});
    Check(!TravelLegs::PassGoneRound(portal, 0, upTo(1e6f)), "gone round: walk legs only");
    Trip done;
    Check(!TravelLegs::PassGoneRound(done, 0, upTo(1e6f)), "gone round: no leg, nothing");
}

void CheckTimeouts()
{
    // Walk: estimate x 3 + 60 s; completion by position wins over the timeout
    Leg const walk = MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 100.0f);
    Check(TravelLegs::LegTimeoutMs(walk) == 360000, "walk timeout = 100 s x 3 + 60 s");
    Trip trip = StartedTrip({walk}, 0);
    Check(Step(trip, At(NODES[0], 359999)).act == Act::Walk, "walk: no timeout before 360 s");
    Decision const late = Step(trip, At(NODES[0], 360001));
    Check(late.act == Act::Fail && late.reason == FailReason::Timeout, "walk: Fail(timeout) after 360 s");
    Check(Step(trip, At(NODES[1], 999999)).act == Act::Done, "walk: an arrival after the time is done");

    // A 0-second walk whose end lies 700 yd away: walked, with time for 700 yd at run speed
    Leg const moved = MakeLeg(LegType::Walk, NODES[6], {1, 5700.0f, 5000.0f, 0.0f}, {6}, 0.0f);
    Check(!TravelLegs::IsNoOp(moved), "a 0-second walk whose end moved is not skipped");
    Check(TravelLegs::LegTimeoutMs(moved) == 360000, "a moved walk's timeout uses its straight line (100 s)");
    Check(TravelLegs::IsNoOp(MakeLeg(LegType::Walk, GOAL, GOAL, {}, 0.0f)), "a 0-second walk in place is skipped");
    Check(!TravelLegs::IsNoOp(MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 0.0f)), "a portal is no no-op");

    // Portal: 20 s after the leg began
    Trip portal = StartedTrip({MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)}, 0);
    portal.triggered = true;
    Check(Step(portal, At(NODES[2], 19000)).act == Act::Wait, "portal: waits for the trigger");
    Decision const stuckPortal = Step(portal, At(NODES[2], 21000));
    Check(stuckPortal.act == Act::Fail && stuckPortal.reason == FailReason::NoArrival,
          "portal: Fail(no_arrival) after 20 s");

    // Flight: path seconds x 2 + 60 s before take-off; none in the air
    Leg const flight = MakeLeg(LegType::Flight, NODES[5], NODES[6], {5, 6}, 200.0f, FARE);
    Check(TravelLegs::LegTimeoutMs(flight) == 460000, "flight timeout = 200 s x 2 + 60 s");
    Trip flying = StartedTrip({flight}, 0);
    flying.taxiActivated = true;
    Check(Step(flying, At(NODES[5], 459000)).act == Act::Wait, "flight: waits for take-off");
    Check(Step(flying, At(NODES[5], 461000)).reason == FailReason::Timeout,
          "flight: Fail(timeout) when the taxi never takes off");
    Check(Step(flying, At({1, 3000.0f, 3000.0f, 300.0f}, 900000, 0, true)).act == Act::Ride,
          "flight: no timeout in the air");
}

// G203: a walk leg's limit follows the walk it probed. A direct walk of 100 yd whose probe found 300 yd (straight
// line limit 100 / 7 s x 3 + 60 s = 102.9 s; probed 300 / 7 s x 3 + 60 s = 188.6 s)
void CheckProbedLimit()
{
    Point const from{0, 0.0f, 0.0f, 0.0f};
    Point const to{0, 100.0f, 0.0f, 0.0f};
    Leg const direct = MakeLeg(LegType::Walk, from, to, {}, 0.0f);
    auto const probed = [&](TravelWalk::Probe probe, std::uint32_t next)
    {
        Trip trip = StartedTrip({direct}, 0);
        trip.piece.probe = probe;
        trip.piece.leg = 0;
        trip.piece.next = next;
        trip.piece.orders = {{0.0f, 100.0f, 0.0f}, {100.0f, 100.0f, 0.0f}};  // 100 + 100 + 100 yd to the end
        return trip;
    };
    Check(TravelLegs::LegTimeoutMs(direct) == 102857, "probed limit: the straight line's limit is 102.9 s");
    Trip arrives = probed(TravelWalk::Probe::Walk, 1);
    std::uint32_t const limit = TravelLegs::WalkTimeoutMs(arrives, direct);
    Check(std::fabs(TravelLegs::ProbedDetourYards(arrives) - 200.0f) < 0.01f && limit >= 188500 && limit <= 188600,
          "probed limit: a probe of 300 yd on 100 yd adds 200 yd: 188.6 s");
    Decision const pastOld = Step(arrives, At({0, 50.0f, 100.0f, 0.0f}, 103000));
    Check(pastOld.act == Act::Walk && pastOld.target.x == to.x,
          "probed limit: past the straight line's limit the probed walk goes on");
    Check(Step(arrives, At(to, 150000)).act == Act::Done, "probed limit: the probed walk arrives");
    Trip stalls = probed(TravelWalk::Probe::Walk, 1);
    Check(Step(stalls, At(from, 188000)).act == Act::Walk, "probed limit: a stalled walk runs to the probed limit");
    Decision const late = Step(stalls, At(from, 189000));
    Check(late.act == Act::Fail && late.reason == FailReason::NoWalk,
          "probed limit: a stalled probed walk still ends no_walk past the probed limit");

    // Only a Walk probe for the waypoint in hand widens the limit
    Trip other = probed(TravelWalk::Probe::Walk, 2);
    Trip refused = probed(TravelWalk::Probe::PathType, 1);
    Trip none = probed(TravelWalk::Probe::None, 1);
    bool const notWidened = Step(other, At(from, 103000)).reason == FailReason::NoWalk &&
                            Step(refused, At(from, 103000)).reason == FailReason::NoWalk &&
                            Step(none, At(from, 103000)).reason == FailReason::NoWalk;
    Check(notWidened, "probed limit: another waypoint's probe, a refused one or none keep the straight line's limit");

    // A passed piece's detour stays on the leg's clock: the start walk off the graph to node 0, then the link to node 1
    Leg const viaNodes = MakeLeg(LegType::Walk, {0, 0.0f, -100.0f, 0.0f}, NODES[1], {0, 1}, 20.0f);
    Trip passed = StartedTrip({viaNodes}, 0);
    passed.piece.probe = TravelWalk::Probe::Walk;
    passed.piece.leg = 0;
    passed.piece.next = 1;
    passed.piece.orders = {{-100.0f, -100.0f, 0.0f}, {-100.0f, 0.0f, 0.0f}};  // 300 yd for 100
    Check(Step(passed, At(NODES[0], 1000)).act == Act::Walk && passed.next == 2 &&
              std::fabs(passed.detourYards - 200.0f) < 0.01f &&
              TravelLegs::WalkTimeoutMs(passed, viaNodes) > TravelLegs::LegTimeoutMs(viaNodes) + 85000,
          "probed limit: the start walk's detour stays on the leg's limit once the bot passed node 0");
    TravelLegs::StartLeg(passed, 0, 2000, NodeAt);
    Check(passed.detourYards == 0.0f, "probed limit: a new leg starts with no detour");
}

void CheckStuckAndReplans()
{
    Trip trip = StartedTrip(FullRoute());
    Check(Go(trip, At(NODES[1], 2000), NodeAt).act == Act::Walk && trip.next == 2, "stuck: the walk heads for node 2");
    auto const edge = TravelLegs::StuckEdge(trip);
    Check(edge.first == 1 && edge.second == 2, "stuck: the edge is node 1 -> node 2");

    FailedAttempts::Record record;
    Check(Failed(record, trip, FailReason::Stuck) == TravelLegs::Recovery::Replan &&
              Refused(record).links.size() == 1 && Refused(record).AvoidsEdge(1, 2) && Refused(record).walks.empty(),
          "replan 1 of 3 is granted; the record refuses the link 1 -> 2 to the next route");
    for (int replan = 2; replan <= TravelLegs::MAX_REPLANS; ++replan)
        Check(TravelLegs::AfterFailure(trip, FailReason::Timeout) == TravelLegs::Recovery::Replan,
              "replan " + std::to_string(replan) + " of 3 is granted");
    Check(TravelLegs::AfterFailure(trip, FailReason::Stuck) == TravelLegs::Recovery::Abort,
          "the fourth failure aborts the trip");
    Trip fresh;
    Check(TravelLegs::AfterFailure(fresh, FailReason::Unsupported) == TravelLegs::Recovery::Abort,
          "an unsupported leg aborts at once");
    Check(TravelLegs::AfterFailure(fresh, FailReason::NoRoute) == TravelLegs::Recovery::Abort,
          "no route aborts at once");
    FailedAttempts::Record offMesh;
    Check(Failed(offMesh, fresh, FailReason::OffMesh) == TravelLegs::Recovery::Abort && offMesh.count == 1 &&
              RefusesNothing(Refused(offMesh)),
          "off the mesh aborts at once; the record's spot closes no route (GoTo's)");
    Check(fresh.replans == 0, "an abort spends no replan");

    // The first walk from the bot's own start has no graph edge yet; the portal's edge is its two nodes
    Trip fromStart = StartedTrip({MakeLeg(LegType::Walk, START, NODES[1], {0, 1}, 20.0f)});
    Check(fromStart.waypoints.size() == 3 && fromStart.waypoints[0].node == TravelLegs::NO_NODE,
          "a walk from the bot's start: start, node 0, node 1");
    Check(TravelLegs::StuckEdge(fromStart).first == TravelLegs::NO_NODE, "no edge from the bot's start point");
    Trip portal = StartedTrip({MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)});
    auto const portalEdge = TravelLegs::StuckEdge(portal);
    Check(portalEdge.first == 2 && portalEdge.second == 3, "the portal's edge is node 2 -> node 3");
}

// G213, from PA12's trip questgiver-12818-32333-refused (Nanri, trip 3163): one walk leg to the questgiver, its last
// piece (the last node to the goal) refused no_walk at 12 s; each replan walked to another last node and was refused
// the same way, the fourth failure ended the trip at 783 s. A refused walk to the trip's own end now ends the trip at
// the second such refusal, or at the first where the probe found that no walk reaches the end
void CheckRefusedEnd()
{
    using TravelLegs::Recovery;
    Point const end{0, 140.0f, 30.0f, 0.0f};
    auto const lastPiece = [&](std::uint32_t lastNode, TravelWalk::Probe probe, TravelWalk::ProbeWhy why)
    {
        Trip trip = StartedTrip({MakeLeg(LegType::Walk, NODES[0], end, {0, lastNode}, 30.0f)});
        trip.next = static_cast<std::uint32_t>(trip.waypoints.size() - 1);
        trip.piece.probe = probe;
        trip.piece.why = why;
        trip.piece.leg = 0;
        trip.piece.next = trip.next;
        return trip;
    };
    using TravelWalk::Probe;
    using TravelWalk::ProbeWhy;

    FailedAttempts::Record record;
    Trip trip = lastPiece(1, Probe::PathType, ProbeWhy::None);
    Point const firstNode = trip.waypoints[trip.next - 1].at;
    Check(trip.waypoints.back().at.x == end.x && trip.waypoints[trip.next].node == TravelLegs::NO_NODE,
          "refused end: the route's last waypoint is the goal, off the graph");
    Check(Failed(record, trip, FailReason::NoWalk) == Recovery::Replan && trip.replans == 1 && record.count == 1 &&
              Refused(record).AvoidsWalk(firstNode, end),
          "refused end: the first refusal replans; the record refuses that walk to the goal");
    // The replan's route ends at another last node, whose walk to the same goal is refused too
    Trip replanned = lastPiece(2, Probe::PathType, ProbeWhy::None);
    trip.legs = replanned.legs;
    TravelLegs::StartLeg(trip, 0, 5000, NodeAt);
    trip.next = static_cast<std::uint32_t>(trip.waypoints.size() - 1);
    trip.piece = replanned.piece;
    Point const secondNode = trip.waypoints[trip.next - 1].at;
    Check(Failed(record, trip, FailReason::NoWalk) == Recovery::Abort && trip.replans == 1 && record.count == 2 &&
              Refused(record).AvoidsWalk(secondNode, end),
          "refused end: the same end refused again ends the trip (no_walk); the record holds that walk too");

    // At once where the probe found that no walk reaches the end itself: lab6's run scn-261122032640 ended 45 -refused
    // trips at their first refusal path_type no_end (e.g. Sildatarii, 330 yd), one steps no_end (Lyzia) and the
    // fragment ends (no probe line, 13-90 yd)
    bool atOnce = true;
    for (auto const& [probe, why] :
         {std::pair{Probe::Fragment, ProbeWhy::None}, std::pair{Probe::PathType, ProbeWhy::NoEnd}})
    {
        Trip hopeless = lastPiece(1, probe, why);
        atOnce = atOnce && TravelLegs::AfterFailure(hopeless, FailReason::NoWalk) == Recovery::Abort;
    }
    Check(atOnce, "refused end: a goal on a fragment or without a polygon ends the trip at once");
    // pathing-2 PB13c: a goal out of every walk's reach is the goal's fault: its place is refused and the bot's spot
    // stays open for another goal; a start's own fault (no_start, no_join on the first piece) closes the spot
    auto const goalPoint = TravelLegs::FailurePoint(end);
    auto const spotPoint = TravelLegs::FailurePoint(START);
    auto const otherPoint = TravelLegs::FailurePoint({0, 500.0f, 500.0f, 0.0f});
    auto const offered = [&](TravelWalk::Probe probe, TravelWalk::ProbeWhy why)
    {
        Trip first = StartedTrip({MakeLeg(LegType::Walk, START, end, {}, 10.0f)});
        first.next = static_cast<std::uint32_t>(first.waypoints.size() - 1);
        first.piece.probe = probe;
        first.piece.why = why;
        first.piece.leg = 0;
        first.piece.next = first.next;
        FailedAttempts::Record written;
        FailedAttempts::NoteFailure(written, "no_walk", TravelLegs::FailureOf(first, end, START), 0, RECORD_BASE_MS);
        return std::pair{FailedAttempts::Offered(written, goalPoint, spotPoint, 1000),
                         FailedAttempts::Offered(written, otherPoint, spotPoint, 1000)};
    };
    for (auto const& [probe, why] :
         {std::pair{Probe::Fragment, ProbeWhy::None}, std::pair{Probe::PathType, ProbeWhy::NoEnd}})
        Check(offered(probe, why) == std::pair{false, true},
              "refused end: an unreachable goal is not offered again, another goal from the same spot is");
    for (auto const& [probe, why] :
         {std::pair{Probe::PathType, ProbeWhy::NoStart}, std::pair{Probe::PathType, ProbeWhy::NoJoin}})
        Check(!offered(probe, why).second, "refused end: a start's own fault closes the spot");

    // Water-movement WM8b: a goal the water refuses ends the trip at once with the water's word and refuses its place
    for (auto const& [why, reason] :
         {std::pair{ProbeWhy::DiveBlocked, FailReason::DiveBlocked},
          std::pair{ProbeWhy::DiveDeep, FailReason::DiveDeep}, std::pair{ProbeWhy::NoWater, FailReason::NoWater}})
    {
        Trip wet = lastPiece(1, Probe::PathType, why);
        std::string const word = TravelLegs::FailWord(reason);
        Check(TravelLegs::WaterReason(wet, why, FailReason::NoWalk) == reason && word == TravelWalk::DiveWord(why),
              "refused end: the water's reason: " + word);
        FailedAttempts::Record written;
        FailedAttempts::NoteFailure(written, word, TravelLegs::FailureOf(wet, end, START), 0, RECORD_BASE_MS);
        Check(!FailedAttempts::Offered(written, goalPoint, spotPoint, 1000) &&
                  FailedAttempts::Offered(written, otherPoint, spotPoint, 1000),
              "refused end: the goal's place is refused, another from the same spot is not: " + word);
        Check(TravelLegs::AfterFailure(wet, reason) == Recovery::Abort && !wet.replans,
              "refused end: no replan: " + word);
        Trip leaves = lastPiece(1, Probe::PathType, why);
        leaves.shortcut = TravelLegs::Shortcut::Leave;
        leaves.shortcutAt = leaves.next;
        Check(TravelLegs::WaterReason(leaves, why, FailReason::NoWalk) == FailReason::NoWalk,
              "refused end: a leave the water refuses goes back to its route: " + word);
        Trip before = lastPiece(1, Probe::PathType, why);
        before.next = 1;
        Check(before.waypoints.size() < 3 ||
                  TravelLegs::WaterReason(before, why, FailReason::NoWalk) == FailReason::NoWalk,
              "refused end: a walk to a waypoint before the goal keeps its reason: " + word);
    }

    Trip outOfNodes = lastPiece(1, Probe::PathType, ProbeWhy::Nodes);
    Check(TravelLegs::AfterFailure(outOfNodes, FailReason::NoWalk) == Recovery::Replan,
          "refused end: a search out of nodes replans");

    // PA115e: a trip whose bot was teleported away (Moved) replans from where it stands, counted in MAX_REPLANS, and
    // its record refuses nothing (no walk, link or place)
    FailedAttempts::Record movedRecord;
    Trip moved = lastPiece(1, Probe::PathType, ProbeWhy::None);
    Check(Failed(movedRecord, moved, FailReason::Moved) == Recovery::Replan && moved.replans == 1 &&
              !moved.endRefused && RefusesNothing(Refused(movedRecord)),
          "moved: a teleported trip replans and refuses nothing");
    moved.replans = TravelLegs::MAX_REPLANS;
    Check(TravelLegs::AfterFailure(moved, FailReason::Moved) == Recovery::Abort,
          "moved: beyond MAX_REPLANS the trip ends");

    // A search that spent the walk's piece of mesh short of the end (no_join) says nothing about the end: in the same
    // run five trips PA12's run had brought there ended at such a first refusal, 68-247 yd short of the goal
    // (mailbox-195617-150745, Nathomua: path_type no_join after 1 step from 96 yd; mailbox-195620-933,
    // station_anvil-23302-13810, questgiver-5505-90466, trainer-23103-41829). It replans once, as any first refusal;
    // the same end refused again ends the trip
    FailedAttempts::Record joinRecord;
    Trip noJoin = lastPiece(1, Probe::PathType, ProbeWhy::NoJoin);
    Check(Failed(joinRecord, noJoin, FailReason::NoWalk) == Recovery::Replan && noJoin.replans == 1,
          "refused end: a first no_join refusal of the end replans");
    Trip joinReplanned = lastPiece(2, Probe::PathType, ProbeWhy::NoJoin);
    noJoin.legs = joinReplanned.legs;
    TravelLegs::StartLeg(noJoin, 0, 5000, NodeAt);
    noJoin.next = static_cast<std::uint32_t>(noJoin.waypoints.size() - 1);
    noJoin.piece = joinReplanned.piece;
    Check(Failed(joinRecord, noJoin, FailReason::NoWalk) == Recovery::Abort && noJoin.replans == 1,
          "refused end: the same end refused no_join again ends the trip");

    // A refused walk that is not to the trip's end replans each time: the start walk, a walk leg before another leg
    Trip start = lastPiece(1, Probe::PathType, ProbeWhy::NoJoin);
    start.next = 1;
    start.piece.next = 1;
    bool const startReplans = TravelLegs::AfterFailure(start, FailReason::NoWalk) == Recovery::Replan &&
                              TravelLegs::AfterFailure(start, FailReason::NoWalk) == Recovery::Replan;
    Trip notLast = StartedTrip({MakeLeg(LegType::Walk, START, NODES[2], {0, 1}, 30.0f),
                                MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)});
    notLast.next = static_cast<std::uint32_t>(notLast.waypoints.size() - 1);
    bool const notLastReplans = TravelLegs::AfterFailure(notLast, FailReason::NoWalk) == Recovery::Replan &&
                                TravelLegs::AfterFailure(notLast, FailReason::NoWalk) == Recovery::Replan;
    Check(startReplans && notLastReplans, "refused end: a refused walk not to the trip's end replans as before");
    // Another failure at the end (a timeout of the last link, stuck) is no refusal of it
    Trip timedOut = lastPiece(1, Probe::PathType, ProbeWhy::NoJoin);
    Check(TravelLegs::AfterFailure(timedOut, FailReason::Timeout) == Recovery::Replan &&
              TravelLegs::AfterFailure(timedOut, FailReason::Timeout) == Recovery::Replan,
          "refused end: a timeout at the end replans as before");
}

// A stuck walk writes its graph link, or its walk off the graph (the start or goal hop, a direct walk), into the record
// of failed attempts; the replan's copy leaves it out
void CheckStuckAvoid()
{
    using TravelLegs::Recovery;
    Point const near{0, 60.0f, 30.0f, 0.0f};

    // A direct walk, then a route through nodes 0 and 1 that gets stuck at the same goal
    FailedAttempts::Record directRecord;
    Trip direct = StartedTrip({MakeLeg(LegType::Walk, START, near, {}, 9.0f)});
    Check(direct.waypoints.size() == 2 && TravelLegs::StuckEdge(direct).first == TravelLegs::NO_NODE,
          "a direct walk has no graph edge");
    Check(Failed(directRecord, direct, FailReason::Stuck) == Recovery::Replan &&
              Refused(directRecord).AvoidsWalk(START, near) && Refused(directRecord).links.empty(),
          "stuck on a direct walk: the next route walks no straight line to the goal");
    direct.legs = {MakeLeg(LegType::Walk, START, near, {0, 1}, 20.0f)};
    TravelLegs::StartLeg(direct, 0, 5000, NodeAt);
    direct.next = static_cast<std::uint32_t>(direct.waypoints.size() - 1);
    Check(Failed(directRecord, direct, FailReason::Stuck) == Recovery::Abort && direct.replans == 1,
          "stuck at the same goal again: the trip ends with 2 replans left");
    Check(Refused(directRecord).walks.size() == 2 && Refused(directRecord).AvoidsWalk(NODES[1], near),
          "stuck on the goal hop: the walk from node 1 to the goal is refused too");

    // The first hop from the bot's start, then the next hop: another waypoint, another replan
    FailedAttempts::Record firstRecord;
    Trip first = StartedTrip({MakeLeg(LegType::Walk, START, NODES[1], {0, 1}, 20.0f)});
    Check(first.next == 1 && Failed(firstRecord, first, FailReason::Stuck) == Recovery::Replan &&
              Refused(firstRecord).AvoidsWalk(START, NODES[0]) && Refused(firstRecord).links.empty(),
          "stuck on the first hop: the walk to node 0 is refused to the next route");
    first.next = 2;
    Check(Failed(firstRecord, first, FailReason::Stuck) == Recovery::Replan && Refused(firstRecord).AvoidsEdge(0, 1) &&
              Refused(firstRecord).walks.size() == 1,
          "stuck at another waypoint: a replan, the link 0 -> 1 refused too");

    // The goal hop from a node: the walk from node 1 to the goal
    FailedAttempts::Record lastRecord;
    Trip last = StartedTrip({MakeLeg(LegType::Walk, NODES[0], near, {0, 1}, 20.0f)});
    last.next = 2;
    Check(last.waypoints.size() == 3 && Failed(lastRecord, last, FailReason::Stuck) == Recovery::Replan &&
              Refused(lastRecord).AvoidsWalk(NODES[1], near) && Refused(lastRecord).links.empty(),
          "stuck on the goal hop: the walk from node 1 to the goal is refused to the next route");

    // A hearth leg walks nowhere: no stuck waypoint
    Trip hearth =
        StartedTrip({MakeLeg(LegType::Hearth, START, NODES[3], {}, 10.0f + TravelRoute::HEARTH_WORTH_SECONDS)});
    Check(!TravelLegs::StuckAgain(hearth) && !hearth.stuckSeen, "a hearth leg keeps no stuck waypoint");

    // PA117g: a failed class teleport leg walks nowhere either; its failure refuses the class teleports (not the
    // hearthstone) to the next route, which is asked
    Leg port = MakeLeg(LegType::Teleport, START, NODES[3], {}, 10.0f);
    port.object = 18960;
    FailedAttempts::Record teleportRecord;
    Trip teleport = StartedTrip({port, MakeLeg(LegType::Walk, NODES[3], GOAL, {}, 50.0f)});
    Check(!TravelLegs::StuckAgain(teleport) && !teleport.stuckSeen, "a teleport leg keeps no stuck waypoint");
    Check(Failed(teleportRecord, teleport, FailReason::Teleport) == Recovery::Replan &&
              Refused(teleportRecord).teleport && !Refused(teleportRecord).hearth &&
              Refused(teleportRecord).links.empty(),
          "teleport: a refused cast refuses the class teleports to the next route");

    // WT58: a walk link refused for no path: the record refuses the link (either way), no walk; a new leg walks no
    // link yet
    FailedAttempts::Record refusedRecord;
    Trip refused = StartedTrip({MakeLeg(LegType::Walk, START, NODES[2], {0, 1, 2}, 30.0f),
                                MakeLeg(LegType::Walk, NODES[3], NODES[6], {3, 4, 5, 6}, 30.0f)});
    refused.next = 2;
    refused.walk.mode = TravelWalk::Mode::Refused;
    refused.walk.from = 0;
    refused.walk.to = 1;
    Check(Failed(refusedRecord, refused, FailReason::NoPath) == Recovery::Replan &&
              Refused(refusedRecord).links.size() == 1 && Refused(refusedRecord).AvoidsEdge(1, 0) &&
              Refused(refusedRecord).walks.empty() && refused.replans == 1,
          "no path: the refused link 0 -> 1 is left out of the replan, either way, no walk");
    refused.next = 1;
    Check(Failed(refusedRecord, refused, FailReason::NoPath) == Recovery::Replan &&
              Refused(refusedRecord).links.size() == 1,
          "no path on the hop from the bot's start: no link to leave out");
    TravelLegs::StartLeg(refused, 1, 6000, NodeAt);
    Check(!refused.walk.Active() && refused.walk.from == TravelLegs::NO_NODE, "a new leg starts with no link walked");

    // WT56: a walk off the graph the navmesh refused (no_walk): the record refuses the walk between its two points
    // (the bot's start to the first node, the last node to the goal, the direct walk), in its direction, no link; the
    // fourth refusal ends the trip
    FailedAttempts::Record offGraphRecord;
    Trip offGraph = StartedTrip({MakeLeg(LegType::Walk, START, NODES[2], {0, 1}, 30.0f)});
    Check(offGraph.waypoints.size() == 4 && offGraph.waypoints[0].node == TravelLegs::NO_NODE &&
              offGraph.waypoints[3].node == TravelLegs::NO_NODE,
          "no walk: the leg's start and end are off the graph");
    Check(Failed(offGraphRecord, offGraph, FailReason::NoWalk) == Recovery::Replan &&
              Refused(offGraphRecord).walks.size() == 1 && Refused(offGraphRecord).AvoidsWalk(START, NODES[0]) &&
              Refused(offGraphRecord).links.empty() && offGraph.replans == 1,
          "no walk to the first node: the replan leaves the start -> node 0 walk out");
    offGraph.next = 3;
    Check(Failed(offGraphRecord, offGraph, FailReason::NoWalk) == Recovery::Replan &&
              Refused(offGraphRecord).walks.size() == 2 && Refused(offGraphRecord).AvoidsWalk(NODES[1], NODES[2]),
          "no walk from the last node to the goal: the replan leaves the node 1 -> goal walk out");
    offGraph.next = 2;
    Check(Failed(offGraphRecord, offGraph, FailReason::NoWalk) == Recovery::Replan &&
              Refused(offGraphRecord).walks.size() == 2 && offGraph.replans == 3,
          "no walk on a graph link refuses no walk");
    Check(TravelLegs::AfterFailure(offGraph, FailReason::NoWalk) == Recovery::Abort,
          "no walk after MAX_REPLANS replans ends the trip");
    Point const nearGoal{0, 58.0f, 0.0f, 0.0f};
    FailedAttempts::Record straightRecord;
    Trip straight = StartedTrip({MakeLeg(LegType::Walk, START, nearGoal, {}, 10.0f)});
    Check(Failed(straightRecord, straight, FailReason::NoWalk) == Recovery::Replan &&
              Refused(straightRecord).walks.size() == 1 && Refused(straightRecord).AvoidsWalk(START, nearGoal) &&
              Refused(straightRecord).links.empty() && straight.replans == 1,
          "no walk on the direct walk: the replan leaves the start -> goal walk out");
    TravelRoute::Refusals const avoiding = Refused(straightRecord);
    Check(avoiding.AvoidsWalk({0, START.x + 6.0f, 6.0f, 0.0f}, {0, nearGoal.x, 7.0f, 0.0f}) &&
              !avoiding.AvoidsWalk(nearGoal, START) &&
              !avoiding.AvoidsWalk(START, {0, nearGoal.x + 11.0f, 0.0f, 0.0f}) &&
              !avoiding.AvoidsWalk({1, START.x, 0.0f, 0.0f}, {1, nearGoal.x, 0.0f, 0.0f}),
          "an avoided walk: both ends within 10 yd, in its direction, on its map");
    Check(std::string(TravelLegs::FailWord(FailReason::NoWalk)) == "no_walk" &&
              std::string(TravelLegs::LegFailedSource(FailReason::NoWalk)) == "leg_failed:no_walk" &&
              std::string(TravelLegs::AbortSource(FailReason::NoWalk)) == "abort:no_walk",
          "no walk: its words");
    // WT70g (WT.56): one path for a refused walk. An overdue walk off the graph (the first walk, the last, the direct
    // one) that never moved or stalled under way fails no_walk, and its replan leaves it out; never stalled, never the
    // same walk. Moved and off the mesh: the off-mesh recovery. A graph link: stuck after a move, stalled without one
    using TravelLegs::OverdueWalkReason;
    Trip overdue = StartedTrip({MakeLeg(LegType::Walk, START, NODES[2], {0, 1}, 30.0f)});
    bool offGraphEnds = true;
    for (std::uint32_t const next : {1u, 3u})
    {
        overdue.next = next;
        offGraphEnds = offGraphEnds && TravelLegs::WalksOffGraph(overdue) &&
                       OverdueWalkReason(overdue, false, false) == FailReason::NoWalk &&
                       OverdueWalkReason(overdue, false, true) == FailReason::NoWalk &&
                       OverdueWalkReason(overdue, true, false) == FailReason::NoWalk &&
                       OverdueWalkReason(overdue, true, true) == FailReason::OffMesh;
    }
    Check(offGraphEnds,
          "an overdue walk off the graph: no_walk at its start and under way, off_mesh after a move off "
          "the mesh");
    overdue.next = 2;
    Check(!TravelLegs::WalksOffGraph(overdue) && OverdueWalkReason(overdue, false, false) == FailReason::None &&
              OverdueWalkReason(overdue, true, false) == FailReason::Stuck &&
              OverdueWalkReason(overdue, true, true) == FailReason::OffMesh,
          "an overdue graph link: stalled without a move, stuck after one");
    bool replansAround = true;
    for (bool const moved : {false, true})
    {
        FailedAttempts::Record record;
        Trip direct = StartedTrip({MakeLeg(LegType::Walk, START, nearGoal, {}, 10.0f)});
        replansAround = replansAround &&
                        Failed(record, direct, OverdueWalkReason(direct, moved, false)) == Recovery::Replan &&
                        Refused(record).walks.size() == 1 && Refused(record).AvoidsWalk(START, nearGoal) &&
                        Refused(record).links.empty() && direct.replans == 1;
    }
    Check(replansAround, "a direct walk that never moved or stalled under way replans without that walk");
    Trip lastWalk = StartedTrip({MakeLeg(LegType::Walk, START, NODES[2], {0, 1}, 30.0f)});
    lastWalk.replans = TravelLegs::MAX_REPLANS;
    lastWalk.next = 3;
    Check(TravelLegs::AfterFailure(lastWalk, OverdueWalkReason(lastWalk, false, false)) == Recovery::Abort &&
              std::string(TravelLegs::AbortSource(OverdueWalkReason(lastWalk, false, false))) == "abort:no_walk",
          "a refused walk past MAX_REPLANS ends the trip abort:no_walk, not stalled");
    // WT70g-c: a walk off the graph whose leg deadline passes under way (an unprobed walk to a fragment end the bot
    // could not cover, lab10 190118: the same walk timed out three times) fails no_walk, and the replan leaves it out;
    // a graph link's walk past its deadline still times out
    Trip lateDirect = StartedTrip({MakeLeg(LegType::Walk, START, nearGoal, {}, 10.0f)});
    Decision const lateOff = Step(lateDirect, At({0, 20.0f, 0.0f, 0.0f}, 1000000));
    FailedAttempts::Record lateRecord;
    bool const lateReplans = lateOff.act == Act::Fail && lateOff.reason == FailReason::NoWalk &&
                             Failed(lateRecord, lateDirect, lateOff.reason) == Recovery::Replan &&
                             Refused(lateRecord).walks.size() == 1 && Refused(lateRecord).AvoidsWalk(START, nearGoal);
    Trip lateLast = StartedTrip({MakeLeg(LegType::Walk, START, NODES[2], {0, 1}, 30.0f)});
    lateLast.next = 3;
    bool const lastNoWalk = Step(lateLast, At({0, 150.0f, 0.0f, 0.0f}, 1000000)).reason == FailReason::NoWalk;
    lateLast.next = 2;
    bool const linkTimesOut = Step(lateLast, At({0, 50.0f, 0.0f, 0.0f}, 1000000)).reason == FailReason::Timeout;
    Check(lateReplans && lastNoWalk && linkTimesOut,
          "a walk off the graph past its leg deadline fails no_walk and replans without it; a graph link times out");
    straight.piece.probe = TravelWalk::Probe::Walk;
    straight.piece.leg = 0;
    straight.piece.next = 1;
    straight.piece.orders.push_back({10.0f, 0.0f, 0.0f});
    TravelLegs::StartLeg(straight, 0, 7000, NodeAt);
    Check(!straight.piece.For(0, 1) && straight.piece.orders.empty() && straight.piece.probe == TravelWalk::Probe::None,
          "a new leg starts with no piece probed");
}

void CheckWrongMapAndFare()
{
    Trip walk = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[2], {0, 1, 2}, 30.0f)});
    Decision const wrong = Step(walk, At(NODES[4], 2000));
    Check(wrong.act == Act::Fail && wrong.reason == FailReason::WrongMap, "a walk on another map fails (wrong map)");

    Trip portal = StartedTrip({MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)});
    Check(Step(portal, At({2, 0.0f, 0.0f, 0.0f}, 2000)).reason == FailReason::WrongMap,
          "a portal leg on a third map fails (wrong map)");

    Leg const flight = MakeLeg(LegType::Flight, NODES[5], NODES[6], {5, 6}, 200.0f, FARE);
    Trip poor = StartedTrip({flight});
    Decision const far = Step(poor, At(NODES[4], 2000, FARE - 1));
    Check(far.act == Act::Fail && far.reason == FailReason::Fare, "an unaffordable flight fails before the walk");
    Decision const there = Step(poor, At(NODES[5], 2000, FARE - 1));
    Check(there.act == Act::Fail && there.reason == FailReason::Fare && !poor.taxiActivated,
          "an unaffordable flight never reaches the flight master's talk");
    Trip rich = StartedTrip({flight});
    Check(Step(rich, At(NODES[4], 2000, FARE)).act == Act::Walk, "an affordable flight walks first");
    Check(Step(rich, At(NODES[5], 2000, FARE)).act == Act::TalkFlightMaster,
          "an affordable flight talks at the master");
}

void CheckPredicates()
{
    Point const sevenYards{0, 107.0f, 0.0f, 0.0f};
    // The goal is reached within 10 yd, a waypoint before it within 5 yd
    Trip last = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 20.0f)});
    Check(Go(last, At(sevenYards, 2000), NodeAt).act == Act::Arrived, "the goal counts at 7 yd");
    Trip middle = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 20.0f),
                               MakeLeg(LegType::Walk, NODES[1], NODES[2], {1, 2}, 20.0f)});
    Decision const notYet = Go(middle, At(sevenYards, 2000), NodeAt);
    Check(notYet.act == Act::Walk && middle.legIdx == 0, "a waypoint before the goal does not count at 7 yd");
    // A path past a node: the waypoint after the current one counts too
    Trip skip = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[2], {0, 1, 2}, 30.0f),
                             MakeLeg(LegType::Walk, NODES[2], {0, 300.0f, 0.0f, 0.0f}, {2}, 20.0f)});
    Go(skip, At(NODES[2], 2000), NodeAt);
    Check(skip.legIdx == 1, "reaching the waypoint after the current one passes both");

    // Portal across maps: done on the exit's map; within one map: done near the exit
    Trip cross = StartedTrip({MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)});
    Check(Step(cross, At({0, 150.0f, 0.0f, 0.0f}, 2000)).act == Act::Walk, "portal: walk to its node first");
    Check(Step(cross, At(NODES[2], 2000)).act == Act::UseTrigger, "portal: trigger at its node");
    // On the way from the node to a trigger centre 8 yd further on: no turning back to the node
    Check(Step(cross, At({0, 208.0f, 0.0f, 0.0f}, 2500)).act == Act::UseTrigger,
          "portal: past its node the bot keeps heading for the trigger");
    Check(Step(cross, At({1, 1300.0f, 1300.0f, 0.0f}, 3000)).act == Act::Done,
          "portal: done anywhere on the exit's map");
    Trip inside = StartedTrip({MakeLeg(LegType::Portal, NODES[1], NODES[2], {1, 2}, 3.0f)});
    inside.triggered = true;
    Check(Step(inside, At({0, 230.0f, 0.0f, 0.0f}, 3000)).act == Act::Done,
          "portal within a map: done 30 yd from the exit");

    // Flight: done on landing within 30 yd; a landing elsewhere fails
    Leg const flight = MakeLeg(LegType::Flight, NODES[5], NODES[6], {5, 6}, 200.0f, FARE);
    Trip landed = StartedTrip({flight});
    landed.taxiActivated = true;
    Step(landed, At({1, 3000.0f, 3000.0f, 300.0f}, 2000, 0, true));
    Check(Step(landed, At({1, 5020.0f, 5000.0f, 0.0f}, 3000)).act == Act::Done,
          "flight: done on landing 20 yd from its end");
    Trip astray = StartedTrip({flight});
    astray.taxiActivated = true;
    Step(astray, At({1, 3000.0f, 3000.0f, 300.0f}, 2000, 0, true));
    Decision const elsewhere = Step(astray, At({1, 5100.0f, 5000.0f, 0.0f}, 3000));
    Check(elsewhere.act == Act::Fail && elsewhere.reason == FailReason::Landing, "flight: a landing 100 yd off fails");

    // The hearthstone leg: cast it where the bot stands, done within 40 yd of the bind (its map), the cast and a
    // cooldown wait are inside the timeout
    Point const bind{1, 1300.0f, 1300.0f, 0.0f};
    Trip hearth =
        StartedTrip({MakeLeg(LegType::Hearth, NODES[0], bind, {}, 10.0f + TravelRoute::HEARTH_WORTH_SECONDS)});
    Check(Step(hearth, At(NODES[0], 2000)).act == Act::UseHearth, "hearth: casts at the start");
    Check(Step(hearth, At({1, 1330.0f, 1300.0f, 0.0f}, 12000)).act == Act::Done,
          "hearth: done within 40 yd of the bind");
    Check(Step(hearth, At({1, 1345.0f, 1300.0f, 0.0f}, 12000)).reason == FailReason::WrongMap,
          "hearth: 45 yd away is not there; on the bind's map it is no start map either");
    Check(Step(hearth, At(NODES[0], 1000 + 40000)).act == Act::UseHearth, "hearth: 40 s are allowed");
    Decision const lateHearth = Step(hearth, At(NODES[0], 1000 + 40001));
    Check(lateHearth.act == Act::Fail && lateHearth.reason == FailReason::Timeout, "hearth: past 40 s fails");
    Trip cooling =
        StartedTrip({MakeLeg(LegType::Hearth, NODES[0], bind, {}, 130.0f + TravelRoute::HEARTH_WORTH_SECONDS)});
    Check(Step(cooling, At(NODES[0], 1000 + 150000)).act == Act::UseHearth,
          "hearth: a 2 minute cooldown wait is inside the timeout");
    Check(Step(cooling, At(NODES[0], 1000 + 160001)).reason == FailReason::Timeout,
          "hearth: the timeout is the leg's seconds plus 30 s");
    Trip hearthThenWalk =
        StartedTrip({MakeLeg(LegType::Hearth, NODES[0], bind, {}, 10.0f + TravelRoute::HEARTH_WORTH_SECONDS),
                     MakeLeg(LegType::Walk, bind, GOAL, {}, 50.0f)});
    Check(Go(hearthThenWalk, At(bind, 12000), NodeAt).act == Act::Walk && hearthThenWalk.legIdx == 1,
          "hearth: the walk after it starts on the bind's map");

    // PA117g: the class teleport leg: cast it where the bot stands, done within 40 yd of its landing, the cast and a
    // cooldown left inside the timeout (the leg's seconds plus 30 s); past it the teleport did not carry the bot and
    // the leg fails as a refused cast does
    Point const landing{1, 1300.0f, 1300.0f, 0.0f};
    Leg port = MakeLeg(LegType::Teleport, NODES[0], landing, {}, 10.0f);
    port.object = 18960;
    Trip teleport = StartedTrip({port});
    Check(Step(teleport, At(NODES[0], 2000)).act == Act::CastTeleport &&
              std::string(TravelLegs::ActWord(Act::CastTeleport)) == "teleport",
          "teleport: casts at the start");
    Check(Step(teleport, At({1, 1330.0f, 1300.0f, 0.0f}, 12000)).act == Act::Done,
          "teleport: done within 40 yd of its landing");
    Check(Step(teleport, At(NODES[0], 1000 + 40000)).act == Act::CastTeleport, "teleport: 40 s are allowed");
    Decision const lateTeleport = Step(teleport, At(NODES[0], 1000 + 40001));
    Check(lateTeleport.act == Act::Fail && lateTeleport.reason == FailReason::Teleport,
          "teleport: past 40 s the leg fails as a refused cast");
    Leg cooled = port;
    cooled.seconds = 70.0f;
    Trip coolingTeleport = StartedTrip({cooled});
    Check(Step(coolingTeleport, At(NODES[0], 1000 + 100000)).act == Act::CastTeleport &&
              Step(coolingTeleport, At(NODES[0], 1000 + 100001)).reason == FailReason::Teleport,
          "teleport: a cooldown left in the leg's seconds is inside the timeout");
    Trip teleportThenWalk = StartedTrip({port, MakeLeg(LegType::Walk, landing, GOAL, {}, 50.0f)});
    Check(Go(teleportThenWalk, At(landing, 12000), NodeAt).act == Act::Walk && teleportThenWalk.legIdx == 1,
          "teleport: the walk after it starts at its landing");

    // KD4a: a spell that opens a gate. No gate and ready: cast; under way: wait; the gate stands while the spell
    // cools: use it, not the cooldown's wait; the gate gone and the spell cooling: wait
    using TravelLegs::NextTeleportStep;
    using TravelLegs::TeleportStep;
    Check(NextTeleportStep(false, false, true) == TeleportStep::Cast, "gate: none, the spell ready: cast");
    Check(NextTeleportStep(true, false, false) == TeleportStep::Wait, "gate: the cast is waited for");
    Check(NextTeleportStep(true, true, true) == TeleportStep::Wait, "gate: no click during a cast");
    Check(NextTeleportStep(false, true, false) == TeleportStep::UseGate, "gate: used while the spell cools");
    Check(NextTeleportStep(false, true, true) == TeleportStep::UseGate, "gate: used before a second cast");
    Check(NextTeleportStep(false, false, false) == TeleportStep::Wait, "gate: none, the spell cooling: wait");

    // The refusal word: the first unmet need names it; all met, the core's check refused
    TravelLegs::TeleportState need;
    Check(std::string(TravelLegs::TeleportRefusalWord(need)) == "cast_failed",
          "teleport: all met is the core's refusal");
    need.mana = false;
    Check(std::string(TravelLegs::TeleportRefusalWord(need)) == "mana", "teleport: too little mana is a refusal");
    need.reagent = false;
    need.mana = true;
    Check(std::string(TravelLegs::TeleportRefusalWord(need)) == "reagent", "teleport: no rune is a refusal");
    need.mana = false;
    need.mounted = true;
    Check(std::string(TravelLegs::TeleportRefusalWord(need)) == "mounted", "teleport: a mount left is named first");
    need.inCombat = true;
    need.known = false;
    Check(std::string(TravelLegs::TeleportRefusalWord(need)) == "unknown", "teleport: an unknown spell before combat");

    // A route of no-op walks only has arrived
    Trip none = StartedTrip({MakeLeg(LegType::Walk, GOAL, GOAL, {}, 0.0f)});
    Check(Go(none, At(GOAL, 2000), NodeAt).act == Act::Arrived, "a route of no-ops has arrived");
}

void CheckWaypointsAndAnswers()
{
    std::vector<TravelLegs::Waypoint> const points =
        TravelLegs::Waypoints(MakeLeg(LegType::Walk, START, GOAL, {0, 1}, 50.0f), NodeAt);
    Check(points.size() == 4 && points[1].node == 0 && points[2].node == 1 && points[3].node == TravelLegs::NO_NODE,
          "waypoints: start, node 0, node 1, goal");
    std::vector<TravelLegs::Waypoint> const onNodes =
        TravelLegs::Waypoints(MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 20.0f), NodeAt);
    Check(onNodes.size() == 2 && onNodes[0].node == 0 && onNodes[1].node == 1, "waypoints: ends on nodes merge");

    TravelLegs::RouteWait wait{7, 0, 0xFFFFF000u, true};  // the clock wraps while waiting
    Check(TravelLegs::Judge(wait, 6, 0, 0xFFFFF100u) == TravelLegs::Verdict::Drop, "an older answer is dropped");
    Check(TravelLegs::Judge(wait, 7, 0, 0x00001000u) == TravelLegs::Verdict::Apply, "a young answer is applied");
    Check(TravelLegs::Judge(wait, 7, 0, 0x00007000u) == TravelLegs::Verdict::Apply,
          "an answer 33 s old is applied (it lives 60 s)");
    Check(TravelLegs::Judge(wait, 7, 1, 0x00001000u) == TravelLegs::Verdict::Refresh, "an answer for another map");
    Check(TravelLegs::Judge(wait, 7, 0, 0x0000F000u) == TravelLegs::Verdict::Refresh, "an answer older than 60 s");

    // Why the route is asked again (WT64f): the trip row no_answer's word, one per cause; each refreshed answer's word
    // names the cause Judge refused it for
    using TravelLegs::AskWhy;
    using TravelLegs::Verdict;
    using TravelLegs::WhyAskAgain;
    TravelLegs::RouteWait const asked{7, 0, 0x00001000u, true, Point{0, 0.0f, 0.0f, 0.0f}};
    Point const near{0, 5.0f, 0.0f, 0.0f};
    Point const otherMap{1, 5.0f, 0.0f, 0.0f};
    Point const moved{0, 15.0f, 0.0f, 0.0f};
    std::uint32_t const young = 0x00002000u;
    std::uint32_t const old = 0x00001000u + TravelRoute::ANSWER_KEEP_MS + 1;
    Check(WhyAskAgain(asked, std::nullopt, near, young) == AskWhy::Late, "no answer in time: late");
    Check(TravelLegs::Judge(asked, 6, near, young) == Verdict::Drop &&
              WhyAskAgain(asked, 6u, near, young) == AskWhy::Stale,
          "only an older request's answer: stale");
    Check(TravelLegs::Judge(asked, 7, otherMap, young) == Verdict::Refresh &&
              WhyAskAgain(asked, 7u, otherMap, young) == AskWhy::OtherMap,
          "an answer after a map change: other_map");
    Check(
        TravelLegs::Judge(asked, 7, near, old) == Verdict::Refresh && WhyAskAgain(asked, 7u, near, old) == AskWhy::Old,
        "an answer older than 60 s: old");
    Check(TravelLegs::Judge(asked, 7, moved, young) == Verdict::Refresh &&
              WhyAskAgain(asked, 7u, moved, young) == AskWhy::Moved,
          "an answer after the bot moved 15 yd from the ask: moved");
    Check(TravelLegs::Judge(asked, 7, near, young) == Verdict::Apply, "an answer 5 yd from the ask is applied");
    // G541: a move the trip did not order stops at the ask, so the answer finds the bot where it asked
    Check(TravelLegs::AskStopsMove(true, false, false) && !TravelLegs::AskStopsMove(false, false, false) &&
              !TravelLegs::AskStopsMove(true, true, false) && !TravelLegs::AskStopsMove(true, false, true),
          "an ask stops a moving bot's move unless it is the trip's own or carries it");
    Check(std::string(TravelLegs::AskWhyWord(AskWhy::Late)) == "late" &&
              std::string(TravelLegs::AskWhyWord(AskWhy::Stale)) == "stale" &&
              std::string(TravelLegs::AskWhyWord(AskWhy::OtherMap)) == "other_map" &&
              std::string(TravelLegs::AskWhyWord(AskWhy::Old)) == "old" &&
              std::string(TravelLegs::AskWhyWord(AskWhy::Moved)) == "moved",
          "the why words: late, stale, other_map, old, moved");
    Check(TravelLegs::NextDeadlineMs({}, 0x0000D000u, 0, &wait) >= 0 &&
              TravelLegs::NextDeadlineMs({}, 0x0000F000u, 0, &wait) < 0,
          "the wait expires after 60 s, when the service drops the answer");

    // A late or lost answer is asked again three times per trip; the fourth fails the leg (NoAnswer)
    Trip asking;
    for (int ask = 1; ask <= TravelLegs::MAX_RESUBMITS; ++ask)
        Check(TravelLegs::Resubmit(asking), "late answer " + std::to_string(ask) + " of 3 is asked again");
    Check(!TravelLegs::Resubmit(asking) && asking.replans == 0, "the fourth late answer fails the leg");
}

// PD13 (PD.5): after a start rescue the route is asked again only when the move put the bot on joined floor, once per
// trip. The case's checks as (passed, name), so that the mutant is seen to fail it
template <typename AskFn>
std::vector<std::pair<bool, char const*>> RescueAskCase(AskFn ask)
{
    using TravelLegs::RescueMove;
    Trip trip;
    bool const stood = ask(trip, RescueMove{false, true}) || ask(trip, RescueMove{true, false});
    bool const first = ask(trip, RescueMove{true, true});
    bool const second = ask(trip, RescueMove{true, true});
    return {{!stood, "rescue: no move onto joined floor, the trip ends as before"},
            {first, "rescue: moved and joined asks the route once more"},
            {!second && trip.replans == 0, "rescue: a second time the trip ends, and no replan is spent"}};
}

void CheckRescueAsk()
{
    for (auto const& [ok, name] : RescueAskCase(TravelLegs::AskAfterRescue))
        Check(ok, name);
    bool killed = false;
    for (auto const& [ok, name] :
         RescueAskCase([](Trip&, TravelLegs::RescueMove const& move) { return move.moved && move.joined; }))
        killed = killed || !ok;
    Check(killed, "mutant killed: asked again without bound");
}

void CheckResetAndDeadline()
{
    // A far teleport (the portal's worldport) keeps the trip on its leg (StatusEnd::KeepsStatus, status-end); the kept
    // portal leg is done on the exit's map at the next tick
    Trip portal = StartedTrip(FullRoute());
    portal.legIdx = 2;  // on the portal leg
    Check(Step(portal, At({1, 1000.0f, 1000.0f, 0.0f}, 3000)).act == Act::Done,
          "the kept portal leg is done on the exit's map");

    // The whole trip's bound: estimate x 3 + 10 min; before the first answer the slack alone
    Check(TravelLegs::TripDeadlineMs(0.0f) == 600000u, "trip deadline: 10 min before a route");
    Check(TravelLegs::TripDeadlineMs(1000.0f) == 3600000u, "trip deadline: a 1000 s route gets 60 min");
    Check(TravelLegs::TripDeadlineMs(1.0e9f) > 3000000000u, "trip deadline: no overflow on a huge estimate");
}

void CheckFlightFailureAndDeadline()
{
    // A flight that cannot be taken (no master, undiscovered path, the core refuses) replans and reports its first hop
    Trip trip = StartedTrip(FullRoute());
    trip.legIdx = 4;  // the flight leg, nodes 5 -> 6
    auto const hop = TravelLegs::FirstFlightHop(trip);
    Check(hop.first == 5 && hop.second == 6, "taxi: the reported edge is the flight's first hop 5 -> 6");
    Check(!TravelLegs::HasWalkTarget(trip, true), "a flight leg has no walk target");
    // A flight that a creature's talk starts (pathing-4 PF9) keeps a flight leg's steps; its failure refuses the way
    Check(TravelLegs::FailureOf(trip, NODES[6], NODES[5]).leg == FailedAttempts::Leg::Taxi,
          "taxi: a flight master's leg fails by its link");
    Leg talked = MakeLeg(LegType::Flight, NODES[5], NODES[6], {}, 200.0f);
    talked.talker = 11800;
    Trip talk = StartedTrip({talked});
    Check(
        Step(talk, At(NODES[4], 2000)).act == Act::Walk && Step(talk, At(NODES[5], 2000)).act == Act::TalkFlightMaster,
        "talk flight: a walk to the talker, then the talk");
    Check(TravelLegs::FailureOf(talk, NODES[6], NODES[5]).leg == FailedAttempts::Leg::TalkFlight,
          "talk flight: its failure is the way's");
    trip.legIdx = 1;
    Check(TravelLegs::FirstFlightHop(trip).first == TravelLegs::NO_NODE, "taxi: a walk leg has no flight hop");
    Check(TravelLegs::HasWalkTarget(trip, false) &&
              TravelLegs::OwnerOf(trip, false, {}) == TravelLegs::TravelOwner::Follower,
          "a walk leg is walked; the passenger code does not own it");
    Trip noLeg;
    Check(TravelLegs::HasWalkTarget(noLeg, true) && !TravelLegs::HasWalkTarget(noLeg, false),
          "past the last leg only an inn errand walks");
    Check(TravelLegs::AfterFailure(trip, FailReason::Taxi) == TravelLegs::Recovery::Replan && trip.replans == 1,
          "taxi: a failed taxi start asks for a new route");
    Check(std::string(TravelLegs::FailWord(FailReason::Taxi)) == "taxi", "taxi: its word");

    // The deadline: counted from the current route, never in the air
    std::uint32_t const bound = TravelLegs::TripDeadlineMs(1000.0f);
    Check(!TravelLegs::PastDeadline(bound, 1000.0f), "deadline: not past at the bound");
    Check(TravelLegs::PastDeadline(bound + 1, 1000.0f), "deadline: past one ms after the bound");
    Check(!TravelLegs::PastDeadline(bound + 1, 2000.0f), "deadline: a replan's longer estimate moves the bound");
    Check(TravelLegs::PastDeadline(TravelLegs::TRIP_SLACK_MS + 1, 0.0f), "deadline: zero estimate keeps the slack");
}

// A static portal (WT55d), the portal object a player clicks: walk to its node, use the object there, wait for its
// teleport; done on the exit's map or at the exit within one map (PortalArrived), Fail(no_arrival) after the portal's
// 20 s
void CheckStaticPortal()
{
    Leg const leg = MakeLeg(LegType::StaticPortal, NODES[2], NODES[3], {2, 3}, 3.0f);
    Check(!TravelLegs::IsNoOp(leg) && TravelLegs::LegTimeoutMs(leg) == TravelLegs::PORTAL_TIMEOUT_MS,
          "static portal: no no-op, the portal's timeout");
    Check(std::string(TravelLegs::ActWord(Act::UseObject)) == "use", "static portal: the act's word");
    Trip cross = StartedTrip({leg});
    Check(Step(cross, At({0, 150.0f, 0.0f, 0.0f}, 2000)).act == Act::Walk, "static portal: walk to its node first");
    Decision const use = Step(cross, At(NODES[2], 2000));
    Check(use.act == Act::UseObject && use.target.x == NODES[2].x, "static portal: use the object at its node");
    Check(Step(cross, At({0, 208.0f, 0.0f, 0.0f}, 2500)).act == Act::UseObject,
          "static portal: past its node the bot keeps heading for the object");
    auto const edge = TravelLegs::StuckEdge(cross);
    Check(edge.first == 2 && edge.second == 3, "static portal: its edge is node 2 -> node 3");
    cross.triggered = true;
    Check(Step(cross, At(NODES[2], 3000)).act == Act::Wait, "static portal: waits once used");
    Check(Step(cross, At({1, 1300.0f, 1300.0f, 0.0f}, 4000)).act == Act::Done,
          "static portal: done anywhere on the exit's map");
    Trip inside = StartedTrip({MakeLeg(LegType::StaticPortal, NODES[1], NODES[2], {1, 2}, 3.0f)});
    inside.triggered = true;
    Check(Step(inside, At(NODES[1], 3000)).act == Act::Wait, "static portal within a map: not done at its own node");
    Check(Step(inside, At({0, 230.0f, 0.0f, 0.0f}, 3000)).act == Act::Done,
          "static portal within a map: done 30 yd from the exit, 100 yd from the departure");
    Check(Step(inside, At({0, 145.0f, 0.0f, 0.0f}, 3000)).act == Act::Wait,
          "static portal within a map: not done 55 yd from the exit, past half its 100 yd");
    Trip unused = StartedTrip({MakeLeg(LegType::StaticPortal, NODES[1], NODES[2], {1, 2}, 3.0f)});
    Check(Step(unused, At(NODES[2], 3000)).act != Act::Done,
          "static portal within a map: not done at the exit before the portal was used");
    Trip stuck = StartedTrip({leg}, 0);
    stuck.triggered = true;
    Decision const late = Step(stuck, At(NODES[2], 21000));
    Check(late.act == Act::Fail && late.reason == FailReason::NoArrival, "static portal: Fail(no_arrival) after 20 s");
    Check(std::string(TravelLegs::LegFailedSource(FailReason::NoArrival)) == "leg_failed:no_arrival" &&
              std::string(TravelLegs::AbortSource(FailReason::NoArrival)) == "abort:no_arrival",
          "static portal: its failure's own words");

    // Two stops that differ only in height (PA164: the orbs of map 530's nodes 2652 and 2649, 49.6 yd apart, 49.3 of
    // it in z): the leg is done at its arrival only, never at its departure nor on the other level at its x and y
    Point const lower{530, -594.0f, 4079.0f, 94.0f};
    Point const upper{530, -589.0f, 4079.0f, 143.3f};
    Leg const up = MakeLeg(LegType::StaticPortal, lower, upper, {}, 3.0f);
    Trip climb = StartedTrip({up});
    Check(Step(climb, At(lower, 2000)).act == Act::UseObject, "two levels: at the departure not done, the orb used");
    climb.triggered = true;
    Check(Step(climb, At({530, -594.2f, 4079.5f, 94.5f}, 3000)).act == Act::Wait,
          "two levels: used, still at the departure: not done");
    Check(Step(climb, At({530, -589.0f, 4079.0f, 94.5f}, 3000)).act == Act::Wait,
          "two levels: on the other level at the arrival's x and y: not done");
    Check(Step(climb, At({530, -589.6f, 4079.4f, 143.4f}, 4000)).act == Act::Done, "two levels: at the arrival: done");
    Trip late2 = StartedTrip({up}, 0);
    late2.triggered = true;
    Decision const over = Step(late2, At(lower, 20001));
    Check(over.act == Act::Fail && over.reason == FailReason::NoArrival,
          "two levels: the time over at the departure: Fail(no_arrival)");
    Trip down = StartedTrip({MakeLeg(LegType::StaticPortal, upper, lower, {}, 3.0f)});
    Check(Step(down, At(lower, 2000)).act != Act::Done, "two levels: at the arrival before the orb was used: not done");
    Check(Step(down, At(upper, 2000)).act == Act::UseObject, "two levels: down, at the upper stop the orb is used");
    down.triggered = true;
    Check(Step(down, At(lower, 3000)).act == Act::Done, "two levels: down, done at the lower stop");

    // A portal that lands off its node within one map (PA164: Shattrath's to the island lands 26 yd from its node)
    // is done there, and the island's orb after it (its two nodes 16.6 yd apart) is not: the bot walks to the orb
    Point const shattrath{530, -1842.1f, 5497.2f, -12.4f};
    Point const orbUp{530, 12789.5f, -6888.6f, 31.6f};
    Point const orbDown{530, 12780.9f, -6877.5f, 22.8f};
    Point const landing{530, 12804.0f, -6908.0f, 41.1f};
    Trip island = StartedTrip({MakeLeg(LegType::StaticPortal, shattrath, orbUp, {}, 3.0f),
                               MakeLeg(LegType::StaticPortal, orbUp, orbDown, {}, 3.0f)});
    island.triggered = true;
    Decision const landed = Go(island, At(landing, 3000), NodeAt);
    Check(island.legIdx == 1 && landed.act == Act::Walk && landed.target.x == orbUp.x,
          "island: the portal done 26 yd off its node, the orb leg walks to the orb");
    Check(Step(island, At(orbUp, 4000)).act == Act::UseObject, "island: at the upper orb not done, the orb used");
    island.triggered = true;
    Check(Step(island, At({530, 12781.0f, -6878.0f, 31.6f}, 4500)).act == Act::Wait,
          "island: on the upper level above the lower orb: not done");
    Check(Step(island, At({530, 12784.5f, -6882.5f, 23.4f}, 5000)).act == Act::Done,
          "island: at the orb's landing, 6.2 yd off the lower node: done");
    Trip wrong = StartedTrip({leg});
    Decision const away = Step(wrong, At({530, 0.0f, 0.0f, 0.0f}, 2000));
    Check(away.act == Act::Fail && away.reason == FailReason::WrongMap, "static portal: Fail(wrong_map) elsewhere");
    // Through and on: the far side's walk follows
    Trip through = StartedTrip({leg, MakeLeg(LegType::Walk, NODES[3], NODES[4], {3, 4}, 15.0f)});
    through.triggered = true;
    Decision const after = Go(through, At(NODES[3], 3000), NodeAt);
    Check(through.legIdx == 1 && after.act == Act::Walk, "static portal: the walk on the far side follows");
}

void CheckEventSources()
{
    bool legs = true;
    for (LegType const type : {LegType::Walk, LegType::Portal, LegType::Flight, LegType::Transport, LegType::Hearth,
                               LegType::Fly, LegType::StaticPortal})
        legs = legs && std::string(TravelLegs::LegDoneSource(type)) ==
                           std::string("leg_done:") + TravelRoute::LegTypeWord(type);
    Check(legs, "events: leg_done:<leg type> for every leg type");
    bool reasons = true;
    for (int r = 0; r <= static_cast<int>(FailReason::NoWater); ++r)
    {
        FailReason const reason = static_cast<FailReason>(r);
        std::string const word = TravelLegs::FailWord(reason);
        reasons = reasons && word != "?" && TravelLegs::LegFailedSource(reason) == "leg_failed:" + word &&
                  TravelLegs::AbortSource(reason) == "abort:" + word;
    }
    Check(reasons, "events: leg_failed:<reason> and abort:<reason> for every reason");
    // The trip's outcome of a failed leg (RpgStatus::End), one line per reason
    using StatusEnd::Outcome;
    std::pair<FailReason, Outcome> const outcomes[] = {
        {FailReason::None, Outcome::Abandoned},
        {FailReason::Timeout, Outcome::TimedOut},
        {FailReason::WrongMap, Outcome::Abandoned},
        {FailReason::Stuck, Outcome::Stuck},
        {FailReason::Portal, Outcome::Abandoned},
        {FailReason::Fare, Outcome::Abandoned},
        {FailReason::Landing, Outcome::Abandoned},
        {FailReason::Unsupported, Outcome::Abandoned},
        {FailReason::NoAnswer, Outcome::Abandoned},
        {FailReason::NoRoute, Outcome::Abandoned},
        {FailReason::Taxi, Outcome::Abandoned},
        {FailReason::Hearth, Outcome::Abandoned},
        {FailReason::OffMesh, Outcome::Stuck},
        {FailReason::Death, Outcome::Abandoned},
        {FailReason::TransportLost, Outcome::Abandoned},
        {FailReason::NoExit, Outcome::Abandoned},
        {FailReason::Takeoff, Outcome::Abandoned},
        {FailReason::NoPath, Outcome::Abandoned},
        {FailReason::NoWalk, Outcome::Abandoned},
        {FailReason::NoCrossing, Outcome::Abandoned},
        {FailReason::CrossingFailed, Outcome::Abandoned},
        {FailReason::Teleport, Outcome::Abandoned},
        {FailReason::Moved, Outcome::Abandoned},
        {FailReason::NoArrival, Outcome::Abandoned},
        {FailReason::WayBlocked, Outcome::Danger},
        {FailReason::PortalRefused, Outcome::Abandoned},
        {FailReason::DiveBlocked, Outcome::Abandoned},
        {FailReason::DiveDeep, Outcome::Abandoned},
        {FailReason::NoWater, Outcome::Abandoned},
    };
    static_assert(sizeof(outcomes) / sizeof(outcomes[0]) == static_cast<std::size_t>(FailReason::NoWater) + 1,
                  "every fail reason has its outcome line");
    for (auto const& [reason, outcome] : outcomes)
        Check(TravelLegs::FailOutcome(reason) == outcome, std::string("outcome: ") + TravelLegs::FailWord(reason) +
                                                              " ends the trip as " + StatusEnd::Word(outcome));
    Check(std::string(TravelLegs::LegFailedSource(FailReason::OffMesh)) == "leg_failed:off_mesh" &&
              std::string(TravelLegs::AbortSource(FailReason::OffMesh)) == "abort:off_mesh",
          "events: off_mesh words");
    Check(std::string(TravelLegs::LegFailedSource(FailReason::Death)) == "leg_failed:death" &&
              std::string(TravelLegs::AbortSource(FailReason::Death)) == "abort:death",
          "events: death words");
}

// AV5a: after a blocked way, a search without a route ends the trip as blocked
void CheckWayBlockedEnd()
{
    Trip trip = StartedTrip(FullRoute());
    Check(TravelLegs::EndsAs(trip, FailReason::NoRoute) == FailReason::NoRoute, "way blocked: none yet, no_route");
    Check(TravelLegs::AfterFailure(trip, FailReason::WayBlocked) == TravelLegs::Recovery::Replan && trip.wayBlocked,
          "way blocked: the trip remembers it and replans");
    Check(TravelLegs::AfterFailure(trip, FailReason::NoRoute) == TravelLegs::Recovery::Abort &&
              TravelLegs::EndsAs(trip, FailReason::NoRoute) == FailReason::WayBlocked &&
              TravelLegs::EndsAs(trip, FailReason::Death) == FailReason::Death,
          "way blocked: no other way ends the trip way_blocked, another end keeps its own word");
}

// Deaths (PlayerbotAI's engine changes, NoteLife): the second on a leg fails it as death and the next route leaves its
// edge out; the third on the trip ends it. A leg's combat seconds and mount word
void CheckDeathsAndRecord()
{
    using TravelLegs::Life;
    using TravelLegs::Recovery;
    Trip trip = StartedTrip(FullRoute());
    Check(Go(trip, At(NODES[1], 2000), NodeAt).act == Act::Walk && trip.next == 2, "deaths: the walk heads for node 2");
    TravelLegs::NoteLife(trip, Life::Combat, 3000);
    TravelLegs::NoteLife(trip, Life::Calm, 8000);
    TravelLegs::NoteLife(trip, Life::Combat, 10000);
    Check(TravelLegs::CombatSeconds(trip.record, 12000) == 7.0f, "record: 5 s of ended and 2 s of running combat");
    TravelLegs::NoteLife(trip, Life::Dead, 13000);
    Check(trip.record.combatSinceMs == 0 && trip.record.combatMs == 8000 && trip.record.deaths == 1 && trip.deaths == 1,
          "record: a death ends the combat stretch and counts once");
    Check(!TravelLegs::DiedTooOften(trip), "deaths: one death on the leg goes on");
    TravelLegs::NoteLife(trip, Life::Calm, 60000);  // revived
    TravelLegs::NoteLife(trip, Life::Dead, 70000);
    Check(TravelLegs::DiedTooOften(trip), "deaths: the second death on the leg fails it");
    FailedAttempts::Record deathRecord;
    Check(Failed(deathRecord, trip, FailReason::Death) == Recovery::Replan && Refused(deathRecord).links.size() == 1 &&
              Refused(deathRecord).AvoidsEdge(1, 2) && trip.record.deaths == 0 && trip.deaths == 2 && trip.replans == 1,
          "deaths: a replan that leaves the link 1 -> 2 out");
    Check(!TravelLegs::DiedTooOften(trip), "deaths: the failed leg's count ends with it");
    trip.legs = FullRoute();
    TravelLegs::StartLeg(trip, 0, 80000, NodeAt);
    TravelLegs::NoteLife(trip, Life::Dead, 90000);
    Check(trip.record.deaths == 1 && trip.deaths == 3 && TravelLegs::DiedTooOften(trip),
          "deaths: the third on the trip fails the leg");
    Check(TravelLegs::AfterFailure(trip, FailReason::Death) == Recovery::Abort, "deaths: the third ends the trip");

    Trip waiting;
    TravelLegs::NoteLife(waiting, Life::Dead, 1000);
    Check(waiting.deaths == 1 && waiting.record.deaths == 0, "deaths: between routes only the trip counts");
    Trip fromStart = StartedTrip({MakeLeg(LegType::Walk, START, NODES[1], {0, 1}, 20.0f)});
    FailedAttempts::Record startRecord;
    Check(Failed(startRecord, fromStart, FailReason::Death) == Recovery::Replan && Refused(startRecord).links.empty() &&
              Refused(startRecord).AvoidsWalk(START, NODES[0]),
          "deaths: on the hop from the bot's start the walk to node 0 is left out of the next route");

    Trip riding = StartedTrip(FullRoute());
    Check(std::string(TravelLegs::MountWord(riding.record)) == "foot", "record: no tick: foot");
    TravelLegs::NoteTick(riding, true);
    TravelLegs::NoteTick(riding, true);
    Check(std::string(TravelLegs::MountWord(riding.record)) == "mounted", "record: mounted on every tick");
    TravelLegs::NoteTick(riding, false);
    Check(std::string(TravelLegs::MountWord(riding.record)) == "part", "record: mounted on some ticks: part");
    TravelLegs::NoteLife(riding, Life::Combat, 5000);
    TravelLegs::StartLeg(riding, 1, 6000, NodeAt);
    Check(riding.record.ticks == 0 && riding.record.combatSinceMs == 6000 &&
              TravelLegs::CombatSeconds(riding.record, 7000) == 1.0f,
          "record: a new leg starts anew, a running combat counts from the leg change");
}

// A fly leg on map 1: takeoff at z 10, flight points at 80, 80, 90, landing at z 12 600 yd on; 40 s, clearance 30 yd
Leg FlyLeg()
{
    Leg leg = MakeLeg(LegType::Fly, {1, 0.0f, 0.0f, 10.0f}, {1, 600.0f, 0.0f, 12.0f}, {}, 40.0f);
    leg.flightPoints = {{1, 0.0f, 0.0f, 10.0f},
                        {1, 100.0f, 0.0f, 80.0f},
                        {1, 300.0f, 0.0f, 80.0f},
                        {1, 500.0f, 0.0f, 90.0f},
                        {1, 600.0f, 0.0f, 12.0f}};
    leg.flightClearance = 30.0f;
    return leg;
}

Observation Flying(Point bot, std::uint32_t nowMs, bool mounted, bool flying)
{
    Observation seen = At(bot, nowMs);
    seen.flyingMount = mounted;
    seen.flying = flying;
    return seen;
}

// Questing-classic QC6: the yards ahead on a trip follow its waypoints and legs, whatever the straight line says
void CheckYardsAhead()
{
    Trip trip = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[2], {0, 1, 2}, 30.0f)});
    float const whole = TravelRoute::Distance(NODES[0], NODES[1]) + TravelRoute::Distance(NODES[1], NODES[2]);
    Check(std::abs(TravelLegs::YardsAhead(trip, NODES[0], 100000.0f) - whole) < 0.1f,
          "yards ahead: the walk's waypoints, one after the other");
    Check(TravelLegs::YardsAhead(trip, NODES[0], 1.0f) > 1.0f, "yards ahead: more than the limit asked for");
    trip.next = 2;
    Check(std::abs(TravelLegs::YardsAhead(trip, NODES[2], 100000.0f)) < 0.1f, "yards ahead: none at the last waypoint");

    Trip legs = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 30.0f),
                             MakeLeg(LegType::Walk, NODES[1], NODES[2], {1, 2}, 30.0f)});
    Check(std::abs(TravelLegs::YardsAhead(legs, NODES[0], 100000.0f) - whole) < 0.1f,
          "yards ahead: the legs after the current one count");
    Check(TravelLegs::YardsAhead(Trip{}, NODES[0], 100.0f) == 0.0f, "yards ahead: no route yet, none known");
}

// A fly leg's tries under the one mount owner (WT44): MountToFly's dispatch (MountRules::Policy for Kind::Flying, then
// TravelLegs::TakeFlyTry, the same call MountToFly makes) against StepLeg's takeoff rule
void CheckFlyLegMountOwner()
{
    using MountRules::FlyTry;
    Leg const leg = FlyLeg();
    Point const takeoff = leg.from;
    auto const tryOnce = [](Trip& trip, MountRules::Facts const& facts, bool settled, std::uint32_t nowMs)
    { return TravelLegs::TakeFlyTry(trip, MountRules::Policy(facts, MountRules::Kind::Flying), settled, nowMs); };

    MountRules::Facts noMount;
    noMount.noMount = true;
    Trip test = StartedTrip({leg}, 0);
    bool refused = true;
    for (std::uint32_t const at : {1000u, 6000u, 11000u})
        refused = refused && Step(test, Flying(takeoff, at, false, false)).act == Act::Mount &&
                  tryOnce(test, noMount, true, at) == FlyTry::Refused;
    Decision const stopped = Step(test, Flying(takeoff, 16000, false, false));
    Check(refused && test.mountTries == 3 && stopped.act == Act::Fail && stopped.reason == FailReason::Takeoff &&
              std::string(test.mountWhy) == "nomount",
          "fly owner: nomount refuses every try: the leg fails as takeoff with the word nomount");

    MountRules::Facts onFoot;
    onFoot.onFoot = true;
    Trip foot = StartedTrip({leg}, 0);
    Check(tryOnce(foot, onFoot, true, 1000) == FlyTry::Refused && foot.mountTries == 1 &&
              std::string(foot.mountWhy) == "on_foot",
          "fly owner: the on-foot rule refuses a counted try with its word");

    MountRules::Facts lootNear;
    lootNear.lootNear = true;
    Trip loot = StartedTrip({leg}, 0);
    bool held = true;
    for (std::uint32_t at = 1000; at <= 140000; at += 1000)
        held = held && Step(loot, Flying(takeoff, at, false, false)).act == Act::Mount &&
               tryOnce(loot, lootNear, true, at) == FlyTry::Wait;
    Decision const late = Step(loot, Flying(takeoff, 141000, false, false));
    Check(held && loot.mountTries == 0 && late.act == Act::Fail && late.reason == FailReason::Timeout,
          "fly owner: a corpse in reach holds the try uncounted; the leg's timeout (140 s) ends the hold");

    Trip settle = StartedTrip({leg}, 0);
    Check(tryOnce(settle, MountRules::Facts{}, false, 1000) == FlyTry::Settle && settle.mountTries == 0 &&
              tryOnce(settle, MountRules::Facts{}, true, 2000) == FlyTry::Cast && settle.mountTries == 1 &&
              *settle.mountWhy == 0,
          "fly owner: a moving or sitting bot settles first (uncounted), then a free bot casts (a real try)");
}

// A mount cast that fails is noticed (consolidation 3 CN8e): the next mount is asked, and after a try without a cast
// the next one waits
void CheckMountTries()
{
    using namespace MountRules;
    std::vector<std::size_t> asked;
    auto const refuse = [&asked](std::initializer_list<std::size_t> refused)
    {
        asked.clear();
        return [&asked, bad = std::vector<std::size_t>(refused)](std::size_t at)
        {
            asked.push_back(at);
            return std::find(bad.begin(), bad.end(), at) == bad.end();
        };
    };
    Check(CastInTurn(3, 1, refuse({1})) == 2 && asked == std::vector<std::size_t>{1, 2},
          "mount: a refused preferred mount asks the next one");
    Check(CastInTurn(3, 2, refuse({2})) == 0 && asked == std::vector<std::size_t>{2, 0},
          "mount: the turn goes on at the first after the last");
    Check(CastInTurn(3, 1, refuse({0, 1, 2})) == 3 && asked.size() == 3, "mount: each is asked once, then none");
    Check(CastInTurn(0, 0, refuse({})) == 0 && asked.empty(), "mount: no mount, no try");

    Check(RetryDue(0, 5), "mount: the first try is due");
    Check(!RetryDue(1000, 1000 + RETRY_MS - 1) && RetryDue(1000, 1000 + RETRY_MS),
          "mount: a second try within 30 s of a failure is refused");
    Check(RetryDue(0xFFFFFF00u, RETRY_MS), "mount: the wait holds over the clock's wrap");
    Check(MountRules::Failed(TryFacts{}), "mount: a standing bot whose casts all fail waits");
    TryFacts sits;
    sits.stands = false;
    TryFacts cools;
    cools.cooling = true;
    TryFacts rides;
    rides.rides = true;
    Check(!MountRules::Failed(sits) && !MountRules::Failed(cools) && !MountRules::Failed(rides),
          "mount: a try from a seat, in the global cooldown or on the move is asked again at once");
    Check(HoldMs(0) == 0 && HoldMs(1500) == 2000 && HoldMs(60000) == HOLD_MAX_MS,
          "mount: the bot's moves wait for the cast and a margin, never long, not for an instant form");
}

// An indoor landing (WU11b, Golyn at Garadar's inn): checked once near the end, the landing moves to the outdoor
// point nearest to it back along the flight, the descent point before it, and a walk leg in to the planned end follows
void CheckLanding()
{
    Trip trip = StartedTrip({FlyLeg()}, 0);
    Check(!TravelLegs::NeedsLandingCheck(trip, {1, 590.0f, 0.0f, 90.0f}), "landing: checked before the descent");
    trip.next = 5;  // heading for the descent point
    trip.seenInFlight = true;
    Check(!TravelLegs::NeedsLandingCheck(trip, {1, 300.0f, 0.0f, 90.0f}), "landing: checked 300 yd out");
    Check(TravelLegs::NeedsLandingCheck(trip, {1, 500.0f, 0.0f, 90.0f}), "landing: not checked on the descent");
    std::vector<Point> const line = TravelLegs::LandingLine(trip);
    Check(line.size() == 16 && line.back().x == 600.0f && std::fabs(line.front().x - 540.0f) < 0.01f &&
              line[1].x > line[0].x && line.front().z == 12.0f,
          "landing: the line does not run from 60 yd back to the landing, 4 yd apart, at its height");
    auto const house = [](Point const& at) { return at.x < 590.0f; };  // indoors within 10 yd of the landing
    auto const joinedAll = [](Point const&) { return true; };
    std::size_t const index = TravelLegs::LandingIndex(line, house, joinedAll).value_or(line.size());
    Check(index + 1 < line.size() && std::fabs(line[index].x - 588.0f) < 0.01f,
          "landing: indoors, not the outdoor point nearest to the landing");
    Check(TravelLegs::LandingIndex(
              line, [](Point const&) { return true; }, joinedAll) == line.size() - 1 &&
              !TravelLegs::LandingIndex(
                   line, [](Point const&) { return false; }, joinedAll)
                   .has_value(),
          "landing: open, not the planned landing; no open point (PA73), a landing on the line");

    Trip kept = trip;
    Check(!TravelLegs::MoveLanding(kept, kept.waypoints.back().at) && kept.landingChecked && kept.legs.size() == 1 &&
              !TravelLegs::NeedsLandingCheck(kept, {1, 595.0f, 0.0f, 20.0f}),
          "landing: the planned landing changed the leg or is checked again");
    Point const outside{1, line[index].x, 0.0f, 11.0f};
    Check(TravelLegs::MoveLanding(trip, outside) && trip.legs.size() == 2 && trip.legs[0].to.x == outside.x &&
              trip.legs[0].flightPoints.back().x == outside.x && trip.waypoints.back().at.x == outside.x &&
              std::fabs(trip.waypoints[5].at.x - (outside.x - 30.0f)) < 0.01f && trip.waypoints[5].at.z == 90.0f &&
              trip.legs[1].type == LegType::Walk && trip.legs[1].from.x == outside.x && trip.legs[1].to.x == 600.0f,
          "landing: not moved 12 yd back with the descent before it and a walk in");
    Decision const in = Go(trip, Flying({1, outside.x + 1.0f, 0.0f, 11.0f}, 30000, true, false), NodeAt);
    Check(trip.legIdx == 1 && in.act == Act::Walk && in.target.x == 600.0f,
          "landing: down at the moved landing, the bot does not walk in");
}

// PA56 item 5 (PA57, G356 and G357): a placement lands on joined floor. H1 and H2: a line of 8 points back from
// Bouldercrag's inn landing (8430, -352, 907), the landing last; outdoors at index 6 (the sealed pocket) and index 1.
// H1: index 1 joined, the pocket not: the joined point. H2: none joined: no landing (the leg fails `landing` before
// its descent), the planned one not kept. The case's checks as (passed, name), so that each mutant is seen to fail it
using LandingPredicate = std::function<bool(Point const&)>;
using LandingRule = std::optional<std::size_t> (*)(std::vector<Point> const&, LandingPredicate const&,
                                                   LandingPredicate const&);

Point const INN_LANDING{571, 8430.0f, -352.0f, 907.0f};

std::vector<Point> InnLandingLine()
{
    std::vector<Point> line;
    for (std::size_t k = 0; k < 8; ++k)
    {
        float const back = 4.0f * static_cast<float>(7 - k);  // towards the pocket, north-west
        line.push_back({571, INN_LANDING.x - 0.433f * back, INN_LANDING.y + 0.901f * back, INN_LANDING.z});
    }
    return line;
}

// The line's points with the given indices
LandingPredicate LinePoints(std::vector<Point> const& line, std::vector<std::size_t> const& indices)
{
    return [line, indices](Point const& point)
    {
        for (std::size_t const k : indices)
            if (std::fabs(point.x - line[k].x) < 0.01f && std::fabs(point.y - line[k].y) < 0.01f)
                return true;
        return false;
    };
}

std::vector<std::pair<bool, std::string>> JoinedLandingCase(LandingRule rule)
{
    std::vector<std::pair<bool, std::string>> checks;
    std::vector<Point> const line = InnLandingLine();
    LandingPredicate const outdoors = LinePoints(line, {1, 6});
    LandingPredicate const none = LinePoints(line, {});
    checks.emplace_back(rule(line, outdoors, LinePoints(line, {1})) == std::optional<std::size_t>(1),
                        "H1 joined landing: the joined point (index 1), not the pocket (index 6)");
    checks.emplace_back(!rule(line, outdoors, none).has_value(),
                        "H2 none joined: no landing, not the planned indoor one");
    checks.emplace_back(!rule(line, none, none).has_value(),
                        "H4 no open-sky point within 60 yd (PA73, G418): no landing on the line, not the planned one");
    checks.emplace_back(rule(line, LinePoints(line, {6, 7}), none) == std::optional<std::size_t>(7),
                        "the landing outdoors: the planned landing, joined not asked");
    return checks;
}

std::optional<std::size_t> RealLandingIndex(std::vector<Point> const& line, LandingPredicate const& outdoors,
                                            LandingPredicate const& joined)
{
    return TravelLegs::LandingIndex(line, outdoors, joined);
}

// H3: the fly leg's end test. Leg end (8429.8, -351.9, 907.0), the bot down after the takeoff at the inn's ceiling
// (8426.5, -348.6, 930.4): not landed; on the floor (8428.0, -350.0, 907.5) or 20 yd across near the end's height:
// landed
using LandedRule = bool (*)(Point const&, Point const&);

Point const INN_END{571, 8429.8f, -351.9f, 907.0f};
Point const INN_CEILING{571, 8426.5f, -348.6f, 930.4f};
Point const INN_FLOOR{571, 8428.0f, -350.0f, 907.5f};

std::vector<std::pair<bool, std::string>> LandedCase(LandedRule landed)
{
    std::vector<std::pair<bool, std::string>> checks;
    checks.emplace_back(!landed(INN_CEILING, INN_END),
                        "H3 end test: 23.4 yd above the end under the ceiling is not landed");
    checks.emplace_back(landed(INN_FLOOR, INN_END), "H3 end test: on the floor at the end is landed");
    checks.emplace_back(landed({571, 8449.8f, -351.9f, 909.0f}, INN_END),
                        "end test: 20 yd across, 2 yd up (a slope beside the end) is landed");
    checks.emplace_back(!landed({1, INN_END.x, INN_END.y, INN_END.z}, INN_END), "end test: another map is not landed");
    return checks;
}

bool SphereLanded(Point const& bot, Point const& end)
{
    return bot.mapId == end.mapId && TravelRoute::Distance(bot, end) <= TravelLegs::LANDING_YARDS;
}

std::optional<std::size_t> OutdoorsOnly(std::vector<Point> const& line, LandingPredicate const& outdoors,
                                        LandingPredicate const&)
{
    return TravelLegs::LandingIndex(line, outdoors, [](Point const&) { return true; });
}

std::optional<std::size_t> KeepPlanned(std::vector<Point> const& line, LandingPredicate const& outdoors,
                                       LandingPredicate const& joined)
{
    std::optional<std::size_t> const index = TravelLegs::LandingIndex(line, outdoors, joined);
    return index ? index : std::optional<std::size_t>(line.size() - 1);
}

// PA73 (G418): today's rule before PA73, a line without any open-sky point keeps the planned landing under the roof
std::optional<std::size_t> NoSkyKeepsPlanned(std::vector<Point> const& line, LandingPredicate const& outdoors,
                                             LandingPredicate const& joined)
{
    std::optional<std::size_t> const index = TravelLegs::LandingIndex(line, outdoors, joined);
    bool const anyOpen = std::any_of(line.begin(), line.end(), [&outdoors](Point const& at) { return outdoors(at); });
    return index || anyOpen ? index : std::optional<std::size_t>(line.size() - 1);
}

// PA73 (G418): a landing under rock or ice. OpenSky reads the terrain and the cover over a floor. H4 a cave landing
// whose line has no open point lands at the nearest open graph node a walk joins to the end, with the walk in, or is
// refused before its descent; the nodes are asked only then. A fly leg of two waypoints is checked too
LandingPredicate PointsAt(std::vector<Point> const& points)
{
    return [points](Point const& point)
    {
        return std::any_of(points.begin(), points.end(), [&point](Point const& at)
                           { return std::fabs(point.x - at.x) < 0.01f && std::fabs(point.y - at.y) < 0.01f; });
    };
}

void CheckSkyLanding()
{
    Check(!TravelLegs::OpenSky(969.7f, 1173.0f, 969.7f), "open sky: a cave floor under a hill's terrain is open");
    Check(!TravelLegs::OpenSky(1147.5f, 1120.0f, 1160.7f), "open sky: a cave floor under its ice ceiling is open");
    Check(TravelLegs::OpenSky(100.0f, 98.0f, 100.0f) && TravelLegs::OpenSky(100.0f, 102.5f, 102.5f),
          "open sky: a floor with nothing over it (or a step under 3 yd) is covered");
    Check(!TravelLegs::OpenSky(TravelLegs::FLY_NO_GROUND, -60000.0f, -60000.0f), "open sky: no floor found is open");

    Point const cave{571, 7620.4f, -1609.4f, 969.7f};
    Point const mouth{571, 7313.96f, -1611.88f, 944.6f};
    Point const sealed{571, 7600.0f, -1500.0f, 1100.0f};  // nearer the end, open, the walk does not join it
    Leg leg = MakeLeg(LegType::Fly, {571, 8038.0f, -2645.0f, 1150.0f}, cave, {}, 60.0f);
    leg.flightPoints = {{571, 8038.0f, -2645.0f, 1150.0f}, {571, 7800.0f, -2000.0f, 1250.0f}, cave};
    LandingPredicate const open = PointsAt({sealed, mouth});
    LandingPredicate const none = PointsAt({});
    std::uint32_t asked = 0;
    auto const nodes = [&asked, sealed, mouth]()
    {
        ++asked;
        return std::vector<Point>{sealed, mouth};
    };

    Trip trip = StartedTrip({leg}, 0);
    std::vector<Point> const line = TravelLegs::LandingLine(trip);
    std::size_t const count = trip.waypoints.size();
    bool const node =
        TravelLegs::ChooseLanding(trip, line, nodes, open, PointsAt({mouth})) == TravelLegs::LandingCheck::Node;
    Point const descent = trip.waypoints[count - 2].at;
    Check(node && asked == 1 && trip.landingChecked && trip.legs.size() == 2 && trip.legs[0].to.x == mouth.x &&
              trip.waypoints.back().at.x == mouth.x &&
              std::hypot(descent.x - mouth.x, descent.y - mouth.y) <= TravelLegs::FLY_CLIMB_YARDS + 0.01f &&
              descent.z == trip.waypoints[count - 3].at.z && trip.legs[1].type == LegType::Walk &&
              trip.legs[1].from.x == mouth.x && trip.legs[1].to.x == cave.x,
          "H4 cave landing: not at the joined open node (not the nearer unjoined one), its descent and the walk in");

    Trip rearmed = StartedTrip({leg}, 0);
    rearmed.next = static_cast<std::uint32_t>(rearmed.waypoints.size() - 2);
    rearmed.heightChecked = rearmed.next;
    Check(TravelLegs::ChooseLanding(rearmed, line, nodes, open, PointsAt({mouth})) == TravelLegs::LandingCheck::Node &&
              TravelLegs::NeedsHeightCheck(rearmed),
          "H4 cave landing at a node: the moved descent point not height-checked again");

    Trip refused = StartedTrip({leg}, 0);
    Check(TravelLegs::ChooseLanding(refused, line, nodes, open, none) == TravelLegs::LandingCheck::Refused &&
              refused.landingChecked && refused.legs.size() == 1 && refused.waypoints.back().at.x == cave.x &&
              refused.waypoints.back().at.z == cave.z,
          "H4 cave landing, no node joined: not refused before the descent, or the planned landing changed");

    // PA99: a cave's own nodes nearest the end lie under its rock; they are not open, cost no walk, and the mouth
    // behind them is reached. The walk is asked of LANDING_NODES open nodes at most
    std::vector<Point> covered;
    for (int k = 0; k < 6; ++k)
        covered.push_back({571, cave.x - 10.0f * static_cast<float>(k + 1), cave.y, cave.z});
    std::vector<Point> behind = covered;
    behind.push_back(mouth);
    Trip mouthTrip = StartedTrip({leg}, 0);
    Check(TravelLegs::ChooseLanding(
              mouthTrip, line, [&behind]() { return behind; }, open, PointsAt({mouth})) ==
                  TravelLegs::LandingCheck::Node &&
              mouthTrip.waypoints.back().at.x == mouth.x,
          "H4 cave landing: the open mouth behind six covered nodes not reached");
    std::vector<Point> ridges;
    for (int k = 0; k < 6; ++k)
        ridges.push_back({571, cave.x - 20.0f * static_cast<float>(k + 1), cave.y + 50.0f, 1100.0f});
    std::uint32_t walked = 0;
    Trip capped = StartedTrip({leg}, 0);
    Check(TravelLegs::ChooseLanding(
              capped, line, [&ridges]() { return ridges; }, PointsAt(ridges),
              [&walked](Point const&)
              {
                  ++walked;
                  return false;
              }) == TravelLegs::LandingCheck::Refused &&
              walked == TravelLegs::LANDING_NODES,
          "H4 cave landing: the walk not asked of the first LANDING_NODES open nodes only");

    Trip open_ = StartedTrip({leg}, 0);
    asked = 0;
    Check(TravelLegs::ChooseLanding(
              open_, line, nodes, [](Point const&) { return true; }, none) == TravelLegs::LandingCheck::Kept &&
              asked == 0 && open_.landingChecked && open_.legs.size() == 1,
          "landing under open sky: not kept, or the graph nodes asked");

    Point const takeoff{571, 7700.0f, -1650.0f, 1000.0f};
    Trip hop = StartedTrip({MakeLeg(LegType::Fly, takeoff, cave, {}, 10.0f)}, 0);
    std::vector<Point> const hopLine = TravelLegs::LandingLine(hop);
    Check(hop.waypoints.size() == 2 && TravelLegs::NeedsLandingCheck(hop, takeoff) && hopLine.size() == 16 &&
              hopLine.back().x == cave.x && hopLine.front().x > cave.x,
          "two-waypoint fly leg: not checked, or its line not back towards the takeoff");
    Check(TravelLegs::ChooseLanding(hop, hopLine, nodes, open, PointsAt({mouth})) == TravelLegs::LandingCheck::Node &&
              hop.waypoints.size() == 2 && hop.waypoints.back().at.x == mouth.x && hop.legs.size() == 2 &&
              hop.legs[1].to.x == cave.x && !TravelLegs::NeedsLandingCheck(hop, takeoff),
          "two-waypoint fly leg: a cave landing not moved to the node, or checked again");
}

// AV5c: the second look's rule over one landing: which line points are left
using ClearRule = bool (*)(Point const&, std::vector<TravelLegs::LandingCircle> const&);

// What a flight along x to a landing at 0 does with these circles: ChooseClearLanding, everything open and joined
TravelLegs::LandingCheck LookedLanding(Trip& trip, std::vector<TravelLegs::LandingCircle> const& circles,
                                       std::vector<Point> const& nodes = {})
{
    return TravelLegs::ChooseClearLanding(
        trip, TravelLegs::LandingLine(trip), circles, [&nodes]() { return nodes; }, [](Point const&) { return true; },
        [](Point const&) { return true; });
}

std::vector<std::pair<bool, char const*>> ClearCase(ClearRule clear)
{
    std::vector<TravelLegs::LandingCircle> const one{{0.0f, 0.0f, 100.0f, 30.0f, 8.0f}};
    return {{!clear({530, 10.0f, 0.0f, 100.0f}, one), "landing clear: inside a circle"},
            {!clear({530, 34.0f, 0.0f, 100.0f}, one), "landing clear: within 5 yd of a circle"},
            {clear({530, 35.5f, 0.0f, 100.0f}, one), "landing clear: more than 5 yd off a circle is not"},
            {clear({530, 10.0f, 0.0f, 120.0f}, one), "landing clear: a ledge above the circle's band is not"},
            {!clear({530, 10.0f, 0.0f, 108.5f}, one), "landing clear: at the band's edge"},
            {clear({530, 10.0f, 0.0f, 100.0f}, {}), "landing clear: with no creature is not"}};
}

void CheckClearLanding()
{
    for (auto const& [ok, name] : ClearCase(TravelLegs::ClearOfCircles))
        Check(ok, name);
    struct ClearMutant
    {
        char const* name;
        ClearRule rule;
    };
    using Circles = std::vector<TravelLegs::LandingCircle>;
    ClearMutant const mutants[] = {
        {"mutant killed: a landing at the circle's rim",
         [](Point const& at, Circles const& circles)
         {
             Circles less = circles;
             for (TravelLegs::LandingCircle& circle : less)
                 circle.radius -= TravelLegs::LANDING_CLEAR_YARDS;
             return TravelLegs::ClearOfCircles(at, less);
         }},
        {"mutant killed: a circle at every height",
         [](Point const& at, Circles const& circles)
         {
             Circles all = circles;
             for (TravelLegs::LandingCircle& circle : all)
                 circle.bandYards = 1000.0f;
             return TravelLegs::ClearOfCircles(at, all);
         }},
        {"mutant killed: only the open sky", [](Point const&, Circles const&) { return true; }},
    };
    for (ClearMutant const& mutant : mutants)
    {
        bool killed = false;
        for (auto const& [ok, name] : ClearCase(mutant.rule))
            killed = killed || !ok;
        Check(killed, mutant.name);
    }

    Point const goal{530, 0.0f, 0.0f, 100.0f};
    Leg leg = MakeLeg(LegType::Fly, {530, 500.0f, 0.0f, 100.0f}, goal, {}, 40.0f);
    leg.flightPoints = {{530, 500.0f, 0.0f, 100.0f}, {530, 300.0f, 0.0f, 150.0f}, goal};
    auto const checked = [&leg]()
    {
        Trip trip = StartedTrip({leg}, 0);
        trip.next = static_cast<std::uint32_t>(trip.waypoints.size() - 2);
        trip.landingChecked = true;
        return trip;
    };

    // Once, after the first check, close enough
    Trip due = checked();
    Point const far{530, 70.0f, 0.0f, 150.0f};
    Point const close{530, 55.0f, 0.0f, 150.0f};
    bool const waits = !TravelLegs::NeedsLandingLook(due, far) && TravelLegs::NeedsLandingLook(due, close);
    due.landingChecked = false;
    Check(waits && !TravelLegs::NeedsLandingLook(due, close),
          "landing look: not from 60 yd on, or before the first check");

    // Over the landing, the creature 8 yd beyond it: back along the flight, clear of it, and a walk in
    Trip over = checked();
    std::vector<TravelLegs::LandingCircle> const elite{{-8.0f, 0.0f, 100.0f, 30.0f, 8.0f}};
    TravelLegs::LandingCheck const moved = LookedLanding(over, elite);
    Check(moved == TravelLegs::LandingCheck::Moved && std::fabs(over.legs[0].to.x - 28.0f) < 0.01f &&
              TravelLegs::ClearOfCircles(over.waypoints.back().at, elite) && over.legs.size() == 2 &&
              over.legs[1].type == LegType::Walk && over.legs[1].to.x == goal.x &&
              !TravelLegs::NeedsLandingLook(over, close),
          "landing look: a circle over the landing does not move it to the nearest clear point, with a walk in, once");

    // Over the whole line: the nearest clear node; with none the leg is refused and stays as planned
    std::vector<TravelLegs::LandingCircle> const wide{{30.0f, 0.0f, 100.0f, 45.0f, 8.0f}};
    Point const shutNode{530, 0.0f, 30.0f, 100.0f};
    Point const node{530, 0.0f, 90.0f, 100.0f};
    Trip atNode = checked();
    Check(LookedLanding(atNode, wide, {shutNode, node}) == TravelLegs::LandingCheck::Node &&
              atNode.legs[0].to.y == node.y,
          "landing look: a circle over the whole line does not land at the nearest clear node");
    Trip refused = checked();
    Check(LookedLanding(refused, wide, {shutNode}) == TravelLegs::LandingCheck::Refused && refused.landingLooked &&
              refused.legs.size() == 1 && refused.legs[0].to.x == goal.x,
          "landing look: with no clear place not refused, or the landing moved");

    // A creature the bot takes makes no circle (Steering::LandingCircles): the landing stays
    Trip taken = checked();
    Check(LookedLanding(taken, {}, {node}) == TravelLegs::LandingCheck::Kept && taken.landingLooked &&
              taken.legs.size() == 1 && taken.waypoints.back().at.x == goal.x,
          "landing look: a creature the bot takes moves the landing");

    // The first check had moved the landing: its walk in begins at the new one; a walk on the graph stays
    Trip twice = checked();
    Leg in = MakeLeg(LegType::Walk, goal, {530, -100.0f, 0.0f, 100.0f}, {}, 20.0f);
    twice.legs.push_back(in);
    LookedLanding(twice, elite);
    Trip graph = checked();
    in.nodes = {3, 4};
    graph.legs.push_back(in);
    LookedLanding(graph, elite);
    Check(twice.legs.size() == 2 && twice.legs[1].to.x == -100.0f && std::fabs(twice.legs[1].from.x - 28.0f) < 0.01f &&
              graph.legs.size() == 3 && graph.legs[2].nodes.size() == 2,
          "landing look: the walk in leads through the shut landing, or a graph walk is lost");
}

void CheckJoinedLanding()
{
    for (auto const& [ok, name] : JoinedLandingCase(RealLandingIndex))
        Check(ok, name);
    for (auto const& [ok, name] : LandedCase(TravelLegs::LandedAtEnd))
        Check(ok, name);
    struct LandingMutant
    {
        char const* name;
        LandingRule rule;
    };
    LandingMutant const landingMutants[] = {
        {"mutant killed: H1 the outdoors-only predicate picks the pocket", OutdoorsOnly},
        {"mutant killed: H2 keep the planned indoor landing", KeepPlanned},
        {"mutant killed: H4 no open-sky point keeps the planned landing", NoSkyKeepsPlanned},
    };
    for (LandingMutant const& mutant : landingMutants)
    {
        bool killed = false;
        for (auto const& [ok, name] : JoinedLandingCase(mutant.rule))
            killed = killed || !ok;
        Check(killed, mutant.name);
    }
    bool sphereKilled = false;
    for (auto const& [ok, name] : LandedCase(SphereLanded))
        sphereKilled = sphereKilled || !ok;
    Check(sphereKilled, "mutant killed: H3 the 3D 30 yd sphere");

    // The trip: H1 moves the landing to the joined point with the walk in; H2 refuses it and leaves the leg as planned
    Leg leg = MakeLeg(LegType::Fly, {571, 8210.8f, -284.0f, 963.0f}, INN_LANDING, {}, 40.0f);
    leg.flightPoints = {{571, 8210.8f, -284.0f, 963.0f}, {571, 8300.0f, -310.0f, 990.0f}, INN_LANDING};
    leg.flightClearance = 30.0f;
    std::vector<Point> const line = InnLandingLine();
    LandingPredicate const outdoors = LinePoints(line, {1, 6});
    auto const noNodes = []() { return std::vector<Point>{}; };
    Trip joined = StartedTrip({leg}, 0);
    Check(TravelLegs::ChooseLanding(joined, line, noNodes, outdoors, LinePoints(line, {1})) ==
                  TravelLegs::LandingCheck::Moved &&
              joined.legs.size() == 2 && std::fabs(joined.legs[0].to.x - line[1].x) < 0.01f &&
              joined.legs[1].type == LegType::Walk && joined.legs[1].to.x == INN_LANDING.x,
          "H1 joined landing: the trip lands at the joined point and walks in");
    Trip refused = StartedTrip({leg}, 0);
    Point const planned = refused.waypoints.back().at;
    Check(TravelLegs::ChooseLanding(refused, line, noNodes, outdoors, LinePoints(line, {})) ==
                  TravelLegs::LandingCheck::Refused &&
              refused.landingChecked && refused.legs.size() == 1 && refused.legs[0].to.x == INN_LANDING.x &&
              refused.waypoints.back().at.x == planned.x && refused.waypoints.back().at.z == planned.z,
          "H2 none joined: the landing is refused and not moved (the glue fails the leg landing)");

    // H3 through the follower: down at the ceiling after the takeoff fails `landing`, on the floor it is done
    Trip ceiling = StartedTrip({leg}, 0);
    ceiling.seenInFlight = true;
    ceiling.next = static_cast<std::uint32_t>(ceiling.waypoints.size() - 2);
    Decision const up = Step(ceiling, Flying(INN_CEILING, 30000, true, false));
    Check(up.act == Act::Fail && up.reason == FailReason::Landing,
          "H3 end test: the follower fails landing at the ceiling, not done");
    Trip floor = StartedTrip({leg}, 0);
    floor.seenInFlight = true;
    floor.next = static_cast<std::uint32_t>(floor.waypoints.size() - 2);
    Check(Step(floor, Flying(INN_FLOOR, 30000, true, false)).act == Act::Done,
          "H3 end test: the follower is done on the floor at the end");
}

// Fly legs: the derived climb and descent points, the takeoff (mount, tried again every 5 s), the waypoints in the
// air, the real-height check (a building raises the next waypoint, capped, once per waypoint, never the landing), the
// landing at the end (Done) or away from it (Landing), the leg's timeout, the takeoff's failures (at once where the bot
// cannot take off, after FLY_MOUNT_TRIES real mount tries; a skipped try does not count), a wrong map, and the replan
// after a failed fly leg without flying (the record's way flying) or without the spot it could not take off at
void CheckFlyLeg()
{
    using TravelLegs::Recovery;
    using TravelLegs::RequiredZ;
    Leg const leg = FlyLeg();
    std::vector<TravelLegs::Waypoint> const points = TravelLegs::Waypoints(leg, NodeAt);
    auto const about = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
    Check(points.size() == 7 && points[0].at.z == 10.0f && about(points[1].at.x, 30.0f) && points[1].at.z == 80.0f &&
              points[2].at.x == 100.0f && about(points[5].at.x, 570.0f) && points[5].at.z == 90.0f &&
              points[6].at.x == 600.0f && points[6].at.z == 12.0f,
          "fly: takeoff, a climb point 30 yd on at the first height, the flight, a descent point 30 yd before the "
          "landing at the last height, the landing");
    Leg bare = leg;
    bare.flightPoints.clear();
    Check(TravelLegs::Waypoints(bare, NodeAt).size() == 2, "fly: without a planned flight, its two ends");
    Check(TravelLegs::LegTimeoutMs(leg) == 140 * 1000, "fly: timeout 40 s x 2 + 60 s");

    Check(RequiredZ({}, 80.0f, 30.0f) == 80.0f, "height: no samples, no raise");
    Check(RequiredZ({60.0f}, 80.0f, 30.0f) == 80.0f, "height: 20 yd above the ground ahead is enough");
    Check(RequiredZ({70.0f}, 80.0f, 30.0f) == 100.0f, "height: 10 yd above a roof climbs to the roof + 30 yd");
    Check(RequiredZ({70.0f}, 80.0f, 5.0f) == 85.0f, "height: the clearance is at least 15 yd");
    Check(RequiredZ({5000.0f}, 80.0f, 30.0f) == 330.0f, "height: a raise is capped 250 yd above the plan");
    Check(RequiredZ({-200000.0f, std::numeric_limits<float>::quiet_NaN()}, 80.0f, 30.0f) == 80.0f,
          "height: invalid samples are no ground");

    // Take off, climb, fly with a building in the way, land at the end
    Trip trip = StartedTrip({leg}, 0);
    Point const takeoff = leg.from;
    Check(Step(trip, Flying(takeoff, 1000, false, false)).act == Act::Mount, "fly: on foot it mounts first");
    TravelLegs::NoteMountTry(trip, 1000);
    Check(Step(trip, Flying(takeoff, 3000, false, false)).act == Act::Wait, "fly: no second mount cast within 5 s");
    Check(Step(trip, Flying(takeoff, 6000, false, false)).act == Act::Mount, "fly: the mount is tried again after 5 s");
    TravelLegs::NoteMountTry(trip, 6000);
    Decision const up = Step(trip, Flying(takeoff, 7000, true, false));
    Check(up.act == Act::Fly && about(up.target.x, 30.0f) && up.target.z == 80.0f,
          "fly: mounted, it climbs to the climb point");
    Check(TravelLegs::NeedsHeightCheck(trip), "fly: the height check is due for the climb point");
    Check(!TravelLegs::CheckHeight(trip, {20.0f, 40.0f}) && !TravelLegs::NeedsHeightCheck(trip) && trip.climbs == 0,
          "fly: open ground below: no raise, one check per waypoint");
    Decision const air = Step(trip, Flying({1, 28.0f, 0.0f, 75.0f}, 9000, true, true));
    Check(air.act == Act::Fly && air.target.x == 100.0f && trip.seenInFlight && trip.peakZ == 75.0f,
          "fly: past the climb point it heads for the first flight point");
    Check(TravelLegs::CheckHeight(trip, {60.0f, 110.0f, TravelLegs::FLY_NO_GROUND - 1.0f}) && trip.climbs == 1 &&
              trip.waypoints[trip.next].at.z == 140.0f,
          "fly: a 110 yd building ahead raises the waypoint to 110 + 30 yd");
    Check(!TravelLegs::CheckHeight(trip, {500.0f}) && trip.climbs == 1, "fly: a waypoint is checked once");
    Decision const over = Step(trip, Flying({1, 100.0f, 0.0f, 138.0f}, 20000, true, true));
    Check(over.act == Act::Fly && over.target.x == 300.0f && trip.peakZ == 138.0f,
          "fly: over the building, on to the next flight point");
    Decision const past = Step(trip, Flying({1, 500.0f, 0.0f, 90.0f}, 40000, true, true));
    Check(past.act == Act::Fly && past.target.x == 570.0f && past.target.z == 90.0f,
          "fly: a waypoint passed counts, then the descent point");
    Trip atLanding = trip;
    atLanding.next = 6;
    Check(!TravelLegs::NeedsHeightCheck(atLanding), "fly: the landing is never raised");
    Check(Step(trip, Flying({1, 600.0f, 0.0f, 13.0f}, 50000, true, false)).act == Act::Done,
          "fly: the landing reached: done");

    // Down near the end (within 30 yd) is done; down elsewhere after the takeoff fails as landing
    Trip near = StartedTrip({leg}, 0);
    Step(near, Flying({1, 50.0f, 0.0f, 80.0f}, 5000, true, true));
    Check(Step(near, Flying({1, 590.0f, 10.0f, 12.0f}, 30000, true, false)).act == Act::Done,
          "fly: down within 30 yd of the end: done");
    Trip fell = StartedTrip({leg}, 0);
    Step(fell, Flying({1, 50.0f, 0.0f, 80.0f}, 5000, true, true));
    Decision const down = Step(fell, Flying({1, 300.0f, 0.0f, 10.0f}, 20000, false, false));
    Check(down.act == Act::Fail && down.reason == FailReason::Landing, "fly: down away from the end fails as landing");
    FailedAttempts::Record fellRecord;
    Check(Failed(fellRecord, fell, FailReason::Landing) == Recovery::Replan && Refused(fellRecord).flying &&
              fell.replans == 1,
          "fly: a failed fly leg replans without flying");

    // The leg's timeout in the air; the takeoff's failures; a wrong map
    Trip slow = StartedTrip({leg}, 0);
    Step(slow, Flying({1, 50.0f, 0.0f, 80.0f}, 5000, true, true));
    Decision const late = Step(slow, Flying({1, 300.0f, 50.0f, 80.0f}, 141000, true, true));
    Check(late.act == Act::Fail && late.reason == FailReason::Timeout, "fly: past 140 s in the air: timeout");
    Trip tries = StartedTrip({leg}, 0);
    bool triedThrice = true;
    for (std::uint32_t const at : {1000u, 6000u, 11000u})
    {
        triedThrice = triedThrice && Step(tries, Flying(takeoff, at, false, false)).act == Act::Mount;
        TravelLegs::NoteMountTry(tries, at);
    }
    Check(triedThrice && tries.mountTries == 3, "fly: three real mount tries 5 s apart");
    Check(Step(tries, Flying(takeoff, 13000, false, false)).act == Act::Wait, "fly: the third try's cast gets its 5 s");
    Decision const unmounted = Step(tries, Flying(takeoff, 16000, false, false));
    Check(unmounted.act == Act::Fail && unmounted.reason == FailReason::Takeoff,
          "fly: no flying mount after three real tries: takeoff");
    Trip skipped = StartedTrip({leg}, 0);
    bool askedAgain = true;
    for (std::uint32_t at = 1000; at <= 61000; at += 1000)
        askedAgain = askedAgain && Step(skipped, Flying(takeoff, at, false, false)).act == Act::Mount;
    Check(askedAgain && skipped.mountTries == 0, "fly: tries the glue skipped (combat, a cast) do not count");
    Trip inside = StartedTrip({leg}, 0);
    Observation indoors = Flying(takeoff, 1000, false, false);
    indoors.takeoffHere = false;
    Decision const noTakeoff = Step(inside, indoors);
    Check(noTakeoff.act == Act::Fail && noTakeoff.reason == FailReason::Takeoff && inside.mountTries == 0,
          "fly: no takeoff where the bot stands (indoors, no-fly area, water) fails at once");
    FailedAttempts::Record insideRecord;
    Check(Failed(insideRecord, inside, FailReason::Takeoff, takeoff, true) == Recovery::Replan &&
              !Refused(insideRecord).flying && Refused(insideRecord).NoTakeoffAt(takeoff) && inside.replans == 0 &&
              inside.spotFails == 1,
          "fly: a takeoff refused where the bot stands replans flying; the record refuses the spot");
    FailedAttempts::Record triesRecord;
    Check(Failed(triesRecord, tries, FailReason::Takeoff, takeoff) == Recovery::Replan &&
              !Refused(triesRecord).flying && Refused(triesRecord).NoTakeoffAt(takeoff) && tries.replans == 1,
          "fly: a takeoff without a flying mount spends a replan; the record refuses its spot (cause takeoff)");
    FailedAttempts::Record cityRecord;
    Trip city = StartedTrip({leg}, 0);
    auto const citySpot = [](std::uint32_t i) { return Point{1, 30.0f * static_cast<float>(i), 0.0f, 80.0f}; };
    bool keptFlying = true;
    for (std::uint8_t i = 0; i < TravelLegs::MAX_SPOT_FAILS; ++i)
        keptFlying = keptFlying && Failed(cityRecord, city, FailReason::Takeoff, citySpot(i), true) == Recovery::Replan;
    Check(keptFlying && !Refused(cityRecord).flying &&
              Refused(cityRecord).takeoffs.size() == static_cast<std::size_t>(TravelLegs::MAX_SPOT_FAILS) &&
              city.replans == 0,
          "fly: refused takeoffs where the bot stands replan flying outside the replan budget (closed city nodes)");
    Check(
        Failed(cityRecord, city, FailReason::Takeoff, citySpot(TravelLegs::MAX_SPOT_FAILS), true) == Recovery::Replan &&
            !Refused(cityRecord).flying && city.replans == 1 && city.spotFails == TravelLegs::MAX_SPOT_FAILS,
        "fly: a spot failure past MAX_SPOT_FAILS spends a replan; its spot is refused like the others");
    Trip spent = StartedTrip({leg}, 0);
    spent.replans = TravelLegs::MAX_REPLANS;
    Check(TravelLegs::AfterFailure(spent, FailReason::Takeoff, true) == Recovery::Replan,
          "fly: a spot failure replans flying after the replans are spent");
    spent.spotFails = TravelLegs::MAX_SPOT_FAILS;
    Check(TravelLegs::AfterFailure(spent, FailReason::Takeoff, true) == Recovery::Abort,
          "fly: with both bounds spent the trip ends");
    // The record keeps the spots where the bot could not take off (cause takeoff, the bot's spot): each later route
    // leaves them out, the earlier ones too (WT61b review: the snapshot closes only the spot of the moment, so two
    // refused spots took turns)
    FailedAttempts::Record spotsRecord;
    Trip spots = StartedTrip({leg}, 0);
    Point const grounded{1, 0.0f, 0.0f, 80.0f};
    Point const nextSpot{1, 30.0f, 0.0f, 80.0f};
    Failed(spotsRecord, spots, FailReason::Takeoff, grounded, true);
    TravelRoute::Refusals const asked = Refused(spotsRecord);
    Check(asked.takeoffs.size() == 1 && asked.places.empty() && asked.NoTakeoffAt(grounded) &&
              asked.NoTakeoffAt({1, 6.0f, 0.0f, 80.0f}) && !asked.NoTakeoffAt(nextSpot) &&
              !asked.NoTakeoffAt({0, 0.0f, 0.0f, 80.0f}),
          "fly: a takeoff refused where the bot stands closes that spot for later routes");
    Failed(spotsRecord, spots, FailReason::Takeoff, grounded, true);
    Check(Refused(spotsRecord).takeoffs.size() == 1, "fly: the same spot is kept once");
    Failed(spotsRecord, spots, FailReason::Takeoff, nextSpot, true);
    TravelRoute::Refusals const second = Refused(spotsRecord);
    Check(second.takeoffs.size() == 2 && second.NoTakeoffAt(grounded) && second.NoTakeoffAt(nextSpot),
          "fly: the next refused spot joins the first, which stays closed");
    TravelRoute::Snapshot snapshot;
    snapshot.position = nextSpot;
    Point const far{1, 900.0f, 0.0f, 80.0f};
    TravelRoute::Request const carried =
        TravelLegs::NextRequest(snapshot, far, FailedAttempts::LiveEntries(spotsRecord, RECORD_NOW_MS));
    TravelRoute::Request const expired = TravelLegs::NextRequest(
        snapshot, far, FailedAttempts::LiveEntries(spotsRecord, RECORD_NOW_MS + RECORD_BASE_MS));
    Check(carried.refused.size() == 2 && carried.snapshot.position.x == nextSpot.x && carried.goal.x == far.x &&
              expired.refused.empty(),
          "a trip's route request carries the record's live entries, not the expired ones");
    // A failed fly leg over an air link (WT61): the trip's later routes leave the link out, a refused takeoff too
    Leg airLeg = leg;
    airLeg.air = true;
    airLeg.nodes = {7, 9};
    std::pair<std::uint32_t, std::uint32_t> const airEdge{7, 9};
    FailedAttempts::Record airSpotRecord;
    Trip airSpot = StartedTrip({airLeg}, 0);
    Check(Failed(airSpotRecord, airSpot, FailReason::Takeoff, takeoff, true) == Recovery::Replan &&
              !Refused(airSpotRecord).flying && Refused(airSpotRecord).links.size() == 1 &&
              Refused(airSpotRecord).AvoidsEdge(airEdge.first, airEdge.second),
          "fly: a takeoff refused at an air link's node keeps flying and leaves the link out of the trip");
    Check(Failed(airSpotRecord, airSpot, FailReason::Takeoff, takeoff, true) == Recovery::Replan &&
              Refused(airSpotRecord).links.size() == 1,
          "fly: the same air link is left out once");
    FailedAttempts::Record airLostRecord;
    Trip airLost = StartedTrip({airLeg}, 0);
    Check(Failed(airLostRecord, airLost, FailReason::Landing) == Recovery::Replan && Refused(airLostRecord).flying,
          "fly: an air leg failed in the air replans without flying, its air link with it");
    FailedAttempts::Record airWaitRecord;
    Trip airWait = StartedTrip({airLeg}, 0);
    Failed(airWaitRecord, airWait, FailReason::NoAnswer);
    Check(RefusesNothing(Refused(airWaitRecord)), "fly: a route without an answer leaves no air link out");
    Check(Refused(insideRecord).links.empty() && Refused(cityRecord).links.empty() && Refused(fellRecord).links.empty(),
          "fly: a failed fly leg of the bot's own leaves no link out");
    Trip overCity = StartedTrip({leg}, 0);
    Step(overCity, Flying({1, 50.0f, 0.0f, 80.0f}, 5000, true, true));
    Observation aloft = Flying({1, 150.0f, 0.0f, 80.0f}, 9000, true, true);
    aloft.takeoffHere = false;
    Check(Step(overCity, aloft).act == Act::Fly, "fly: in the air the spot below does not matter");
    Trip moved = StartedTrip({leg}, 0);
    Decision const away = Step(moved, Flying({0, 50.0f, 0.0f, 80.0f}, 5000, true, true));
    Check(away.act == Act::Fail && away.reason == FailReason::WrongMap, "fly: on another map: wrong map");

    // Flying refused only after a fly leg's own failure; a stuck report on a fly leg keeps no waypoint
    FailedAttempts::Record walkingRecord;
    Trip walking = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[2], {0, 1, 2}, 30.0f)});
    Check(Failed(walkingRecord, walking, FailReason::Timeout) == Recovery::Replan &&
              RefusesNothing(Refused(walkingRecord)),
          "fly: a failed walk keeps flying (a walk's timeout is the bot's own: no entry)");
    FailedAttempts::Record unansweredRecord;
    Trip unanswered = StartedTrip({leg}, 0);
    Failed(unansweredRecord, unanswered, FailReason::NoAnswer);
    Check(RefusesNothing(Refused(unansweredRecord)), "fly: a late route answer keeps flying");
    Trip stuck = StartedTrip({leg}, 0);
    Check(!TravelLegs::StuckAgain(stuck) && !stuck.stuckSeen, "fly: a stuck report on a fly leg keeps no waypoint");
    Check(std::string(TravelLegs::LegDoneSource(LegType::Fly)) == "leg_done:fly" &&
              std::string(TravelLegs::LegFailedSource(FailReason::Takeoff)) == "leg_failed:takeoff" &&
              std::string(TravelLegs::AbortSource(FailReason::Takeoff)) == "abort:takeoff",
          "fly: event words");
}

void CheckPlaces()
{
    auto const thunderBluff = TravelPlaces::Resolve("Thunder Bluff");
    Check(thunderBluff && thunderBluff->mapId == 1, "places: \"Thunder Bluff\" names thunderbluff on Kalimdor");
    auto const stormwind = TravelPlaces::Resolve("STORMWIND");
    Check(stormwind && stormwind->mapId == 0, "places: names ignore case");
    Check(TravelPlaces::Key("Sentinel Hill") == "sentinelhill", "places: names ignore spaces");
    auto const literal = TravelPlaces::Resolve(" -8825.5, 630.25 ,97.75, 0");
    Check(literal && literal->mapId == 0 && literal->x == -8825.5f && literal->y == 630.25f && literal->z == 97.75f,
          "places: a literal x,y,z,map");
    auto const outland = TravelPlaces::Resolve("1,2,3,530");
    Check(outland && outland->mapId == 530, "places: a literal's map");
    Check(!TravelPlaces::Resolve("1,2,3"), "places: a literal needs four numbers");
    Check(!TravelPlaces::Resolve("1,2,3,0x"), "places: nothing after the map");
    Check(!TravelPlaces::Resolve("1,2,3,-1"), "places: no negative map");
    Check(!TravelPlaces::Resolve("atlantis"), "places: an unknown name");
    Check(!TravelPlaces::Resolve("nan,0,0,0") && !TravelPlaces::Resolve("0,inf,0,0") &&
              !TravelPlaces::Resolve("0,0,-infinity,0"),
          "places: a literal with a non-finite coordinate");
    Check(!TravelPlaces::Resolve(""), "places: empty text");

    bool starts = true;
    bool unique = true;
    bool bothSides = false;
    bool bothTeams[2] = {false, false};
    auto const& all = TravelPlaces::All();
    for (std::size_t i = 0; i < all.size(); ++i)
    {
        TravelPlaces::Place const* from = TravelPlaces::Find(all[i].testFrom);
        starts = starts && from && from != &all[i] && TravelPlaces::Find(all[i].name) == &all[i];
        for (std::size_t j = i + 1; j < all.size(); ++j)
            unique = unique && TravelPlaces::Key(all[i].name) != TravelPlaces::Key(all[j].name);
        bothSides = bothSides || all[i].at.mapId == 1;
        bothTeams[all[i].testTeam & 1] = true;
    }
    Check(starts, "places: every place finds itself by name and has another place as its test start");
    Check(unique, "places: names are unique");
    Check(bothSides && all.front().at.mapId == 0 && bothTeams[0] && bothTeams[1],
          "places: both continents and both factions");
    Check(TravelPlaces::Names().find("darnassus") != std::string::npos, "places: the usage lists the names");
}

// WU11b fix 8: a bot on its flyer is in the air by its height over the floor, not by the flying flag (Seyo stood on
// the ground with the flag and never dismounted to fight)
void CheckInTheAir()
{
    Check(!TravelLegs::InTheAir(118.2f, 117.9f), "in the air: not on the ground (0.3 yd over the floor, Seyo)");
    Check(!TravelLegs::InTheAir(95.0f, 90.0f), "in the air: not at AIRBORNE_YARDS (5 yd)");
    Check(TravelLegs::InTheAir(95.5f, 90.0f), "in the air: just above AIRBORNE_YARDS");
    Check(TravelLegs::InTheAir(126.0f, 90.0f), "in the air: 36 yd up on the climb (Nennaro)");
    Check(!TravelLegs::InTheAir(10.0f, 12.0f), "in the air: not under a floor (a sample above the bot)");
    Check(TravelLegs::InTheAir(500.0f, -200000.0f), "in the air: no floor found (INVALID_HEIGHT), the flag decides");
    Check(TravelLegs::InTheAir(500.0f, -100000.0f), "in the air: no vmap floor (VMAP_INVALID_HEIGHT_VALUE)");
}

// A bot on its own flying mount rides on the ground without the flying flag and carries it from the takeoff on
void CheckFlyFlag()
{
    using TravelLegs::FlyFlag;
    using TravelLegs::FlyFlagOf;
    Check(FlyFlagOf(false, false, false, 90.2f, 90.0f) == FlyFlag::Keep, "fly flag: none for a walk's first step");
    Check(FlyFlagOf(false, false, true, 90.2f, 90.0f) == FlyFlag::Keep, "fly flag: none while it rides on");
    Check(FlyFlagOf(false, true, false, 90.2f, 90.0f) == FlyFlag::Set, "fly flag: the order into the air sets it");
    Check(FlyFlagOf(true, true, true, 90.2f, 90.0f) == FlyFlag::Keep, "fly flag: the order repeated changes nothing");
    Check(FlyFlagOf(true, false, true, 90.5f, 90.0f) == FlyFlag::Keep,
          "fly flag: another move in the takeoff's first yard leaves it");
    Check(FlyFlagOf(true, false, false, 126.0f, 90.0f) == FlyFlag::Keep, "fly flag: stays in the air");
    Check(FlyFlagOf(false, false, false, 126.0f, 90.0f) == FlyFlag::Set, "fly flag: an aura that came in the air");
    Check(FlyFlagOf(false, false, false, 126.0f, -200000.0f) == FlyFlag::Set, "fly flag: no floor found is the air");
    Check(FlyFlagOf(true, false, false, 90.2f, 90.0f) == FlyFlag::Clear, "fly flag: the first move after the landing");
    Check(FlyFlagOf(true, false, false, 93.0f, 90.0f) == FlyFlag::Keep, "fly flag: not 3 yd over the floor");
}

// WUL11: a fighting flyer in the air flies down to the floor (Mongi hovered 277 s 12 yd up and died); on the ground the
// target in reach takes it off; never a dismount in the air
void CheckFightStep()
{
    using TravelLegs::FightStep;
    using TravelLegs::FightStepOf;
    Check(FightStepOf(true, 147.0f, 135.0f, true, true) == FightStep::FlyDown,
          "fight step: a fighting flyer 12 yd up flies down (Mongi)");
    Check(FightStepOf(true, 147.0f, 135.0f, true, false) == FightStep::FlyDown,
          "fight step: a fighting flyer flies down with its target out of reach");
    Check(FightStepOf(true, 147.0f, 135.0f, false, true) == FightStep::Stay,
          "fight step: a flyer in the air with no attackers stays up");
    Check(FightStepOf(true, 500.0f, -200000.0f, true, true) == FightStep::Stay,
          "fight step: no floor found, no flight down and no dismount");
    Check(FightStepOf(true, 138.0f, 135.0f, true, true) == FightStep::Dismount,
          "fight step: a flyer within AIRBORNE_YARDS of the floor dismounts to fight");
    Check(FightStepOf(true, 138.0f, 135.0f, true, false) == FightStep::Stay,
          "fight step: on the ground, the target out of reach: it stays mounted");
    Check(FightStepOf(false, 147.0f, 135.0f, true, true) == FightStep::Dismount,
          "fight step: a ground mount dismounts with the target in reach");
}

// WU11b fix 9: a fly leg that comes down after a fight in the air is a combat landing, not a fall (Olina, attacked on
// the descent); combat before the takeoff or on another leg type does not count
void CheckCombatLanding()
{
    using TravelLegs::Life;
    Trip quiet = StartedTrip({FlyLeg()}, 0);
    quiet.seenInFlight = true;
    Check(std::string(TravelLegs::LandingWord(quiet, 0.0f)) == "fall", "combat landing: no fight, a fall");
    Trip ground = StartedTrip({FlyLeg()}, 0);
    TravelLegs::NoteLife(ground, Life::Combat, 1000);
    TravelLegs::NoteLife(ground, Life::Calm, 5000);
    ground.seenInFlight = true;
    Check(!ground.foughtInFlight && std::string(TravelLegs::LandingWord(ground, 0.0f)) == "fall",
          "combat landing: a fight before the takeoff is no combat landing");
    Trip fought = StartedTrip({FlyLeg()}, 0);
    fought.seenInFlight = true;
    TravelLegs::NoteLife(fought, Life::Combat, 2000);
    TravelLegs::NoteLife(fought, Life::Calm, 18000);
    Check(fought.foughtInFlight && std::string(TravelLegs::LandingWord(fought, 0.0f)) == "combat",
          "combat landing: a fight after the takeoff, on the ground (Olina)");
    Check(std::string(TravelLegs::LandingWord(fought, 117.0f)) == "fall",
          "combat landing: a fight, then down 117 yd in the air, is a fall (Daenlean)");
    fought.legs.push_back(FlyLeg());
    TravelLegs::StartLeg(fought, 1, 20000, NodeAt);
    Check(!fought.foughtInFlight, "combat landing: a new leg starts without the fight");
    Trip walking = StartedTrip(FullRoute());
    walking.seenInFlight = true;
    TravelLegs::NoteLife(walking, Life::Combat, 3000);
    Check(!walking.foughtInFlight, "combat landing: only on a fly leg");
}

void CheckBodyZ()
{
    float const none = TravelLegs::FLY_NO_GROUND;
    Check(TravelLegs::BodyZ(192.0f, 75.0f, none) == 75.0f, "body: killed 117 yd up lies on the floor (Daenlean)");
    Check(TravelLegs::BodyZ(78.0f, 75.0f, none) == 78.0f, "body: within AIRBORNE_YARDS of the floor stays");
    Check(TravelLegs::BodyZ(75.0f, 75.0f, none) == 75.0f, "body: on the floor stays");
    Check(TravelLegs::BodyZ(70.0f, 75.0f, none) == 70.0f, "body: below the probe's floor (a cave) stays");
    Check(TravelLegs::BodyZ(192.0f, none, none) == 192.0f, "body: no floor found stays");
    Check(TravelLegs::BodyZ(192.0f, -100000.0f, none) == 192.0f, "body: the map's invalid height stays");
    Check(TravelLegs::BodyZ(69.0f, -500.0f, 0.0f) == 0.0f, "body: killed over the sea floats on it (Almaadon)");
    Check(TravelLegs::BodyZ(-3.0f, -500.0f, 0.0f) == -3.0f, "body: died swimming below the surface stays");
    Check(TravelLegs::BodyZ(2.0f, -500.0f, 0.0f) == 2.0f, "body: within AIRBORNE_YARDS of the surface stays");
    Check(TravelLegs::BodyZ(150.0f, 40.0f, 10.0f) == 40.0f, "body: ground above the water's level is the floor");
    Check(TravelLegs::BodyZ(150.0f, none, 0.0f) == 0.0f, "body: water with no ground found is the floor");
}

// WU11c: a fly leg that failed in the air comes down before the replan: on its flying mount straight down to the floor
// (the higher of ground and water), without one it falls (Balthas, Farnin, Elyvia hovered where the leg failed and
// every walk replan failed at that spot)
void CheckDescent()
{
    using TravelLegs::Recovery;
    float const none = TravelLegs::FLY_NO_GROUND;
    Point const up{1, 300.0f, 0.0f, 202.7f};
    auto const isFloor = [](Point const& at, float z)
    { return at.mapId == 1 && at.x == 300.0f && at.y == 0.0f && at.z == z; };

    Trip walk = StartedTrip(FullRoute());
    Check(TravelLegs::StartDescent(walk, up, 90.0f, none, true, 5000).act == Act::Done && !walk.descending,
          "descent: only after a fly leg");

    Trip trip = StartedTrip({FlyLeg()}, 0);
    trip.seenInFlight = true;
    FailedAttempts::Record record;
    Check(Failed(record, trip, FailReason::Landing) == Recovery::Replan && Refused(record).flying,
          "descent: the failed fly leg replans walking (AfterFailure first, as LegFailed calls them)");
    Decision const start = TravelLegs::StartDescent(trip, up, 90.0f, none, true, 5000);
    Check(start.act == Act::Descend && isFloor(start.target, 90.0f) && trip.descending && trip.descentStartMs == 5000,
          "descent: 113 yd up on the flying mount, straight down to the ground below (Elyvia)");
    Decision const on = TravelLegs::StepDescent(trip, {1, 300.0f, 0.0f, 150.0f}, true, 20000);
    Check(on.act == Act::Descend && isFloor(on.target, 90.0f) && trip.descending, "descent: 60 yd up, on down");
    Decision const down = TravelLegs::StepDescent(trip, {1, 300.0f, 0.0f, 94.0f}, true, 30000);
    Check(down.act == Act::Done && isFloor(down.target, 90.0f) && !trip.descending,
          "descent: within AIRBORNE_YARDS of the floor it is down (the glue lands it)");
    Check(TravelLegs::StepDescent(trip, up, true, 31000).act == Act::Done, "descent: none running, nothing to do");

    TravelLegs::StartDescent(trip, up, 90.0f, none, true, 40000);
    Decision const lost = TravelLegs::StepDescent(trip, {1, 300.0f, 0.0f, 150.0f}, false, 45000);
    Check(lost.act == Act::Fall && isFloor(lost.target, 90.0f) && !trip.descending,
          "descent: the flying mount gone on the way, it falls the rest");
    TravelLegs::StartDescent(trip, up, 90.0f, none, true, 50000);
    Check(TravelLegs::StepDescent(trip, up, true, 50000 + TravelLegs::DESCENT_TIMEOUT_MS).act == Act::Descend,
          "descent: still on at DESCENT_TIMEOUT_MS");
    Decision const late = TravelLegs::StepDescent(trip, up, true, 50001 + TravelLegs::DESCENT_TIMEOUT_MS);
    Check(late.act == Act::Fail && late.reason == FailReason::Timeout && !trip.descending,
          "descent: past DESCENT_TIMEOUT_MS it gives up, the replan starts where the bot is");
    TravelLegs::StartDescent(trip, up, 90.0f, none, true, 60000);
    Decision const away = TravelLegs::StepDescent(trip, {0, 300.0f, 0.0f, 150.0f}, true, 61000);
    Check(away.act == Act::Fail && away.reason == FailReason::WrongMap && !trip.descending,
          "descent: on another map it ends");

    Decision const fall = TravelLegs::StartDescent(trip, up, 90.0f, none, false, 70000);
    Check(fall.act == Act::Fall && isFloor(fall.target, 90.0f) && !trip.descending,
          "descent: without a flying mount it falls to the floor");
    Check(TravelLegs::StartDescent(trip, {1, 300.0f, 0.0f, 94.0f}, 90.0f, none, true, 70000).act == Act::Done &&
              !trip.descending,
          "descent: within AIRBORNE_YARDS of the floor nothing to do");
    Check(TravelLegs::StartDescent(trip, up, none, none, true, 70000).act == Act::Done && !trip.descending,
          "descent: no floor found, nothing to do");
    Check(isFloor(TravelLegs::StartDescent(trip, up, -500.0f, 0.0f, true, 70000).target, 0.0f) && trip.descending,
          "descent: over the sea down to its surface, not the seabed");
    Check(isFloor(TravelLegs::StartDescent(trip, up, 120.0f, 40.0f, true, 70000).target, 120.0f),
          "descent: ground above the water's level is the floor");
    // WU12b: an abort after a fly leg failed in the air comes down before the trip ends (WU11c review NOTE 1)
    Trip abortTrip = StartedTrip({FlyLeg()}, 0);
    abortTrip.seenInFlight = true;
    Decision const aDown = TravelLegs::AbortDescent(abortTrip, FailReason::Timeout, up, 90.0f, none, true, 80000);
    Check(aDown.act == Act::Descend && isFloor(aDown.target, 90.0f) && abortTrip.descending &&
              abortTrip.endAfterDescent && abortTrip.endReason == FailReason::Timeout &&
              !TravelLegs::EndsAfterDescent(abortTrip, aDown),
          "abort descent: 113 yd up on the flying mount, down first; the trip does not end yet");
    Decision const aOn = TravelLegs::StepDescent(abortTrip, {1, 300.0f, 0.0f, 150.0f}, true, 85000);
    Check(aOn.act == Act::Descend && !TravelLegs::EndsAfterDescent(abortTrip, aOn),
          "abort descent: on the way down the trip stays");
    Decision const aDone = TravelLegs::StepDescent(abortTrip, {1, 300.0f, 0.0f, 94.0f}, true, 90000);
    Check(aDone.act == Act::Done && TravelLegs::EndsAfterDescent(abortTrip, aDone) &&
              abortTrip.endReason == FailReason::Timeout,
          "abort descent: down within AIRBORNE_YARDS, the trip ends with its reason");
    TravelLegs::AbortDescent(abortTrip, FailReason::Landing, up, 90.0f, none, true, 100000);
    Decision const aLate = TravelLegs::StepDescent(abortTrip, up, true, 100001 + TravelLegs::DESCENT_TIMEOUT_MS);
    Check(aLate.act == Act::Fail && TravelLegs::EndsAfterDescent(abortTrip, aLate),
          "abort descent: a descent that times out ends the trip too");
    Decision const aFall = TravelLegs::AbortDescent(abortTrip, FailReason::Landing, up, 90.0f, none, false, 110000);
    Check(aFall.act == Act::Fall && !abortTrip.descending && TravelLegs::EndsAfterDescent(abortTrip, aFall),
          "abort descent: without a flying mount it falls and the trip ends");
    Decision const aGround =
        TravelLegs::AbortDescent(abortTrip, FailReason::Landing, {1, 300.0f, 0.0f, 94.0f}, 90.0f, none, true, 120000);
    Check(aGround.act == Act::Done && !abortTrip.descending && TravelLegs::EndsAfterDescent(abortTrip, aGround),
          "abort descent: already on the floor, the trip ends at once");
    Trip abortWalk = StartedTrip(FullRoute());
    Check(TravelLegs::AbortDescent(abortWalk, FailReason::Stuck, up, 90.0f, none, true, 130000).act == Act::Done &&
              !abortWalk.descending,
          "abort descent: a walk leg has no descent, the trip ends at once");
    TravelLegs::StartDescent(abortTrip, up, 90.0f, none, true, 140000);
    Check(!abortTrip.endAfterDescent, "abort descent: a replan's descent (StartDescent) does not end the trip");
    Check(std::string(TravelLegs::ActWord(Act::Descend)) == "descend" &&
              std::string(TravelLegs::ActWord(Act::Fall)) == "fall",
          "descent: the acts' words for the hold line");
}

// Transport legs (WT70c, PLAN 3.21): a ship from pier A (map 0) to pier B (map 1) by the stored crossings of its two
// stops, and an elevator (a car: no window) from its top to its bottom. The harness plays the follower: it issues the
// crossing the rules ask for (CrossIssued), reports the place (NotePlace) and a refused row (NoWayToRow), and feeds
// the passenger check's outcomes
namespace TC = TravelCrossing;
using Passenger = TravelLifecycle::Outcome;

std::uint32_t const SHIP = 164871;
std::uint32_t const LIFT = 4170;
std::uint64_t const VESSEL = 900;  // the ship's guid
std::uint32_t const PERIOD = 480000;
Point const PIER_A = NODES[1];
Point const PIER_B = NODES[3];
Point const SEA_0{0, 2000.0f, 0.0f, 0.0f};
Point const SEA_1{1, 3000.0f, 1000.0f, 0.0f};
Point const LIFT_TOP{0, 500.0f, 500.0f, 50.0f};
Point const LIFT_BOTTOM{0, 500.0f, 500.0f, 10.0f};

TC::Row MakeRow(TC::Kind kind, std::uint8_t seq, TC::Spot dock, TC::Spot deck, float gap, float rise)
{
    TC::Row row;
    row.kind = kind;
    row.seq = seq;
    row.dock = dock;
    row.deck = deck;
    row.gap = gap;
    row.rise = rise;
    return row;
}

TC::Stop MakeStop(std::uint32_t entry, std::uint32_t number, Point pose, float o)
{
    TC::Stop stop;
    stop.entry = entry;
    stop.stop = number;
    stop.mapId = pose.mapId;
    stop.x = pose.x;
    stop.y = pose.y;
    stop.z = pose.z;
    stop.o = o;
    return stop;
}

void Window(TC::Stop& stop, std::uint32_t arriveMs, std::uint32_t departMs)
{
    stop.hasWindow = true;
    stop.arriveMs = arriveMs;
    stop.departMs = departMs;
    stop.periodMs = PERIOD;
}

// Pier A, stop 1: the ship stands at (130, 0, 0), heading 0, from 0 to 60 s of its period. Two boarding rows (a walk,
// then a jump) and one leaving row
TC::Stop StopA()
{
    TC::Stop stop = MakeStop(SHIP, 1, {0, 130.0f, 0.0f, 0.0f}, 0.0f);
    Window(stop, 0, 60000);
    stop.boardCount = 2;
    stop.board[0] = MakeRow(TC::Kind::Walk, 0, {118.0f, 0.0f, 0.0f}, {-10.0f, 0.0f, 1.0f}, 2.0f, 1.0f);
    stop.board[1] = MakeRow(TC::Kind::Jump, 1, {118.0f, 6.0f, 0.0f}, {-10.0f, 6.0f, 0.5f}, 3.0f, 0.5f);
    stop.leaveCount = 1;
    stop.leave[0] = MakeRow(TC::Kind::Walk, 0, {118.0f, -6.0f, 0.0f}, {-10.0f, -6.0f, 1.0f}, 2.0f, 1.0f);
    return stop;
}

// Pier B, stop 2: at (1000, 1040, 0), heading 1.5, from 240 to 300 s. One boarding row and two leaving rows
TC::Stop StopB()
{
    TC::Stop stop = MakeStop(SHIP, 2, {1, 1000.0f, 1040.0f, 0.0f}, 1.5f);
    Window(stop, 240000, 300000);
    stop.boardCount = 1;
    stop.board[0] = MakeRow(TC::Kind::Walk, 0, {1000.0f, 1028.0f, 0.0f}, {-10.0f, 0.0f, 1.0f}, 2.0f, 1.0f);
    stop.leaveCount = 2;
    stop.leave[0] = MakeRow(TC::Kind::Walk, 0, {1000.0f, 1028.0f, 0.0f}, {-10.0f, 0.0f, 1.0f}, 2.0f, 1.0f);
    stop.leave[1] = MakeRow(TC::Kind::Walk, 1, {1006.0f, 1028.0f, 0.0f}, {-10.0f, -6.0f, 1.0f}, 2.0f, 1.0f);
    return stop;
}

// Pier A with a jump as its only boarding row
TC::Stop JumpStop()
{
    TC::Stop stop = StopA();
    stop.boardCount = 1;
    stop.board[0] = MakeRow(TC::Kind::Jump, 0, {118.0f, 0.0f, 0.0f}, {-10.0f, 0.0f, 0.5f}, 3.0f, 0.5f);
    return stop;
}

// An elevator's stop: a car (its spawn 7) without a window, one row each way
TC::Stop LiftStop(std::uint32_t number, Point pose)
{
    TC::Stop stop = MakeStop(LIFT, number, pose, 0.0f);
    stop.guid = 7;
    stop.boardCount = 1;
    stop.board[0] = MakeRow(TC::Kind::Walk, 0, {pose.x - 5.0f, pose.y, pose.z}, {-2.0f, 0.0f, 0.0f}, 1.0f, 0.0f);
    stop.leaveCount = 1;
    stop.leave[0] = stop.board[0];
    return stop;
}

TC::Stop const STOP_A = StopA();
TC::Stop const STOP_B = StopB();
TC::Stop const STOP_J = JumpStop();
TC::Stop const STOP_TOP = LiftStop(1, LIFT_TOP);
TC::Stop const STOP_BOTTOM = LiftStop(2, LIFT_BOTTOM);
Point const DOCK_A0{0, 118.0f, 0.0f, 0.0f};
Point const DOCK_A1{0, 118.0f, 6.0f, 0.0f};
Point const DOCK_AL{0, 118.0f, -6.0f, 0.0f};  // pier A's leaving row
Point const DOCK_B0{1, 1000.0f, 1028.0f, 0.0f};
Point const DOCK_B1{1, 1006.0f, 1028.0f, 0.0f};
TravelLifecycle::Point const DECK_A0{-10.0f, 0.0f, 1.0f};
TravelLifecycle::Point const DECK_AL{-10.0f, -6.0f, 1.0f};
TravelLifecycle::Point const DECK_B0{-10.0f, 0.0f, 1.0f};
TravelLifecycle::Point const DECK_B1{-10.0f, -6.0f, 1.0f};
TravelLifecycle::Point const PLACE{-4.0f, 2.0f, 1.0f};  // the bot's place aboard

Leg ShipLeg()
{
    Leg leg = MakeLeg(LegType::Transport, PIER_A, PIER_B, {1, 3}, 240.0f);
    leg.object = SHIP;
    leg.periodMs = PERIOD;  // the vessel's period from the graph
    leg.crossFrom = 0;
    leg.crossTo = 1;
    return leg;
}

Leg LiftLeg()
{
    Leg leg = MakeLeg(LegType::Transport, LIFT_TOP, LIFT_BOTTOM, {}, 8.6f);
    leg.object = LIFT;
    leg.crossFrom = 0;
    leg.crossTo = 1;
    return leg;
}

// A scan that found the vessel standing at a stop's pose, progressMs into its period
TravelLegs::TransportSight Docked(TC::Stop const& stop, std::uint32_t progressMs)
{
    TravelLegs::TransportSight sight;
    sight.scanned = true;
    sight.found = true;
    sight.at = {stop.mapId, stop.x, stop.y, stop.z};
    sight.o = stop.o;
    sight.progressMs = progressMs;
    sight.periodMs = stop.periodMs;
    sight.guid = VESSEL;
    sight.mesh = true;
    return sight;
}

// A scan that found it under way
TravelLegs::TransportSight UnderWay(Point at, std::uint32_t progressMs = 100000)
{
    TravelLegs::TransportSight sight;
    sight.scanned = true;
    sight.found = true;
    sight.at = at;
    sight.o = 0.7f;
    sight.progressMs = progressMs;
    sight.periodMs = PERIOD;
    sight.guid = VESSEL;
    sight.mesh = true;
    return sight;
}

// A scan that found none on the bot's map
TravelLegs::TransportSight Gone()
{
    TravelLegs::TransportSight sight;
    sight.scanned = true;
    return sight;
}

// Off the vessel, the ship leg's two stop records in view
Observation Seen(Point bot, std::uint32_t nowMs, TravelLegs::TransportSight sight = {})
{
    Observation seen = At(bot, nowMs);
    seen.transport = sight;
    seen.boardAt = &STOP_A;
    seen.leaveAt = &STOP_B;
    return seen;
}

// Aboard the ship, at an offset in its frame
Observation Riding(std::uint32_t nowMs, TravelLifecycle::Point offset, TravelLegs::TransportSight sight = {})
{
    Observation seen = Seen(sight.found ? sight.at : SEA_1, nowMs, sight);
    seen.aboard = SHIP;
    seen.aboardGuid = VESSEL;
    seen.offset = offset;
    return seen;
}

// The get-off's view: aboard, and the record of the stop the vessel stands at (null at none)
Observation GetOff(std::uint32_t nowMs, TravelLifecycle::Point offset, TC::Stop const* at,
                   TravelLegs::TransportSight sight = {})
{
    Observation seen = Riding(nowMs, offset, sight);
    seen.boardAt = nullptr;
    seen.leaveAt = at;
    seen.leaveIndex = at ? at->stop : TC::NO_STOP;
    return seen;
}

Observation With(Observation seen, Passenger outcome)
{
    seen.passengerOutcome = outcome;
    return seen;
}

Observation From(Observation seen, TC::Stop const& stop)
{
    seen.boardAt = &stop;
    return seen;
}

// A bot on its row's point at the stop at the far end of the scan: the stand leaves a step of `seconds` its time
bool StepHasTime(Observation const& seen, float seconds, TC::Direction direction = TC::Direction::Leave)
{
    TC::Stop stop = *seen.leaveAt;
    TC::Row& row = direction == TC::Direction::Leave ? stop.leave[0] : stop.board[0];
    row.gap = seconds * 7.0f;  // at run speed
    row.rise = 0.0f;
    TravelLegs::CrossView view;
    view.nowMs = view.lookMs = seen.nowMs;
    view.looked = true;
    view.stop = &stop;
    view.stopIndex = 1;
    view.direction = direction;
    view.at = TravelLegs::PosedAt(seen.transport, stop) ? 1 : TC::NO_STOP;
    view.progressMs = seen.transport.progressMs;
    view.bot = {stop.mapId, row.dock.x, row.dock.y, row.dock.z};
    view.offset = {row.deck.x, row.deck.y, row.deck.z};
    TravelLegs::Crossing crossing;
    std::vector<TravelLegs::TransportNote> notes;
    return TravelLegs::StepCrossing(crossing, view, notes).word == TravelLegs::CrossWord::Cross;
}

bool Near(Point const& a, Point const& b) { return a.mapId == b.mapId && TravelRoute::Distance(a, b) < 0.01f; }

bool Noted(Trip const& trip, std::size_t index, TravelLegs::TransportEvent event, std::uint32_t entry,
           std::uint32_t amount)
{
    return index < trip.transportNotes.size() && trip.transportNotes[index].event == event &&
           trip.transportNotes[index].entry == entry && trip.transportNotes[index].amount == amount;
}

bool Last(Trip const& trip, TravelLegs::TransportEvent event, std::uint32_t entry, std::uint32_t amount)
{
    return !trip.transportNotes.empty() && Noted(trip, trip.transportNotes.size() - 1, event, entry, amount);
}

// The trip's Transport events in order, by their words
std::string Words(Trip const& trip)
{
    std::string words;
    for (TravelLegs::TransportNote const& note : trip.transportNotes)
    {
        if (!words.empty())
            words += ',';
        words += TravelLegs::TransportSource(note.event);
    }
    return words;
}

// The replan after a failed ride: the record's one entry is the ride's link between its stops (FailureOf)
bool ReplansWithoutRide(Trip& trip, FailReason reason)
{
    FailedAttempts::Record record;
    TravelLegs::Recovery const recovery = Failed(record, trip, reason, PIER_A);
    TravelRoute::Refusals const refused = Refused(record);
    return recovery == TravelLegs::Recovery::Replan && refused.links.size() == 1 && refused.AvoidsEdge(1, 3) &&
           refused.walks.empty();
}

// WT.59: a refused order on a transport leg's approach to its dock point or on a flight leg's walk to its flight
// master (MoveFarTo's typed end, no_walk) writes the walk from the bot's spot to the order's target (Trip::lastTarget)
// beside the leg's own link; a walk leg's no_walk and another reason on a ride write no such walk. The case's checks
// as (passed, name), so that each mutant (one rule broken on purpose) is seen to fail it
std::vector<std::pair<bool, std::string>> OrderWalkCase(OrderWalk orderWalk)
{
    std::vector<std::pair<bool, std::string>> checks;
    auto const refusalsAfter = [orderWalk](Trip const& trip, FailReason reason, Point const& spot)
    {
        FailedAttempts::Record record;
        WriteFailure(record, trip, reason, spot, orderWalk);
        return Refused(record);
    };
    Point const shore{0, 60.0f, 20.0f, 0.0f};
    Trip ship = StartedTrip({ShipLeg()});
    ship.lastTarget = DOCK_A0;
    TravelRoute::Refusals const approach = refusalsAfter(ship, FailReason::NoWalk, shore);
    checks.emplace_back(approach.walks.size() == 1 && approach.AvoidsWalk(shore, DOCK_A0) &&
                            approach.links.size() == 1 && approach.AvoidsEdge(1, 3),
                        "order walk: a refused approach to the dock point refuses that walk beside the ride's link");
    checks.emplace_back(!approach.AvoidsWalk(DOCK_A0, shore), "order walk: the walk is refused in its direction only");
    Point const square{1, 1150.0f, 1020.0f, 0.0f};
    Trip taxi = StartedTrip({MakeLeg(LegType::Flight, NODES[5], NODES[6], {5, 6}, 200.0f, FARE)});
    taxi.lastTarget = NODES[5];
    TravelRoute::Refusals const toMaster = refusalsAfter(taxi, FailReason::NoWalk, square);
    checks.emplace_back(
        toMaster.walks.size() == 1 && toMaster.AvoidsWalk(square, NODES[5]) && toMaster.AvoidsEdge(5, 6),
        "order walk: a refused walk to the flight master refuses that walk beside the taxi path's hop");
    Trip walk = StartedTrip({MakeLeg(LegType::Walk, START, {0, 58.0f, 0.0f, 0.0f}, {}, 10.0f)});
    walk.lastTarget = {0, 300.0f, 300.0f, 0.0f};
    TravelRoute::Refusals const ownWalk = refusalsAfter(walk, FailReason::NoWalk, shore);
    checks.emplace_back(ownWalk.walks.size() == 1 && !ownWalk.AvoidsWalk(shore, walk.lastTarget),
                        "order walk: a walk leg's no_walk refuses only its own walk");
    // A ride's own failure whose cause writes the leg's key (no_exit; a timeout writes only a ride's key anyway)
    TravelRoute::Refusals const back = refusalsAfter(ship, FailReason::NoExit, shore);
    checks.emplace_back(back.walks.empty() && back.links.size() == 1 && back.AvoidsEdge(1, 3),
                        "order walk: a ride's no_exit refuses its link, no walk");
    return checks;
}

// Awareness AS18c (AS.55): a blocked way is a stretch given up: the leg's key in the record (a graph walk's link; a
// walk off the graph from the bot's spot to the piece's end, not from its old start), a replan within MAX_REPLANS
// and then the trip's end `danger`; its words have their rows
void CheckWayBlocked()
{
    Check(std::string(TravelLegs::FailWord(FailReason::WayBlocked)) == "way_blocked" &&
              TravelLegs::FailOutcome(FailReason::WayBlocked) == StatusEnd::Outcome::Danger,
          "way blocked: its word, and a trip it ends ends `danger`");
    FailedAttempts::Failure off;
    off.leg = FailedAttempts::Leg::OffGraphWalk;
    off.walkFrom = {0, 10.0f, 10.0f, 0.0f};
    off.walkTo = {0, 90.0f, 10.0f, 0.0f};
    off.spot = {0, 40.0f, 12.0f, 0.0f};
    FailedAttempts::Failure const blocked = TravelLegs::BlockedFrom(off);
    Check(blocked.walkFrom.X == 40.0f && blocked.walkFrom.Y == 12.0f && blocked.walkTo.X == 90.0f,
          "way blocked: a walk off the graph is keyed from the bot's spot to the piece's end");
    FailedAttempts::Failure link;
    link.leg = FailedAttempts::Leg::GraphWalk;
    link.fromNode = 1;
    link.toNode = 2;
    link.walkFrom = {0, 1.0f, 1.0f, 0.0f};
    link.spot = {0, 40.0f, 12.0f, 0.0f};
    FailedAttempts::Failure const kept = TravelLegs::BlockedFrom(link);
    Check(kept.fromNode == 1 && kept.toNode == 2 && kept.walkFrom.X == 1.0f,
          "way blocked: a graph walk keeps its link (the mutant that keys every walk from the spot is killed)");
    Trip trip = StartedTrip(FullRoute());
    Check(Go(trip, At(NODES[1], 2000), NodeAt).act == Act::Walk, "way blocked: the walk heads on along its link");
    FailedAttempts::Record record;
    Check(Failed(record, trip, FailReason::WayBlocked) == TravelLegs::Recovery::Replan &&
              Refused(record).AvoidsEdge(1, 2),
          "way blocked: replan 1 of 3; the record refuses the link to the next route");
    for (int replan = 2; replan <= TravelLegs::MAX_REPLANS; ++replan)
        Check(TravelLegs::AfterFailure(trip, FailReason::WayBlocked) == TravelLegs::Recovery::Replan,
              "way blocked: replan " + std::to_string(replan) + " of 3");
    Check(TravelLegs::AfterFailure(trip, FailReason::WayBlocked) == TravelLegs::Recovery::Abort,
          "way blocked: the fourth blocked way ends the trip");
}

void CheckRefusedOrderWalk()
{
    for (auto const& [ok, name] : OrderWalkCase(TravelLegs::RefusedOrderWalk))
        Check(ok, name);
    using MaybeWalk = std::optional<FailedAttempts::Failure>;
    struct Mutant
    {
        char const* name;
        OrderWalk orderWalk;
    };
    Mutant const mutants[] = {
        {"mutant killed: a refused order writes no walk",
         [](Trip const&, FailReason, Point const&) -> MaybeWalk { return std::nullopt; }},
        {"mutant killed: the walk written from the order's target to the spot",
         [](Trip const& trip, FailReason reason, Point const& spot) -> MaybeWalk
         {
             MaybeWalk walk = TravelLegs::RefusedOrderWalk(trip, reason, spot);
             if (walk)
                 std::swap(walk->walkFrom, walk->walkTo);
             return walk;
         }},
        {"mutant killed: a walk leg's no_walk writes the order's walk too",
         [](Trip const& trip, FailReason reason, Point const& spot) -> MaybeWalk
         {
             Trip ride = trip;
             if (ride.legIdx < ride.legs.size())
                 ride.legs[ride.legIdx].type = LegType::Transport;
             return TravelLegs::RefusedOrderWalk(ride, reason, spot);
         }},
        {"mutant killed: every failure of a ride or flight writes the order's walk",
         [](Trip const& trip, FailReason, Point const& spot) -> MaybeWalk
         { return TravelLegs::RefusedOrderWalk(trip, FailReason::NoWalk, spot); }},
    };
    for (Mutant const& mutant : mutants)
    {
        bool killed = false;
        for (auto const& [ok, name] : OrderWalkCase(mutant.orderWalk))
            killed = killed || !ok;
        Check(killed, mutant.name);
    }
}

// PA33: a trip's third death ends it and writes the place of its goal (cause trip_deaths), whatever its leg is: a ride,
// a taxi or a local piece writes no entry of its own for a death, and a trip between routes has no leg. The case's
// checks as (passed, name), so that each mutant (one rule broken on purpose) is seen to fail it
using TripEnd = std::optional<std::pair<std::string_view, FailedAttempts::Failure>> (*)(Trip const&, FailReason,
                                                                                        Point const&, Point const&);

std::vector<std::pair<bool, std::string>> TripDeathsCase(TripEnd end)
{
    std::vector<std::pair<bool, std::string>> checks;
    auto const endOf = [end](Trip trip, std::uint32_t deaths, std::uint32_t writes = 1)
    {
        trip.deaths = deaths;
        FailedAttempts::Record record;
        for (std::uint32_t i = 0; i < writes; ++i)
            if (auto const written = end(trip, FailReason::Death, GOAL, START))
                FailedAttempts::NoteFailure(record, written->first, written->second, RECORD_NOW_MS, RECORD_BASE_MS);
        return record;
    };
    auto const goalOnly = [](FailedAttempts::Record const& record)
    {
        TravelRoute::Refusals const refused = Refused(record);
        return record.count == 1 && refused.places.size() == 1 && refused.places[0].x == GOAL.x &&
               refused.places[0].y == GOAL.y && refused.links.empty() && refused.walks.empty();
    };
    Trip const none;
    Trip const walk = StartedTrip(FullRoute());
    Trip const offGraph = StartedTrip({MakeLeg(LegType::Walk, START, {0, 58.0f, 0.0f, 0.0f}, {}, 10.0f)});
    Trip const ride = StartedTrip({ShipLeg()});
    Trip const taxi = StartedTrip({MakeLeg(LegType::Flight, NODES[5], NODES[6], {5, 6}, 200.0f, FARE)});
    checks.emplace_back(goalOnly(endOf(walk, 3)),
                        "trip deaths: the third death on a graph walk writes the goal's place");
    checks.emplace_back(goalOnly(endOf(offGraph, 3)), "trip deaths: on a walk off the graph the goal's place");
    checks.emplace_back(goalOnly(endOf(ride, 3)),
                        "trip deaths: on a ride the goal's place (the leg's own entry is none)");
    checks.emplace_back(goalOnly(endOf(taxi, 3)), "trip deaths: on a taxi the goal's place");
    checks.emplace_back(goalOnly(endOf(none, 3)), "trip deaths: between routes, with no leg, the goal's place");
    checks.emplace_back(endOf(walk, 2).count == 0, "trip deaths: two deaths write nothing");
    checks.emplace_back(goalOnly(endOf(walk, 4)), "trip deaths: a fourth death before the tick is the same end");
    checks.emplace_back(goalOnly(endOf(walk, 4, 2)), "trip deaths: written twice, one entry");
    return checks;
}

std::optional<std::pair<std::string_view, FailedAttempts::Failure>> RealTripEnd(Trip const& trip, FailReason reason,
                                                                                Point const& goal, Point const& spot)
{
    if (auto const failure = TravelLegs::TripDeathsFailure(trip, reason, goal, spot))
        return std::make_pair(std::string_view(TravelLegs::TRIP_DEATHS_WORD), *failure);
    return std::nullopt;
}

void CheckTripDeaths()
{
    using TravelLegs::Recovery;
    using MaybeEnd = std::optional<std::pair<std::string_view, FailedAttempts::Failure>>;
    TripEnd const real = RealTripEnd;
    for (auto const& [ok, name] : TripDeathsCase(real))
        Check(ok, name);
    Trip trip = StartedTrip(FullRoute());
    trip.deaths = 3;
    Check(TravelLegs::EndsOnDeaths(trip) && TravelLegs::AfterFailure(trip, FailReason::Death) == Recovery::Abort,
          "trip deaths: the third death ends the trip as death");
    trip.deaths = 2;
    Check(!TravelLegs::EndsOnDeaths(trip), "trip deaths: two do not");
    struct Mutant
    {
        char const* name;
        TripEnd end;
    };
    Mutant const mutants[] = {
        {"mutant killed: the end writes no goal entry",
         [](Trip const&, FailReason, Point const&, Point const&) -> MaybeEnd { return std::nullopt; }},
        {"mutant killed: the end keys the leg's link or walk, as a death did before",
         [](Trip const& trip, FailReason, Point const& goal, Point const& spot) -> MaybeEnd
         {
             return trip.deaths >= TravelLegs::TRIP_DEATHS
                        ? MaybeEnd(std::make_pair(std::string_view("death"), TravelLegs::FailureOf(trip, goal, spot)))
                        : MaybeEnd();
         }},
        {"mutant killed: the end waits for the fourth death",
         [](Trip const& trip, FailReason reason, Point const& goal, Point const& spot) -> MaybeEnd
         {
             Trip later = trip;
             later.deaths = trip.deaths > TravelLegs::TRIP_DEATHS ? trip.deaths : 0;
             return RealTripEnd(later, reason, goal, spot);
         }},
        {"mutant killed: the end fires at the second death",
         [](Trip const& trip, FailReason reason, Point const& goal, Point const& spot) -> MaybeEnd
         {
             Trip sooner = trip;
             sooner.deaths = trip.deaths >= TravelLegs::LEG_DEATHS ? TravelLegs::TRIP_DEATHS : 0;
             return RealTripEnd(sooner, reason, goal, spot);
         }},
        {"mutant killed: a trip between routes writes nothing",
         [](Trip const& trip, FailReason reason, Point const& goal, Point const& spot) -> MaybeEnd
         { return trip.legs.empty() ? MaybeEnd() : RealTripEnd(trip, reason, goal, spot); }},
    };
    for (Mutant const& mutant : mutants)
    {
        bool killed = false;
        for (auto const& [ok, name] : TripDeathsCase(mutant.end))
            killed = killed || !ok;
        Check(killed, mutant.name);
    }
}

// PA56: a trip that ends sick after three or more deaths writes its goal's place (cause trip_deaths), as the third
// death's end would have: the sick end ran instead (no follower tick between the deaths). The case's checks as
// (passed, name), so that each mutant is seen to fail it
using SickWrite = std::optional<std::pair<std::string_view, FailedAttempts::Failure>>;
using SickEnd = SickWrite (*)(Trip const&, Point const&, Point const&);

std::vector<std::pair<bool, std::string>> SickEndCase(SickEnd end)
{
    std::vector<std::pair<bool, std::string>> checks;
    auto const endOf = [end](Trip trip, std::uint32_t deaths)
    {
        trip.deaths = deaths;
        FailedAttempts::Record record;
        if (auto const written = end(trip, GOAL, START))
            FailedAttempts::NoteFailure(record, written->first, written->second, RECORD_NOW_MS, RECORD_BASE_MS);
        return record;
    };
    auto const goalOnly = [](FailedAttempts::Record const& record)
    {
        TravelRoute::Refusals const refused = Refused(record);
        return record.count == 1 && refused.places.size() == 1 && refused.places[0].x == GOAL.x &&
               refused.places[0].y == GOAL.y && refused.links.empty() && refused.walks.empty();
    };
    Trip const walk = StartedTrip(FullRoute());
    Trip const ride = StartedTrip({ShipLeg()});
    checks.emplace_back(goalOnly(endOf(walk, 3)), "sick end: after three deaths on a walk the goal's place");
    checks.emplace_back(goalOnly(endOf(walk, 5)), "sick end: after five deaths the goal's place");
    checks.emplace_back(goalOnly(endOf(ride, 4)), "sick end: on a ride the goal's place");
    checks.emplace_back(goalOnly(endOf(Trip{}, 3)), "sick end: between routes the goal's place");
    checks.emplace_back(endOf(walk, 2).count == 0, "sick end: after two deaths nothing");
    checks.emplace_back(endOf(walk, 0).count == 0,
                        "sick end: sick from an earlier trip, no death on this one: nothing");
    return checks;
}

SickWrite RealSickEnd(Trip const& trip, Point const& goal, Point const& spot)
{
    if (auto const failure = TravelLegs::SickEndFailure(trip, goal, spot))
        return std::make_pair(std::string_view(TravelLegs::TRIP_DEATHS_WORD), *failure);
    return std::nullopt;
}

void CheckSickEnd()
{
    for (auto const& [ok, name] : SickEndCase(RealSickEnd))
        Check(ok, name);
    struct Mutant
    {
        char const* name;
        SickEnd end;
    };
    Mutant const mutants[] = {
        {"mutant killed: the sick end writes nothing (before PA56)",
         [](Trip const&, Point const&, Point const&) -> SickWrite { return std::nullopt; }},
        {"mutant killed: the sick end writes at any death",
         [](Trip const& trip, Point const& goal, Point const& spot) -> SickWrite
         {
             Trip any = trip;
             any.deaths = trip.deaths ? TravelLegs::TRIP_DEATHS : 0;
             return RealSickEnd(any, goal, spot);
         }},
        {"mutant killed: the sick end writes at every sick end",
         [](Trip const& trip, Point const& goal, Point const& spot) -> SickWrite
         {
             Trip any = trip;
             any.deaths = TravelLegs::TRIP_DEATHS;
             return RealSickEnd(any, goal, spot);
         }},
        {"mutant killed: the sick end writes under its own word sick (a cause with no target)",
         [](Trip const& trip, Point const& goal, Point const& spot) -> SickWrite
         {
             auto const failure = TravelLegs::SickEndFailure(trip, goal, spot);
             return failure ? SickWrite(std::make_pair(std::string_view("sick"), *failure)) : SickWrite();
         }},
    };
    for (Mutant const& mutant : mutants)
    {
        bool killed = false;
        for (auto const& [ok, name] : SickEndCase(mutant.end))
            killed = killed || !ok;
        Check(killed, mutant.name);
    }
}

// PA56: a trip's start rows, each once: the goal at the first answer (a route or none), the Travel start event at the
// first route. A trip's answers in order (true: a route of 0 s, the case that wrote twice; false: none); counts the
// rows as the world log would hold them. The case's checks as (passed, name), so that each mutant is seen to fail it
using StartRule = TravelLegs::StartRows (*)(Trip&, bool routed, float& estimate);

std::vector<std::pair<bool, std::string>> StartRowsCase(StartRule rule)
{
    std::vector<std::pair<bool, std::string>> checks;
    auto const rows = [rule](std::vector<bool> const& answers)
    {
        Trip trip;
        float estimate = 0.0f;
        std::pair<int, int> written{0, 0};  // goal rows, start events
        for (bool const routed : answers)
        {
            TravelLegs::StartRows const taken = rule(trip, routed, estimate);
            written.first += taken.goal ? 1 : 0;
            written.second += taken.event ? 1 : 0;
        }
        return written;
    };
    checks.emplace_back(rows({true, true, true}) == std::make_pair(1, 1),
                        "start rows: a trip of 0 s routes replanned twice writes one goal and one start "
                        "(travel_duplicate_starts 0)");
    checks.emplace_back(rows({false}) == std::make_pair(1, 0),
                        "start rows: a trip refused at its first ask has its goal and no start event");
    checks.emplace_back(rows({false, true, false, true}) == std::make_pair(1, 1),
                        "start rows: none, then a route: one goal, one start");
    checks.emplace_back(rows({}) == std::make_pair(0, 0), "start rows: no answer yet, no rows");
    // PB10: the trip's end asks again with routed false (NoteUnanswered)
    checks.emplace_back(rows({false}) == std::make_pair(1, 0), "start rows: ended with no answer: one goal, no start");
    checks.emplace_back(rows({false, false}) == std::make_pair(1, 0), "start rows: none, then ended: one goal");
    checks.emplace_back(rows({true, false}) == std::make_pair(1, 1),
                        "start rows: routed, then ended: one goal, one start");
    return checks;
}

TravelLegs::StartRows RealStartRows(Trip& trip, bool routed, float&) { return TravelLegs::TakeStartRows(trip, routed); }

void CheckStartRows()
{
    for (auto const& [ok, name] : StartRowsCase(RealStartRows))
        Check(ok, name);
    struct Mutant
    {
        char const* name;
        StartRule rule;
    };
    Mutant const mutants[] = {
        // The rule before PA56: both rows at a route while the estimate is 0 s, nothing at none
        {"mutant killed: the estimate decides the start (a route of 0 s writes it again)",
         [](Trip&, bool routed, float& estimate) -> TravelLegs::StartRows
         {
             TravelLegs::StartRows rows;
             rows.goal = rows.event = routed && estimate <= 0.0f;
             if (rows.event)
                 estimate = 0.0f;  // the route's seconds
             return rows;
         }},
        {"mutant killed: the goal only with a route",
         [](Trip& trip, bool routed, float&) -> TravelLegs::StartRows
         {
             TravelLegs::StartRows rows = routed ? TravelLegs::TakeStartRows(trip, true) : TravelLegs::StartRows{};
             return rows;
         }},
        {"mutant killed: the start event at none too",
         [](Trip& trip, bool, float&) -> TravelLegs::StartRows { return TravelLegs::TakeStartRows(trip, true); }},
    };
    for (Mutant const& mutant : mutants)
    {
        bool killed = false;
        for (auto const& [ok, name] : StartRowsCase(mutant.rule))
            killed = killed || !ok;
        Check(killed, mutant.name);
    }
    // PA56: a walk off the graph that fails on the leg's first piece began at the bot's spot (startSide, the record's
    // start refusal); on a later piece it began at a node; an order's walk from the bot always did
    Trip offGraph = StartedTrip({MakeLeg(LegType::Walk, START, {0, 58.0f, 0.0f, 0.0f}, {}, 10.0f)});
    FailedAttempts::Failure const first = TravelLegs::FailureOf(offGraph, GOAL, START);
    Trip walk = StartedTrip({MakeLeg(LegType::Walk, NODES[3], GOAL, {3, 4}, 30.0f)});
    walk.next = static_cast<std::uint32_t>(walk.waypoints.size()) - 1;
    FailedAttempts::Failure const last = TravelLegs::FailureOf(walk, GOAL, START);
    Check(first.leg == FailedAttempts::Leg::OffGraphWalk && first.startSide,
          "start side: the first piece's walk off the graph began at the bot's spot");
    Check(last.leg == FailedAttempts::Leg::OffGraphWalk && !last.startSide,
          "start side: the last piece's walk began at a node, not the bot's spot");
}

// On row 0's dock point of pier A at 3 s, the ship not in sight: attempt, waits
Trip AtDock()
{
    Trip trip = StartedTrip({ShipLeg(), MakeLeg(LegType::Walk, PIER_B, NODES[4], {3, 4}, 15.0f)});
    Step(trip, Seen(DOCK_A0, 3000, Gone()));
    return trip;
}

// ... the ship stands at pier A at 10 s, 10 s into its window: the follower issues the crossing by row 0
Trip Crossing()
{
    Trip trip = AtDock();
    Observation const seen = Seen(DOCK_A0, 10000, Docked(STOP_A, 10000));
    Step(trip, seen);
    TravelLegs::CrossIssued(trip, seen);
    return trip;
}

// ... boarded at 12 s (and the place taken)
Trip Aboard(bool placed = true)
{
    Trip trip = Crossing();
    Step(trip, With(Riding(12000, DECK_A0, Docked(STOP_A, 12000)), Passenger::Boarded));
    if (placed)
        TravelLegs::NotePlace(trip, true);
    return trip;
}

// Case 1: a walk row boards, the bot rides, takes its place and leaves by the far stop's row
void CheckCrossing()
{
    using TravelLegs::Boarding;
    using TravelLegs::CrossUnderWay;
    using TravelLegs::RowNow;
    using TravelLegs::RowRef;
    using TravelLegs::TransportEvent;

    Trip trip = StartedTrip({ShipLeg(), MakeLeg(LegType::Walk, PIER_B, NODES[4], {3, 4}, 15.0f)});
    Decision const approach = Step(trip, Seen({0, 70.0f, 0.0f, 0.0f}, 2000));
    Check(approach.act == Act::Walk && Near(approach.target, DOCK_A0) && trip.boarding == Boarding::Approach,
          "case 1: walks to the first boarding row's dock point");
    Check(Step(trip, Seen({0, 116.5f, 0.0f, 0.0f}, 2500)).act == Act::Walk && trip.transportNotes.empty(),
          "case 1: 1.5 yd from the dock point is not on it");
    Check(Step(trip, Seen(DOCK_A0, 3000, Gone())).act == Act::Wait && trip.boarding == Boarding::Wait &&
              Words(trip) == "attempt" && Noted(trip, 0, TransportEvent::Attempt, SHIP, 2),
          "case 1: on the dock point: attempt (2 s walk), waits");
    Check(Step(trip, Seen(DOCK_A0, 9000, UnderWay(SEA_0))).act == Act::Wait && trip.boarding == Boarding::Wait,
          "case 1: the ship under way: waits");
    Observation const docked = Seen(DOCK_A0, 10000, Docked(STOP_A, 10000));
    Decision const board = Step(trip, docked);
    RowRef const first = RowNow(trip, docked);
    Check(board.act == Act::Board && Near(board.target, DOCK_A0) && trip.boarding == Boarding::Board &&
              first.stop == &STOP_A && first.direction == TC::Direction::Board && first.index == 0 &&
              first.Get() == &STOP_A.board[0] && Words(trip) == "attempt",
          "case 1: the ship stands at the stop's pose with time for the row: board by row 0");
    TravelLegs::CrossIssued(trip, docked);
    Check(CrossUnderWay(trip) && Noted(trip, 1, TransportEvent::Cross, SHIP, 100),
          "case 1: the crossing issued: cross (stop 1, boarding, row 0)");
    Check(Step(trip, Seen(DOCK_A0, 10500)).act == Act::Board && trip.transportNotes.size() == 2,
          "case 1: the crossing under way: nothing new");
    Decision const ride = Step(trip, With(Riding(12000, DECK_A0, Docked(STOP_A, 12000)), Passenger::Boarded));
    Check(ride.act == Act::Stand && trip.boarding == Boarding::Ride && trip.passengerGuid == VESSEL &&
              !CrossUnderWay(trip) && Noted(trip, 2, TransportEvent::Crossed, SHIP, 100) &&
              Noted(trip, 3, TransportEvent::Boarded, SHIP, 9),
          "case 1: the passenger check's boarding: crossed, boarded (9 s waited), the place is asked for");
    TravelLegs::NotePlace(trip, true);
    Check(Noted(trip, 4, TransportEvent::Place, SHIP, 1) && Step(trip, Riding(13000, PLACE)).act == Act::Wait,
          "case 1: the place taken: place 1, then the bot stays");
    Check(Step(trip, Riding(100000, PLACE, UnderWay(SEA_1))).act == Act::Wait && trip.boarding == Boarding::Ride &&
              trip.transportNotes.size() == 5,
          "case 1: under way: rides");
    Observation const farStop = Riding(250000, PLACE, Docked(STOP_B, 250000));
    Decision const deck = Step(trip, farStop);
    RowRef const leaveRow = RowNow(trip, farStop);
    Check(
        deck.act == Act::Deck && Near(deck.target, DOCK_B0) && trip.boarding == Boarding::Leave &&
            Noted(trip, 5, TransportEvent::Leave, SHIP, 238) && leaveRow.stop == &STOP_B &&
            leaveRow.direction == TC::Direction::Leave && leaveRow.index == 0,
        "case 1: the ship stands at the far stop: leave (238 s aboard), the deck walk to the leaving row's deck point");
    Check(Step(trip, Riding(251000, {-10.0f, 0.6f, 1.0f})).act == Act::Deck &&
              Step(trip, Riding(251500, {-10.0f, 0.4f, 1.0f})).act == Act::Disembark,
          "case 1: on the deck point within 0.5 yd of the bot's own offset");
    Observation const atRow = Riding(252000, DECK_B0);
    Decision const leave = Step(trip, atRow);
    Check(leave.act == Act::Disembark && Near(leave.target, DOCK_B0), "case 1: crosses by the leaving row");
    TravelLegs::CrossIssued(trip, atRow);
    Check(Noted(trip, 6, TransportEvent::Cross, SHIP, 210) && Step(trip, atRow).act == Act::Disembark,
          "case 1: cross (stop 2, leaving, row 0), under way");
    Trip onward = trip;
    Decision const done = Step(trip, With(Seen(DOCK_B0, 254000), Passenger::Exited));
    Check(done.act == Act::Done && Words(trip) == "attempt,cross,crossed,boarded,place,leave,cross,crossed,arrived" &&
              Noted(trip, 7, TransportEvent::Crossed, SHIP, 210) && Noted(trip, 8, TransportEvent::Arrived, SHIP, 242),
          "case 1: the passenger check's exit: crossed, arrived (242 s aboard), the leg is done");
    Decision const next = Go(onward, With(Seen(DOCK_B0, 254000), Passenger::Exited), NodeAt);
    Check(next.act == Act::Walk && onward.legIdx == 1 && onward.crossing.row == 0 && !CrossUnderWay(onward),
          "case 1: the next leg starts");
}

// The tick's observation is of the leg it was taken on (the glue reads the stop records and the scan for that leg): a
// walk that ends before a ship leg hands the leg to the next tick, and the ship leg never reads "no crossing" from
// the walk's empty observation (WT70c's first run: every ride after a walk failed so)
void CheckLegHandOver()
{
    Trip trip = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 30.0f), ShipLeg()});
    Point bot = NODES[0];
    std::uint32_t nowMs = 1000;
    Decision last{Act::Walk, bot, FailReason::None};
    for (int tick = 0; tick < 6 && trip.legIdx == 0; ++tick)
    {
        nowMs += 1000;
        last = Go(trip, At(bot, nowMs), NodeAt);  // a walk's observation: no stop records, no scan
        if (last.act == Act::Walk)
            bot = last.target;
    }
    Check(trip.legIdx == 1 && last.act == Act::Wait && trip.transportNotes.empty() &&
              trip.boarding == TravelLegs::Boarding::Approach,
          "hand-over: the walk's last tick starts the ship leg and waits, nothing noted");
    Decision const first = Go(trip, Seen(bot, nowMs + 1000), NodeAt);
    Check(first.act == Act::Walk && Near(first.target, DOCK_A0) && Words(trip).find("no_crossing") == std::string::npos,
          "hand-over: the ship leg's first step has its own records: the approach to the row's dock point");
}

// The stand test (PLAN 3.21 (4)) and the crossing's time (5)
void CheckStandTest()
{
    using TravelLegs::Boarding;
    using TravelLegs::StandLeftMs;
    auto const scan = [](Trip& trip, TC::Stop const& stop, TravelLegs::TransportSight sight, std::uint32_t nowMs)
    { TravelLegs::NoteScan(trip, From(Seen(SEA_0, nowMs, sight), stop)); };
    auto const stood = [](Trip const& trip, TC::Stop const& stop)
    { return StandLeftMs(trip, stop, trip.sightMs) >= 0; };

    // A ship: at the pose, inside the stop's window; the time left counts down between scans
    Trip trip = StartedTrip({ShipLeg()});
    TravelLegs::TurnTo(trip.crossing, TravelLegs::CrossFor::Trip, 0, TC::Direction::Board);
    scan(trip, STOP_A, Docked(STOP_A, 10000), 5000);
    Check(StandLeftMs(trip, STOP_A, 5000) == 50000 && StandLeftMs(trip, STOP_A, 5800) == 49200 && stood(trip, STOP_A),
          "stand test: 10 s into a 60 s window: 50 s left, less the time since the scan");
    Check(StandLeftMs(trip, STOP_B, 5000) < 0 && !stood(trip, STOP_B), "stand test: not at another stop's pose");
    TravelLegs::TransportSight off = Docked(STOP_A, 10000);
    off.at.x += 0.3f;
    scan(trip, STOP_A, off, 6000);
    Check(!stood(trip, STOP_A), "stand test: 0.3 yd off the stored pose is not at it");
    TravelLegs::TransportSight turned = Docked(STOP_A, 10000);
    turned.o += 0.02f;
    scan(trip, STOP_A, turned, 7000);
    Check(!stood(trip, STOP_A), "stand test: a heading 0.02 rad off the stored one is not at it");
    scan(trip, STOP_A, Docked(STOP_A, 70000), 8000);
    Check(StandLeftMs(trip, STOP_A, 8000) < 0 && !stood(trip, STOP_A),
          "stand test: at the pose outside the stop's window: under way");
    // A window across the period's end: from 470 s to 20 s of 480 s
    TC::Stop wrap = STOP_A;
    wrap.arriveMs = 470000;
    wrap.departMs = 20000;
    scan(trip, wrap, Docked(wrap, 475000), 9000);
    Check(StandLeftMs(trip, wrap, 9000) == 25000, "stand test: a wrapping window, before the period's end: 25 s left");
    scan(trip, wrap, Docked(wrap, 10000), 10000);
    Check(StandLeftMs(trip, wrap, 10000) == 10000, "stand test: a wrapping window, after the period's end: 10 s left");
    scan(trip, wrap, Docked(wrap, 30000), 11000);
    Check(!stood(trip, wrap), "stand test: past a wrapping window");

    // The crossing's time: a walk at run speed; a jump in its own time after the run-up at the jump's speed
    TC::Move const walk = TC::MoveOf(STOP_A.board[0], TC::Direction::Board, 0.1f);
    Check(!walk.jump && !walk.runUp && walk.speed == 0.0f && std::fabs(walk.seconds - 0.3194f) < 0.001f,
          "crossing: a walk of 2.24 yd takes 0.32 s; a start within 0.2 yd of the first point leaves it out");
    TC::Move const jump = TC::MoveOf(STOP_J.board[0], TC::Direction::Board, 0.5f);
    Check(jump.jump && jump.runUp && std::fabs(jump.speed - 4.0188f) < 0.01f &&
              std::fabs(jump.startSeconds - 0.1244f) < 0.001f && std::fabs(jump.seconds - 0.8812f) < 0.001f &&
              std::fabs(jump.amplitude - 1.3810f) < 0.001f,
          "crossing: a jump up 0.5 yd over 3 yd: 0.757 s in the air at 4.02 yd/s, after a run-up of 0.124 s");
    TC::Move const down = TC::MoveOf(STOP_J.board[0], TC::Direction::Leave, 0.0f);
    Check(down.jump && std::fabs(down.seconds - 0.8839f) < 0.001f && down.startSeconds == 0.0f,
          "crossing: the same row leaving is a jump down 0.5 yd: 0.884 s");
    Check(!TC::MoveOf(TC::Kind::Jump, 0.0f, 0.0f, 0.1f).jump, "crossing: a jump no longer than 0.2 yd is a step");

    // The time test at the dock: the jump's 757 ms plus CROSS_SLACK_MS (500)
    Trip late = StartedTrip({ShipLeg()});
    Step(late, From(Seen(DOCK_A0, 3000, Gone()), STOP_J));
    Check(Step(late, From(Seen(DOCK_A0, 58800, Docked(STOP_J, 58800)), STOP_J)).act == Act::Wait &&
              late.boarding == Boarding::Wait,
          "stand test: 1.2 s left at the stop: no crossing starts");
    Check(Step(late, From(Seen(DOCK_A0, 538700, Docked(STOP_J, 58700)), STOP_J)).act == Act::Board &&
              late.boarding == Boarding::Board,
          "stand test: 1.3 s left: the jump starts");

    // A car has no window: it stands when the scan before saw it at the pose as well
    auto const lift = [](Point bot, std::uint32_t nowMs, TravelLegs::TransportSight sight)
    {
        Observation seen = At(bot, nowMs);
        seen.transport = sight;
        seen.boardAt = &STOP_TOP;
        seen.leaveAt = &STOP_BOTTOM;
        return seen;
    };
    Point const liftDock{0, 495.0f, 500.0f, 50.0f};
    Trip car = StartedTrip({LiftLeg()});
    Check(Step(car, lift(liftDock, 2000, Docked(STOP_TOP, 0))).act == Act::Wait && car.boarding == Boarding::Wait,
          "stand test: a car at the pose on one scan: not yet standing");
    Check(Step(car, lift(liftDock, 2500, {})).act == Act::Wait, "stand test: between scans: no second sight");
    Trip passing = car;
    Check(Step(car, lift(liftDock, 3000, Docked(STOP_TOP, 0))).act == Act::Board && car.boarding == Boarding::Board,
          "stand test: at the pose on the next scan as well: it stands");
    Step(passing, lift(liftDock, 3000, UnderWay({0, 500.0f, 500.0f, 30.0f})));
    Check(Step(passing, lift(liftDock, 4000, Docked(STOP_TOP, 0))).act == Act::Wait &&
              Step(passing, lift(liftDock, 5000, Docked(STOP_TOP, 0))).act == Act::Board,
          "stand test: a scan off the pose starts the count anew");
}

// Case 3: the vessel leaves during a boarding walk (stopped by the passenger check) and during a jump (it runs out)
void CheckCutCrossing()
{
    using TravelLegs::Boarding;
    using TravelLegs::CrossUnderWay;
    using TravelLegs::TransportEvent;

    Point const gangway{0, 119.5f, 0.0f, 0.3f};
    Trip trip = Crossing();
    Decision const cut = Step(trip, With(Seen(gangway, 11000, UnderWay(SEA_0)), Passenger::Cancelled));
    Check(cut.act == Act::Wait && trip.boarding == Boarding::Board && !CrossUnderWay(trip) &&
              Words(trip) == "attempt,cross,cross_cut" && Last(trip, TransportEvent::CrossCut, SHIP, 100) &&
              trip.crossing.row == 0,
          "case 3: the ship left under the walk: cross_cut, the row is not spent");
    Check(Step(trip, Seen(gangway, 13499)).act == Act::Wait && trip.transportNotes.size() == 3,
          "case 3: within the grace: no miss yet");
    Check(Step(trip, Seen(gangway, 13500)).act == Act::Wait && trip.boarding == Boarding::Wait &&
              Last(trip, TransportEvent::Missed, SHIP, 1) && trip.misses == 1,
          "case 3: 2.5 s after it left: missed, waits");
    Decision const back = Step(trip, Seen(gangway, 14000));
    Check(back.act == Act::Walk && Near(back.target, DOCK_A0) && trip.boarding == Boarding::Approach,
          "case 3: off the dock point: walks back to it");
    Check(Step(trip, Seen(DOCK_A0, 15000)).act == Act::Wait && trip.boarding == Boarding::Wait &&
              trip.transportNotes.size() == 4,
          "case 3: on the dock point again: waits, no second attempt");
    Observation const again = Seen(DOCK_A0, 490000, Docked(STOP_A, 10000));
    Check(Step(trip, again).act == Act::Board && TravelLegs::RowNow(trip, again).index == 0,
          "case 3: the next docking: the same row");

    // A jump is not stopped in the air: its outcome comes when it ran out, and the verdict waits for a scan
    Trip jump = StartedTrip({ShipLeg()});
    Step(jump, From(Seen(DOCK_A0, 3000, Gone()), STOP_J));
    Observation const start = From(Seen(DOCK_A0, 10000, Docked(STOP_J, 10000)), STOP_J);
    Check(Step(jump, start).act == Act::Board, "case 3: the jump row: board");
    TravelLegs::CrossIssued(jump, start);
    Check(Step(jump, From(Seen(DOCK_A0, 10500, UnderWay(SEA_0)), STOP_J)).act == Act::Board && CrossUnderWay(jump) &&
              Words(jump) == "attempt,cross",
          "case 3: the ship leaves under the jump: the jump runs on");
    Check(Step(jump, With(From(Seen(DOCK_A0, 10900), STOP_J), Passenger::Cancelled)).act == Act::Wait &&
              !CrossUnderWay(jump) && Words(jump) == "attempt,cross",
          "case 3: it ran out without a boarding: no verdict before a scan");
    Check(Step(jump, From(Seen(DOCK_A0, 11500, UnderWay(SEA_0)), STOP_J)).act == Act::Wait &&
              Words(jump) == "attempt,cross,cross_cut" && jump.crossing.row == 0,
          "case 3: the scan saw the ship gone: cross_cut");
    Check(Step(jump, From(Seen(DOCK_A0, 14000), STOP_J)).act == Act::Wait &&
              Last(jump, TransportEvent::Missed, SHIP, 1) && jump.boarding == Boarding::Wait,
          "case 3: then missed, and the same row at the next docking");
}

// Cases 4 and 7: a row fails while the vessel stands (cancelled, or no outcome within CROSS_MAX_MS): the next row; all
// spent: crossing_failed, the ride's edge is left out and the trip replans
void CheckFailedRows()
{
    using TravelLegs::Boarding;
    using TravelLegs::CrossUnderWay;
    using TravelLegs::Recovery;
    using TravelLegs::TransportEvent;

    Trip trip = Crossing();
    Decision const spent = Step(trip, With(Seen(DOCK_A0, 11000, Docked(STOP_A, 11000)), Passenger::Cancelled));
    Check(spent.act == Act::Walk && Near(spent.target, DOCK_A1) && trip.boarding == Boarding::Approach &&
              trip.crossing.row == 1 && Last(trip, TransportEvent::CrossFailed, SHIP, 100),
          "case 4: cancelled while the ship stands: cross_failed, row 0 is spent, on to row 1's dock point");
    Observation const second = Seen(DOCK_A1, 12000);
    Decision const board = Step(trip, second);
    Check(board.act == Act::Board && Near(board.target, DOCK_A1) && TravelLegs::RowNow(trip, second).index == 1 &&
              trip.transportNotes.size() == 3,
          "case 4: on row 1's dock point with the ship still there: board by it, no second attempt");
    TravelLegs::CrossIssued(trip, second);
    Check(Last(trip, TransportEvent::Cross, SHIP, 101), "case 4: cross (stop 1, boarding, row 1)");
    Decision const failed = Step(trip, With(Seen(DOCK_A1, 13000, Docked(STOP_A, 13000)), Passenger::Cancelled));
    Check(failed.act == Act::Fail && failed.reason == FailReason::CrossingFailed &&
              Words(trip) == "attempt,cross,cross_failed,cross,cross_failed" &&
              Last(trip, TransportEvent::CrossFailed, SHIP, 101),
          "case 4: the last row failed too: the leg fails crossing_failed");
    Check(ReplansWithoutRide(trip, FailReason::CrossingFailed) && trip.replans == 1,
          "case 4: the replan leaves the ride's edge out");
    Check(std::string(TravelLegs::LegFailedSource(FailReason::CrossingFailed)) == "leg_failed:crossing_failed" &&
              std::string(TravelLegs::AbortSource(FailReason::CrossingFailed)) == "abort:crossing_failed" &&
              TravelLegs::FailOutcome(FailReason::CrossingFailed) == StatusEnd::Outcome::Abandoned,
          "case 4: crossing_failed: its words, abandoned");

    // The mover gives a row's dock point up: the row is spent before any crossing
    Trip stuck = StartedTrip({ShipLeg()});
    Observation const walking = Seen({0, 70.0f, 0.0f, 0.0f}, 2000);
    Step(stuck, walking);
    TravelLegs::NoWayToRow(stuck, walking);
    Decision const other = Step(stuck, Seen({0, 70.0f, 0.0f, 0.0f}, 2500));
    Check(other.act == Act::Walk && Near(other.target, DOCK_A1) && Words(stuck) == "cross_failed" &&
              stuck.crossing.row == 1,
          "case 4: the mover gave row 0's dock point up: cross_failed, walks to row 1's");
    TravelLegs::NoWayToRow(stuck, walking);
    Decision const none = Step(stuck, Seen({0, 70.0f, 0.0f, 0.0f}, 3000));
    Check(none.act == Act::Fail && none.reason == FailReason::CrossingFailed,
          "case 4: no dock point left: crossing_failed");

    // Case 7: a crossing without an outcome is cancelled CROSS_MAX_MS after its issue
    Trip silent = Crossing();
    Check(Step(silent, Seen(DOCK_A0, 14999)).act == Act::Board && CrossUnderWay(silent),
          "case 7: 4999 ms without an outcome: still under way");
    Check(Step(silent, Seen(DOCK_A0, 15000)).act == Act::Wait && !CrossUnderWay(silent) &&
              silent.transportNotes.size() == 2,
          "case 7: at 5 s it is cancelled (the follower discards its move); the verdict waits for a scan");
    Decision const next = Step(silent, Seen(DOCK_A0, 15500, Docked(STOP_A, 15500)));
    Check(next.act == Act::Walk && Near(next.target, DOCK_A1) && Last(silent, TransportEvent::CrossFailed, SHIP, 100),
          "case 7: the ship still stands: cross_failed, the next row");
}

// Case 5: no row, or a vessel without a mesh: no_crossing before any walk
void CheckNoCrossing()
{
    using TravelLegs::Recovery;
    using TravelLegs::TransportEvent;
    Point const away{0, 70.0f, 0.0f, 0.0f};
    auto const refused = [](Decision const& decision)
    { return decision.act == Act::Fail && decision.reason == FailReason::NoCrossing; };

    Trip bare = StartedTrip({ShipLeg()});
    Observation none = Seen(away, 2000);
    none.boardAt = nullptr;
    none.leaveAt = nullptr;
    Check(refused(Step(bare, none)) && Words(bare) == "no_crossing" && Last(bare, TransportEvent::NoCrossing, SHIP, 0),
          "case 5: a leg without stop records: no_crossing at once, no walk");
    Check(ReplansWithoutRide(bare, FailReason::NoCrossing), "case 5: the replan leaves the ride's edge out");

    TC::Stop rowless = STOP_A;
    rowless.boardCount = 0;
    Trip noBoard = StartedTrip({ShipLeg()});
    Check(
        refused(Step(noBoard, From(Seen(away, 2000), rowless))) && Last(noBoard, TransportEvent::NoCrossing, SHIP, 100),
        "case 5: a from-stop without a boarding row: no_crossing (stop 1, boarding)");
    TC::Stop exitless = STOP_B;
    exitless.leaveCount = 0;
    Trip noLeave = StartedTrip({ShipLeg()});
    Observation toExitless = Seen(away, 2000);
    toExitless.leaveAt = &exitless;
    Check(refused(Step(noLeave, toExitless)), "case 5: a far stop without a leaving row: no_crossing");

    Trip meshless = AtDock();
    TravelLegs::TransportSight hull = Docked(STOP_A, 10000);
    hull.mesh = false;
    Check(refused(Step(meshless, Seen(DOCK_A0, 10000, hull))) && Words(meshless) == "attempt,no_crossing",
          "case 5: the vessel seen holds no mesh: no_crossing");
    Check(std::string(TravelLegs::LegFailedSource(FailReason::NoCrossing)) == "leg_failed:no_crossing" &&
              std::string(TravelLegs::AbortSource(FailReason::NoCrossing)) == "abort:no_crossing" &&
              TravelLegs::FailOutcome(FailReason::NoCrossing) == StatusEnd::Outcome::Abandoned,
          "case 5: no_crossing: its words, abandoned");
}

// Cases 6 and 8: the vessel never comes (the wait clock), a wrong map, and a ride lost during the exit walk
void CheckWaitClockAndLoss()
{
    using TravelLegs::Recovery;
    using TravelLegs::TransportEvent;

    // 60 s slack + 5 periods of 480 s from the leg's start at 1 s
    Trip waiting = AtDock();
    Check(Step(waiting, Seen(DOCK_A0, 1000 + 2460000, Gone())).act == Act::Wait,
          "case 6: the ship never comes: waits to the wait clock's end");
    Decision const late = Step(waiting, Seen(DOCK_A0, 1000 + 2460001, Gone()));
    Check(late.act == Act::Fail && late.reason == FailReason::Timeout && Words(waiting) == "attempt",
          "case 6: one ms past 5 periods: timeout");
    Check(ReplansWithoutRide(waiting, FailReason::Timeout), "case 6: the replan leaves the ride's edge out");
    // The same clock ends a bot held aboard a vessel that is not its ride
    Trip other = AtDock();
    Observation another = Riding(1000 + 2460001, PLACE);
    another.aboardGuid = VESSEL + 1;
    another.bot = DOCK_A0;
    Check(Step(other, another).act == Act::Fail, "case 6: aboard another vessel: the wait clock ends that too");
    Trip wrong = AtDock();
    Decision const map = Step(wrong, Seen(PIER_B, 4000));
    Check(map.act == Act::Fail && map.reason == FailReason::WrongMap, "transport: off the vessel on another map");

    // Case 8: the ship leaves during the exit walk and the bot goes past the deck's edge
    Trip trip = Aboard();
    Step(trip, Riding(250000, PLACE, Docked(STOP_B, 250000)));
    Observation const atRow = Riding(252000, DECK_B0);
    Step(trip, atRow);
    TravelLegs::CrossIssued(trip, atRow);
    Decision const lost = Step(trip, With(Seen(SEA_1, 253000, UnderWay(SEA_1)), Passenger::Lost));
    Check(lost.act == Act::Fail && lost.reason == FailReason::TransportLost &&
              Words(trip) == "attempt,cross,crossed,boarded,place,leave,cross,lost" &&
              Last(trip, TransportEvent::Lost, SHIP, 241) && !TravelLegs::CrossUnderWay(trip),
          "case 8: off the vessel without an exit: lost, the leg fails transport_lost");
    Check(ReplansWithoutRide(trip, FailReason::TransportLost), "case 8: the replan leaves the ride's edge out");
}

// Case 9: the far stop's leaving rows are spent: no_exit, the ride back, off at the from-stop by that stop's leaving
// rows, and the leg fails no_exit; those spent too: the ride clock
void CheckBack()
{
    using TravelLegs::Boarding;
    using TravelLegs::Recovery;
    using TravelLegs::RowNow;
    using TravelLegs::TransportEvent;

    Trip trip = Aboard();
    Observation const farStop = Riding(250000, PLACE, Docked(STOP_B, 250000));
    Step(trip, farStop);
    TravelLegs::NoWayToRow(trip, farStop);
    Check(Last(trip, TransportEvent::CrossFailed, SHIP, 210) && trip.crossing.row == 1 &&
              trip.boarding == Boarding::Leave,
          "case 9: the deck path to row 0's deck point refused: cross_failed, the row is spent");
    Observation const onward = Riding(250500, PLACE);
    Decision const second = Step(trip, onward);
    Check(second.act == Act::Deck && Near(second.target, DOCK_B1) && RowNow(trip, onward).index == 1,
          "case 9: the deck walk to row 1's deck point");
    Observation const atRow = Riding(252000, DECK_B1);
    Check(Step(trip, atRow).act == Act::Disembark, "case 9: crosses by row 1");
    TravelLegs::CrossIssued(trip, atRow);
    Decision const spent = Step(trip, With(Riding(253000, DECK_B1, Docked(STOP_B, 253000)), Passenger::Cancelled));
    Check(spent.act == Act::Wait && trip.boarding == Boarding::Ride &&
              Words(trip) == "attempt,cross,crossed,boarded,place,leave,cross_failed,cross,cross_failed,no_exit" &&
              Noted(trip, 8, TransportEvent::CrossFailed, SHIP, 211),
          "case 9: cancelled while the ship stands: the last leaving row is spent: no_exit, rides on");
    Check(Step(trip, Riding(301000, PLACE, UnderWay(SEA_1))).act == Act::Wait && trip.transportNotes.size() == 10,
          "case 9: the ship leaves: no stuck_aboard, the bot was not leaving");
    Trip round = trip;
    Check(Step(round, Riding(730000, PLACE, Docked(STOP_B, 250000))).act == Act::Wait &&
              round.boarding == Boarding::Ride && round.transportNotes.size() == 10,
          "case 9: at the far stop again: a spent row is not tried again on the leg");
    Observation const home = Riding(485000, PLACE, Docked(STOP_A, 5000));
    Decision const back = Step(trip, home);
    Check(back.act == Act::Deck && Near(back.target, DOCK_AL) && trip.boarding == Boarding::Back &&
              RowNow(trip, home).stop == &STOP_A && RowNow(trip, home).direction == TC::Direction::Leave &&
              RowNow(trip, home).index == 0,
          "case 9: the ship stands at the from-stop: back, by that stop's leaving row");
    Trip stranded = trip;
    Observation const atBack = Riding(487000, DECK_AL);
    Check(Step(trip, atBack).act == Act::Disembark, "case 9: crosses by the from-stop's leaving row");
    TravelLegs::CrossIssued(trip, atBack);
    Decision const off = Step(trip, With(Seen(DOCK_AL, 489000), Passenger::Exited));
    Check(off.act == Act::Fail && off.reason == FailReason::NoExit &&
              Noted(trip, 10, TransportEvent::Cross, SHIP, 110) &&
              Noted(trip, 11, TransportEvent::Crossed, SHIP, 110) && Last(trip, TransportEvent::Back, SHIP, 477) &&
              trip.transportNotes.size() == 13,
          "case 9: off where it boarded: crossed, back (477 s aboard), the leg fails no_exit");
    Check(ReplansWithoutRide(trip, FailReason::NoExit), "case 9: the replan leaves the ride's edge out");

    // The from-stop's leaving row fails too: the bot rides until the ride clock (60 s + 2 periods from the boarding)
    TravelLegs::NoWayToRow(stranded, home);
    Check(Last(stranded, TransportEvent::CrossFailed, SHIP, 110) && stranded.crossing.stop == 0 &&
              stranded.crossing.row == 1 && Step(stranded, Riding(486000, PLACE)).act == Act::Wait &&
              stranded.boarding == Boarding::Ride && stranded.transportNotes.size() == 11,
          "case 9: that stop's rows spent too: rides on");
    Check(Step(stranded, Riding(12000 + 1020000, PLACE)).act == Act::Wait, "case 9: to the ride clock's end");
    Decision const late = Step(stranded, Riding(12000 + 1020001, PLACE));
    Check(late.act == Act::Fail && late.reason == FailReason::Timeout, "case 9: one ms past it: timeout");
}

// Case 17 (WT.55): a normal deck path whose end lies further than the reach from its deck point is refused as no path
// is: no deck walk, the leaving row is spent with its cross_failed, the next row; none left: no_exit
void CheckDeckReach()
{
    using TravelLegs::Boarding;
    using TravelLegs::RowNow;
    using TravelLegs::TransportEvent;

    Check(TravelLegs::DeckPathTaken(true, 0.0f) && TravelLegs::DeckPathTaken(true, TravelLegs::DECK_REACH_YARDS) &&
              !TravelLegs::DeckPathTaken(true, 0.61f) && !TravelLegs::DeckPathTaken(false, 0.0f),
          "case 17: a normal path ending within the reach is taken; 0.61 yd short, or not normal, is refused");
    Trip trip = Aboard();
    Observation const farStop = Riding(250000, PLACE, Docked(STOP_B, 250000));
    Decision const first = Step(trip, farStop);
    Check(first.act == Act::Deck && RowNow(trip, farStop).index == 0, "case 17: the deck walk to row 0 is asked");
    TravelLegs::NoWayToRow(trip, farStop);  // the glue's answer to a refused path: DeckMove issued no walk
    Check(Last(trip, TransportEvent::CrossFailed, SHIP, 210) && trip.crossing.row == 1 &&
              trip.boarding == Boarding::Leave,
          "case 17: the path ends short: cross_failed (stop 2, leaving, row 0), the row is spent");
    Observation const onward = Riding(250500, PLACE);
    Decision const second = Step(trip, onward);
    Check(second.act == Act::Deck && Near(second.target, DOCK_B1) && RowNow(trip, onward).index == 1,
          "case 17: the deck walk to row 1's deck point");
    TravelLegs::NoWayToRow(trip, onward);
    Decision const none = Step(trip, Riding(251000, PLACE));
    Check(none.act == Act::Wait && trip.boarding == Boarding::Ride &&
              Noted(trip, 7, TransportEvent::CrossFailed, SHIP, 211) &&
              Words(trip) == "attempt,cross,crossed,boarded,place,leave,cross_failed,cross_failed,no_exit",
          "case 17: row 1's path refused too: no leaving row left, no_exit, rides on");
}

// Case 11 (WT70d): a car without a window boards only on its second scan at the pose (CheckStandTest); a looping car's
// stop has its window from the load: the first scan at the pose with time for the row boards, a window too short for
// the row waits for the next docking
void CheckCarWindow()
{
    using TravelLegs::Boarding;
    std::uint32_t const carPeriod = 10000;
    TC::Stop top = STOP_TOP;  // stands from 2 s to 5 s of its 10 s period
    top.hasWindow = true;
    top.arriveMs = 2000;
    top.departMs = 5000;
    top.periodMs = carPeriod;
    auto const lift = [&top](Point bot, std::uint32_t nowMs, TravelLegs::TransportSight sight)
    {
        Observation seen = At(bot, nowMs);
        seen.transport = sight;
        seen.boardAt = &top;
        seen.leaveAt = &STOP_BOTTOM;
        return seen;
    };
    Point const liftDock{0, 495.0f, 500.0f, 50.0f};
    Trip car = StartedTrip({LiftLeg()});
    Step(car, lift(liftDock, 1500, Gone()));
    Check(Step(car, lift(liftDock, 2000, Docked(top, 2500))).act == Act::Board && car.boarding == Boarding::Board,
          "case 11: a car with a window, 2.5 s left: boards on the first scan at the pose");
    Trip late = StartedTrip({LiftLeg()});
    Step(late, lift(liftDock, 1500, Gone()));
    Check(Step(late, lift(liftDock, 2000, Docked(top, 4400))).act == Act::Wait && late.boarding == Boarding::Wait,
          "case 11: 0.6 s left, the row needs 0.65 s: waits");
    TravelLegs::TransportSight moving = UnderWay({0, 500.0f, 500.0f, 30.0f}, 7000);
    moving.periodMs = carPeriod;
    Check(Step(late, lift(liftDock, 5100, moving)).act == Act::Wait && late.boarding == Boarding::Wait,
          "case 11: the car under way: waits");
    Check(Step(late, lift(liftDock, 10200, Docked(top, 2100))).act == Act::Board && late.boarding == Boarding::Board,
          "case 11: the next docking, 2.9 s left: boards");

    // H6 (WT70d-b, a lift's first docking): the far stop stands 3233 ms; the rider's first scan at the pose comes up to
    // a scan after the car stops, its deck walk (about 1.2 s) ends between ticks, and a bot on a transport leg ticks at
    // the scan's pace (BotTravel::PaceMs). At its first tick on the deck point a 0.13-s row still has its time plus the
    // slack (with a scan of 1000 ms: 233 ms left, the car leaves with the rider aboard)
    TC::Stop stand = STOP_BOTTOM;
    stand.hasWindow = true;
    stand.arriveMs = 0;
    stand.departMs = 3233;
    stand.periodMs = 49933;
    std::uint32_t const scanMs = TravelLegs::TRANSPORT_SCAN_MS;
    std::uint32_t const onDeckMs = scanMs + (1200 + scanMs - 1) / scanMs * scanMs;  // the first tick on the deck point
    Observation docked = At(LIFT_BOTTOM, 200000 + onDeckMs);
    docked.transport = Docked(stand, onDeckMs);
    docked.leaveAt = &stand;
    Check(StepHasTime(docked, 0.13f),
          "case 11: a 3233-ms stand, seen a scan late, a 1.2-s deck walk: the 0.13-s row crosses on this docking");

    // The deck walk ahead (WT70d-b, a lift whose far stop stands 1333 ms of 6667): placed aboard, the rider walks to
    // its leaving row's deck point once the docking is DECK_LEAD_MS away by the stop's window, and stands on it when
    // the car docks; a refused walk ahead spends no row
    TC::Stop brief = STOP_BOTTOM;
    brief.hasWindow = true;
    brief.arriveMs = 0;
    brief.departMs = 1333;
    brief.periodMs = 6667;
    auto const aboard = [&brief](std::uint32_t nowMs, TravelLifecycle::Point offset, TravelLegs::TransportSight sight)
    {
        Observation seen = At(sight.at, nowMs);
        seen.transport = sight;
        seen.boardAt = &STOP_TOP;
        seen.leaveAt = &brief;
        seen.aboard = LIFT;
        seen.aboardGuid = VESSEL;
        seen.offset = offset;
        return seen;
    };
    auto const underWay = [&brief](std::uint32_t progressMs)
    {
        TravelLegs::TransportSight sight = UnderWay({0, 500.0f, 500.0f, 30.0f}, progressMs);
        sight.periodMs = brief.periodMs;
        return sight;
    };
    TravelLifecycle::Point const place{1.0f, 1.5f, 0.0f};
    TravelLifecycle::Point const exitDeck{-2.0f, 0.0f, 0.0f};
    Trip ahead = StartedTrip({LiftLeg()}, 300000);
    ahead.passengerGuid = VESSEL;
    ahead.boarding = Boarding::Ride;
    ahead.boardedMs = 300000;
    ahead.placed = true;
    Check(Step(ahead, aboard(301500, place, underWay(1500))).act == Act::Wait,
          "case 11: the far stop's docking 5.2 s away: rides at its place");
    Observation const soon = aboard(302000, place, underWay(2000));
    Decision const walkAhead = Step(ahead, soon);
    TravelLegs::RowRef const exitRow = TravelLegs::RowNow(ahead, soon);
    Check(walkAhead.act == Act::Deck && ahead.boarding == Boarding::Ride && exitRow.stop == &brief &&
              exitRow.direction == TC::Direction::Leave && exitRow.index == 0,
          "case 11: the docking 4.7 s away: the deck walk ahead to the leaving row's deck point");
    Check(Step(ahead, aboard(305000, exitDeck, underWay(5000))).act == Act::Wait,
          "case 11: on the deck point under way: waits there");
    Observation const docks = aboard(306800, exitDeck, Docked(brief, 133));
    Decision const atStop = Step(ahead, docks);
    Check(atStop.act != Act::Deck && ahead.boarding == Boarding::Leave,
          "case 11: the car docks with the rider on its deck point: no deck walk at the stop");
    Trip refused = StartedTrip({LiftLeg()}, 300000);
    refused.passengerGuid = VESSEL;
    refused.boarding = Boarding::Ride;
    refused.boardedMs = 300000;
    refused.placed = true;
    Step(refused, soon);
    TravelLegs::NoWayToRow(refused, soon);
    Check(refused.crossing.row == 0 && refused.transportNotes.empty() &&
              Step(refused, aboard(302250, place, underWay(2250))).act == Act::Wait,
          "case 11: the walk ahead refused: no row spent, not asked again on this ride");
}

// G331 (PA36): when a rider steps off a car's short stand, per scan phase. The car's far stop stands 1333 ms of its
// 6667 (152614 in PA35's run) and the rider's ticks come 400 ms apart (the scan pace plus the stagger, as in that run).
// Per phase (the first scan in the stand that many ms after the docking) the acts of our rule at this docking are
// printed.
// - On its point (the deck walk ahead brought it there): it leaves at every docking whose stand holds the crossing.
//   With the old slack of 1000 ms (the row's 0.14 s plus it, 1143 of 1333 ms) only a scan in the stand's first 190 ms
//   started the leave and later phases rode on (stuck_aboard); with CROSS_SLACK_MS sized by the passenger check's
//   sample of a completed crossing (500) every phase leaves.
// - 6 yd from its row at the docking (upkeep's Warsong Hold shape, not placed, a 3999-ms stand): it walks the deck at
//   7 yd/s when told; the check says whether the rule's decisions alone leave it aboard.
void CheckShortStandPhase()
{
    using TravelLegs::Boarding;
    std::uint32_t const gapMs = 400;
    TravelLifecycle::Point const exitDeck{-2.0f, 0.0f, 0.0f};  // STOP_BOTTOM's leaving row's deck point
    auto const run = [&](std::uint32_t standMs, TravelLifecycle::Point start, bool placed, std::string const& name)
    {
        TC::Stop stand = STOP_BOTTOM;
        stand.hasWindow = true;
        stand.arriveMs = 0;
        stand.departMs = standMs;
        stand.periodMs = 6667;
        auto const aboard =
            [&stand](std::uint32_t nowMs, TravelLifecycle::Point offset, TravelLegs::TransportSight sight)
        {
            Observation seen = At(sight.at, nowMs);
            seen.transport = sight;
            seen.boardAt = &STOP_TOP;
            seen.leaveAt = &stand;
            seen.aboard = LIFT;
            seen.aboardGuid = VESSEL;
            seen.offset = offset;
            return seen;
        };
        auto const underWay = [&stand](std::uint32_t progressMs)
        {
            TravelLegs::TransportSight sight = UnderWay({0, 500.0f, 500.0f, 30.0f}, progressMs);
            sight.periodMs = stand.periodMs;
            return sight;
        };
        std::string missed;
        for (std::uint32_t phase = 0; phase < gapMs; phase += 50)
        {
            Trip rider = StartedTrip({LiftLeg()}, 300000);
            rider.passengerGuid = VESSEL;
            rider.boarding = Boarding::Ride;
            rider.boardedMs = 300000;
            rider.placed = placed;
            std::uint32_t const dockMs = 306667;  // the docking: progress 0 of the next period
            TravelLifecycle::Point offset = start;
            Step(rider, aboard(dockMs + phase - gapMs, offset, underWay(stand.periodMs + phase - gapMs)));
            bool left = false;
            std::string acts;
            for (std::uint32_t in = phase; in <= standMs + gapMs && !left; in += gapMs)
            {
                TravelLegs::TransportSight const sight = in <= standMs ? Docked(stand, in) : underWay(in);
                Decision const decision = Step(rider, aboard(dockMs + in, offset, sight));
                acts += " " + std::to_string(in) + ":" + TravelLegs::ActWord(decision.act);
                left = decision.act == Act::Disembark;
                if (decision.act == Act::Deck)
                {
                    float const dx = exitDeck.X - offset.X;
                    float const dy = exitDeck.Y - offset.Y;
                    float const yards = std::sqrt(dx * dx + dy * dy);
                    float const step = std::min(1.0f, 7.0f * gapMs / 1000.0f / std::max(yards, 0.001f));
                    offset = {offset.X + dx * step, offset.Y + dy * step, offset.Z};
                }
            }
            std::cout << "  G331 " << name << " phase " << phase << " ms:" << acts << (left ? "" : " (rides on)")
                      << "\n";
            if (!left)
                missed += " " + std::to_string(phase);
        }
        return missed;
    };
    std::string const onPoint = run(1333, exitDeck, true, "on its point, 1333-ms stand");
    Check(onPoint.empty(),
          "case G331: a rider on its deck point leaves at a 1333-ms stand whatever the scan phase "
          "(rides on at phases" +
              onPoint + ")");
    std::string const farOff = run(3999, {4.0f, 0.0f, 0.0f}, false, "6 yd off, 3999-ms stand");
    Check(farOff.empty(),
          "case G331: a rider 6 yd from its row at a 3999-ms docking walks there and leaves whatever "
          "the scan phase (rides on at phases" +
              farOff + ")");
}

// Case 15 (WT70d, PLAN 3.21 (8)): a follower boards and leaves by the rows of the stop its master's vessel stands at
// (here the lift: no window, so it stands from a scan's time at the pose on), each row once per docking; the vessel
// gone, the step does nothing and the follow code goes on
TravelLegs::FollowView FollowAt(TC::Stop const* stop, TC::Direction direction, std::uint32_t nowMs, Point bot,
                                TravelLifecycle::Point offset = {}, std::optional<Passenger> outcome = std::nullopt)
{
    TravelLegs::FollowView view;
    view.nowMs = nowMs;
    view.stop = stop;
    view.stopIndex = stop ? stop->stop : TC::NO_STOP;
    view.direction = direction;
    view.bot = bot;
    view.offset = offset;
    view.outcome = outcome;
    return view;
}

// A follower poses at a stop only from the stop's own level: the lift's docks are apart in height alone
void CheckNearStop()
{
    using TravelLegs::NearStop;
    Check(!NearStop(STOP_BOTTOM, Point{0, 495.0f, 500.0f, 107.0f}), "a follower 97 yd above a dock is not near it");
    Check(NearStop(STOP_BOTTOM, Point{0, 555.0f, 500.0f, 10.0f}), "one 60 yd off on the same floor is near");
    Check(NearStop(STOP_BOTTOM, Point{0, 515.0f, 500.0f, 14.0f}), "one on a ramp a few yards higher is near");
    Check(!NearStop(STOP_BOTTOM, Point{0, 601.0f, 500.0f, 10.0f}), "one over 100 yd off on the floor is not near");
    Check(!NearStop(STOP_BOTTOM, Point{1, 495.0f, 500.0f, 10.0f}), "one on another map is not near");
}

void CheckFollowAboard()
{
    using TravelLegs::FollowAct;
    using TravelLegs::FollowStep;
    using TravelLegs::TransportEvent;
    TC::Direction const on = TC::Direction::Board;
    TC::Direction const off = TC::Direction::Leave;
    Point const away{0, 480.0f, 500.0f, 50.0f};
    Point const dock{0, 495.0f, 500.0f, 50.0f};
    TravelLifecycle::Point const deck{-2.0f, 0.0f, 0.0f};
    auto const last =
        [](std::vector<TravelLegs::TransportNote> const& notes, TransportEvent event, std::uint32_t amount)
    {
        return !notes.empty() && notes.back().event == event && notes.back().entry == LIFT &&
               notes.back().amount == amount;
    };

    TravelLegs::FollowCrossing follow;
    std::vector<TravelLegs::TransportNote> notes;
    Check(FollowStep(follow, FollowAt(nullptr, on, 1000, away), notes).act == FollowAct::None && notes.empty(),
          "case 15: the master's vessel at no stop: nothing to do");
    TravelLegs::FollowDecision const walk = FollowStep(follow, FollowAt(&STOP_TOP, on, 2000, away), notes);
    Check(walk.act == FollowAct::Walk && walk.row == &STOP_TOP.board[0],
          "case 15: the master aboard at a stop: walk to its boarding row's dock point");
    Check(FollowStep(follow, FollowAt(&STOP_TOP, on, 2000 + TravelLegs::TRANSPORT_SCAN_MS / 2, dock), notes).act ==
              FollowAct::Wait,
          "case 15: on the dock point, the car at the pose for half a scan's time: waits");
    TravelLegs::FollowDecision const cross = FollowStep(follow, FollowAt(&STOP_TOP, on, 3000, dock), notes);
    Check(cross.act == FollowAct::Cross && cross.row == &STOP_TOP.board[0] && !cross.move.jump,
          "case 15: at the pose for a scan's time: crosses by row 0");
    TravelLegs::CrossBegun(follow.crossing, STOP_TOP, 3000, notes);
    Check(last(notes, TransportEvent::Cross, 100) &&
              FollowStep(follow, FollowAt(&STOP_TOP, on, 3200, dock), notes).act == FollowAct::UnderWay,
          "case 15: cross (stop 1, boarding, row 0), under way");
    Check(FollowStep(follow, FollowAt(nullptr, on, 3500, dock, {}, Passenger::Boarded), notes).act == FollowAct::None &&
              last(notes, TransportEvent::Crossed, 100) && follow.crossing.stop == TC::NO_STOP &&
              !follow.crossing.begunMs,
          "case 15: boarded: crossed, the follow code goes on aboard");

    // Off by the leaving rows of the stop the car stands at
    Check(
        FollowStep(follow, FollowAt(&STOP_BOTTOM, off, 20000, dock, {1.0f, 0.0f, 0.0f}), notes).act == FollowAct::Deck,
        "case 15: the master ashore, the car at a stop: the deck walk to its leaving row's deck point");
    Check(FollowStep(follow,
                     FollowAt(&STOP_BOTTOM, off, 20000 + TravelLegs::TRANSPORT_SCAN_MS / 2, dock, {-2.0f, 0.3f, 0.0f}),
                     notes)
                  .act == FollowAct::Wait,
          "case 15: on the deck point, the car at the pose for half a scan's time: waits");
    Check(FollowStep(follow, FollowAt(&STOP_BOTTOM, off, 21000, dock, deck), notes).act == FollowAct::Cross,
          "case 15: crosses off by the leaving row");
    TravelLegs::CrossBegun(follow.crossing, STOP_BOTTOM, 21000, notes);
    Check(FollowStep(follow, FollowAt(&STOP_BOTTOM, off, 21500, dock, deck, Passenger::Exited), notes).act ==
                  FollowAct::None &&
              last(notes, TransportEvent::Crossed, 210),
          "case 15: exited: crossed (stop 2, leaving, row 0)");

    // A row that fails while the car stands is spent for this docking; the next docking has it again
    TravelLegs::FollowCrossing failing;
    notes.clear();
    FollowStep(failing, FollowAt(&STOP_TOP, on, 30000, dock), notes);
    Check(FollowStep(failing, FollowAt(&STOP_TOP, on, 31000, dock), notes).act == FollowAct::Cross,
          "case 15: a second follower crosses");
    TravelLegs::CrossBegun(failing.crossing, STOP_TOP, 31000, notes);
    Check(FollowStep(failing, FollowAt(&STOP_TOP, on, 31500, dock, {}, Passenger::Cancelled), notes).act ==
                  FollowAct::None &&
              last(notes, TransportEvent::CrossFailed, 100),
          "case 15: cancelled while the car stands: cross_failed, its only row spent, nothing left to do");
    Check(FollowStep(failing, FollowAt(&STOP_TOP, on, 33000, dock), notes).act == FollowAct::None,
          "case 15: no second try at this docking");
    Check(FollowStep(failing, FollowAt(nullptr, on, 34000, dock), notes).act == FollowAct::None &&
              FollowStep(failing, FollowAt(&STOP_TOP, on, 44000, dock), notes).act == FollowAct::Wait &&
              FollowStep(failing, FollowAt(&STOP_TOP, on, 45000, dock), notes).act == FollowAct::Cross,
          "case 15: the car left and stands there again: row 0 anew");

    // The vessel leaves under a crossing without an outcome: cut by the bound, the row kept; and the walk ends
    TravelLegs::CrossBegun(failing.crossing, STOP_TOP, 45000, notes);
    Check(FollowStep(failing, FollowAt(nullptr, on, 49000, dock), notes).act == FollowAct::UnderWay,
          "case 15: no outcome yet within the bound: under way");
    Check(FollowStep(failing, FollowAt(nullptr, on, 50000, dock), notes).act == FollowAct::None &&
              last(notes, TransportEvent::CrossCut, 100) && !failing.crossing.begunMs,
          "case 15: no outcome after 5 s and the car gone: cross_cut, nothing to do");
    TravelLegs::FollowCrossing walker;
    FollowStep(walker, FollowAt(&STOP_TOP, on, 60000, away), notes);
    Check(FollowStep(walker, FollowAt(nullptr, on, 61000, away), notes).act == FollowAct::None &&
              walker.crossing.stop == TC::NO_STOP,
          "case 15: the car left during the walk to the dock point: nothing to do, the follow code goes on");

    // A refused deck path spends the row; a stop with a window decides by the vessel's progress
    TravelLegs::FollowCrossing refused;
    FollowStep(refused, FollowAt(&STOP_BOTTOM, off, 70000, dock, {1.0f, 0.0f, 0.0f}), notes);
    TravelLegs::CrossRowRefused(refused.crossing, STOP_BOTTOM, notes);
    Check(last(notes, TransportEvent::CrossFailed, 210) &&
              FollowStep(refused, FollowAt(&STOP_BOTTOM, off, 70500, dock, deck), notes).act == FollowAct::None,
          "case 15: the deck path refused: cross_failed, no leaving row left at this docking");
    TravelLegs::FollowCrossing ship;
    TravelLegs::FollowView late = FollowAt(&STOP_A, on, 80000, DOCK_A0);
    late.stopIndex = 0;
    late.progressMs = 59600;
    Check(FollowStep(ship, late, notes).act == FollowAct::Wait, "case 15: a ship with 0.4 s of its window left: waits");
    late.progressMs = 10000;
    Check(FollowStep(ship, late, notes).act == FollowAct::Cross, "case 15: 50 s left: crosses at once");

    // Riding with its master, who leaves at the car's next stop (WT70d-b): the leg's deck walk ahead of the docking
    // (the car stands 4 s of 20 there), on the point it stays while the master is aboard, and once the master is off
    // it crosses at once; a refused walk ahead spends no row; a stop without a window is walked at the stop
    TC::Stop windowed = STOP_BOTTOM;
    windowed.hasWindow = true;
    windowed.arriveMs = 0;
    windowed.departMs = 4000;
    windowed.periodMs = 20000;
    TravelLifecycle::Point const place{1.0f, 1.5f, 0.0f};
    auto const riding = [&windowed, dock](std::uint32_t nowMs, std::uint32_t progressMs, TravelLifecycle::Point offset,
                                          TC::Stop const* ahead = nullptr)
    {
        TravelLegs::FollowView view = FollowAt(nullptr, TC::Direction::Board, nowMs, dock, offset);
        view.ahead = ahead ? ahead : &windowed;
        view.aheadIndex = view.ahead->stop;
        view.progressMs = progressMs;
        return view;
    };
    TravelLegs::FollowCrossing rider;
    notes.clear();
    Check(FollowStep(rider, riding(100000, 14000, place), notes).act == FollowAct::None &&
              !TravelLegs::FollowDue(rider, riding(100000, 14000, place)),
          "case 15: riding with its master, the master's stop 6 s away: the follow code goes on");
    TravelLegs::FollowDecision const walkAhead = FollowStep(rider, riding(101500, 15500, place), notes);
    Check(walkAhead.act == FollowAct::Deck && walkAhead.row == &windowed.leave[0] &&
              TravelLegs::FollowDue(rider, riding(101500, 15500, place)),
          "case 15: the master's stop 4.5 s away: the deck walk ahead to its leaving row's deck point");
    Check(FollowStep(rider, riding(103000, 17000, deck), notes).act == FollowAct::Wait,
          "case 15: on the deck point under way: waits there");
    Check(FollowStep(rider, riding(106200, 200, deck), notes).act == FollowAct::Wait &&
              TravelLegs::FollowDue(rider, riding(106200, 200, deck)),
          "case 15: docked, the master still aboard: stays on the point");
    TravelLegs::FollowView masterOff = FollowAt(&windowed, off, 107300, dock, deck);
    masterOff.progressMs = 1300;
    Check(FollowStep(rider, masterOff, notes).act == FollowAct::Cross && notes.empty(),
          "case 15: the master off, the follower on its deck point: crosses at once by row 0");
    TravelLegs::FollowCrossing aheadRefused;
    FollowStep(aheadRefused, riding(101500, 15500, place), notes);
    aheadRefused.aheadRefused = true;
    Check(notes.empty() && FollowStep(aheadRefused, riding(102000, 16000, place), notes).act == FollowAct::None &&
              !TravelLegs::FollowDue(aheadRefused, riding(102000, 16000, place)),
          "case 15: the walk ahead refused: no row spent, not asked again on this ride");
    TravelLegs::FollowView masterOffAtPlace = masterOff;
    masterOffAtPlace.offset = place;
    Check(FollowStep(aheadRefused, masterOffAtPlace, notes).act == FollowAct::Deck,
          "case 15: refused ahead, at the stop the leaving row is tried as ever");
    TravelLegs::FollowCrossing noWindow;
    Check(FollowStep(noWindow, riding(110000, 0, place, &STOP_BOTTOM), notes).act == FollowAct::None,
          "case 15: the master's stop without a window: no walk ahead");

    // The follow action asks for the step while the follower stands near its master (FollowAction::isUseful): due
    // while the vessel stands at a stop with an unspent row of the direction, or while a crossing is under way
    using TravelLegs::FollowDue;
    TravelLegs::FollowCrossing near;
    Check(!FollowDue(near, FollowAt(nullptr, on, 90000, dock)),
          "case 15: near its master, the car at no stop: not due");
    Check(FollowDue(near, FollowAt(&STOP_TOP, on, 90000, dock)),
          "case 15: near its master, the car at a stop with a boarding row: due");
    FollowStep(near, FollowAt(&STOP_TOP, on, 90000, dock), notes);
    Check(FollowDue(near, FollowAt(&STOP_TOP, on, 90500, dock)), "case 15: waiting for the stand: still due");
    FollowStep(near, FollowAt(&STOP_TOP, on, 91000, dock), notes);
    TravelLegs::CrossBegun(near.crossing, STOP_TOP, 91000, notes);
    Check(FollowDue(near, FollowAt(nullptr, on, 91500, dock)), "case 15: a crossing under way: due, the car gone too");
    FollowStep(near, FollowAt(&STOP_TOP, on, 92000, dock, {}, Passenger::Cancelled), notes);
    Check(!FollowDue(near, FollowAt(&STOP_TOP, on, 92500, dock)), "case 15: the stop's rows spent: not due");
    Check(FollowDue(near, FollowAt(&STOP_BOTTOM, off, 93000, dock, deck)),
          "case 15: aboard at another stop with a leaving row: due");

    // At the stop its leader waits at (posed), no vessel standing there: the bot waits on the dock point. A car without
    // a window counts as standing from the second look at it, however long the bot was there; and a step the vessel
    // left under is cut off, though the leader's stop is still asked
    TravelLegs::FollowCrossing atLeaders;
    TravelLegs::FollowView posed = FollowAt(&STOP_TOP, on, 94000, dock);
    posed.posed = true;
    Check(FollowStep(atLeaders, posed, notes).act == FollowAct::Wait, "case 15: at its leader's stop, no car: waits");
    TravelLegs::FollowView car = FollowAt(&STOP_TOP, on, 95000, dock);
    car.vessel = VESSEL;
    bool const firstLook = FollowStep(atLeaders, car, notes).act == FollowAct::Wait;
    car.nowMs = 95000 + TravelLegs::TRANSPORT_SCAN_MS;
    Check(firstLook && FollowStep(atLeaders, car, notes).act == FollowAct::Cross,
          "case 15: the car came: crosses at the second look, not at the first");
    TravelLegs::CrossBegun(atLeaders.crossing, STOP_TOP, car.nowMs, notes);
    posed.nowMs = 96000;
    posed.outcome = Passenger::Cancelled;
    Check(FollowStep(atLeaders, posed, notes).act == FollowAct::Wait && last(notes, TransportEvent::CrossCut, 100) &&
              atLeaders.crossing.row == 0,
          "case 15: the car left under the step, the leader ashore: cross_cut, the row stays");

    // The walk to the dock point (WT70d-b replay 6): a walk the navmesh did not carry the bot on (its move ended
    // without bringing it a reach nearer) or refused for lack of a path gives the dock point up: the row is spent and
    // the next row is walked to, as the rider's DockPointGivenUp; a walk that brought it nearer is walked again
    TravelLegs::FollowView atPier = FollowAt(&STOP_A, on, 120000, {0, 98.0f, 0.0f, 0.0f});
    atPier.stopIndex = 0;
    atPier.progressMs = 10000;
    TravelLegs::FollowCrossing walking;
    notes.clear();
    Check(FollowStep(walking, atPier, notes).act == FollowAct::Walk &&
              TravelLegs::CrossWalkEnded(walking.crossing, STOP_A, 20.0f, notes) && notes.empty(),
          "case 15: 20 yd from row 0's dock point and no walk issued yet: walks");
    TravelLegs::CrossWalkBegun(walking.crossing, 20.0f, 1);
    Check(TravelLegs::CrossWalkEnded(walking.crossing, STOP_A, 12.0f, notes) && notes.empty() &&
              walking.crossing.row == 0,
          "case 15: the walk ended 8 yd nearer: walked again, no row spent");
    TravelLegs::CrossWalkBegun(walking.crossing, 12.0f, 2);
    bool const walkAgain = TravelLegs::CrossWalkEnded(walking.crossing, STOP_A, 12.5f, notes);
    TravelLegs::FollowDecision const nextRow = FollowStep(walking, atPier, notes);
    Check(!walkAgain && walking.crossing.row == 1 && !notes.empty() &&
              notes.back().event == TransportEvent::CrossFailed && nextRow.act == FollowAct::Walk &&
              nextRow.row == &STOP_A.board[1],
          "case 15: the walk ended no nearer: cross_failed, the next row's dock point is walked to");
    TravelLegs::CrossWalkBegun(walking.crossing, 20.0f, 3);
    Check(TravelLegs::CrossRowRefused(walking.crossing, STOP_A, notes) && walking.crossing.row == 2 &&
              FollowStep(walking, atPier, notes).act == FollowAct::None,
          "case 15: the walk refused for lack of a path: the row spent, no row left at this docking");

    // The master on its transport leg from its walk to the dock on (WT70d-b replay 6): its followers check at the
    // scan's pace, and it wakes them once as the leg starts, so a short stand is not slept through
    Trip leader = StartedTrip({MakeLeg(LegType::Walk, NODES[0], PIER_A, {0, 1}, 30.0f),
                               MakeLeg(LegType::Transport, PIER_A, PIER_B, {1, 3}, 240.0f)});
    bool const walkPaces = TravelLegs::PacesFollowers(leader);
    bool const walkWakes = TravelLegs::WakeFollowers(leader);
    TravelLegs::StartLeg(leader, 1, 2000, NodeAt);
    bool const approachPaces = leader.boarding == TravelLegs::Boarding::Approach && TravelLegs::PacesFollowers(leader);
    bool const wakesOnce = TravelLegs::WakeFollowers(leader) && !TravelLegs::WakeFollowers(leader);
    TravelLegs::StartLeg(leader, 1, 3000, NodeAt);
    Check(!walkPaces && !walkWakes && approachPaces && wakesOnce && TravelLegs::WakeFollowers(leader),
          "case 15: the master walks to its dock: its followers at the scan's pace, woken once per transport leg");

    // The follower's pace (BotTravel::PaceMs, WT70d-b): the follow code checks every 1 to 3 s, the leg's rider every
    // scan. While its master is on a transport leg or its step has work the follower checks at the scan's pace too.
    // The master boards late in a short docking (the car stands 4 s of 20, the master aboard with the follower's
    // crossing plus 1 s of the window left); the follower on the dock point crosses in that docking at every phase of
    // its checks, while at a 2 s pace it misses the docking at some phases
    using TravelLegs::FollowPaceMs;
    TravelLegs::FollowCrossing idle;
    Check(!FollowPaceMs(idle, FollowAt(nullptr, on, 200000, dock), std::nullopt),
          "case 15: the master on no vessel and no transport leg: the follow code's own pace");
    Check(FollowPaceMs(idle, FollowAt(nullptr, on, 200000, dock), TravelLegs::TRANSPORT_SCAN_MS) ==
              std::optional<std::uint32_t>(TravelLegs::TRANSPORT_SCAN_MS),
          "case 15: the master on a transport leg (waiting at its dock): the scan's pace");
    TC::Stop shortStand = STOP_TOP;
    shortStand.hasWindow = true;
    shortStand.arriveMs = 0;
    shortStand.departMs = 4000;
    shortStand.periodMs = 20000;
    std::uint32_t const needMs =
        static_cast<std::uint32_t>(std::ceil(TC::MoveOf(shortStand.Rows(on)[0], on, 0.0f).seconds * 1000.0f)) +
        TravelLegs::CROSS_SLACK_MS;
    std::uint32_t const masterAboardMs = shortStand.departMs - needMs - 1000;
    auto const crossesInDocking = [&shortStand, masterAboardMs, dock](std::uint32_t phaseMs, bool paced)
    {
        // The car docks at 310 s (its progress 0) and leaves at 314 s; the master is on its leg all along
        std::uint32_t constexpr DOCKS_MS = 310000;
        TravelLegs::FollowCrossing follower;
        std::vector<TravelLegs::TransportNote> ignored;
        for (std::uint32_t nowMs = 300000 + phaseMs; nowMs < DOCKS_MS + shortStand.departMs;)
        {
            std::uint32_t const progressMs = (nowMs + shortStand.periodMs - DOCKS_MS) % shortStand.periodMs;
            bool const masterAboardAtStop = nowMs >= DOCKS_MS + masterAboardMs && progressMs < shortStand.departMs;
            TravelLegs::FollowView view = FollowAt(masterAboardAtStop ? &shortStand : nullptr, on, nowMs, dock);
            view.progressMs = progressMs;
            if (TravelLegs::FollowStep(follower, view, ignored).act == TravelLegs::FollowAct::Cross)
                return true;
            nowMs += paced && FollowPaceMs(follower, view, TravelLegs::TRANSPORT_SCAN_MS)
                         ? TravelLegs::TRANSPORT_SCAN_MS
                         : 2000;
        }
        return false;
    };
    bool pacedAll = true;
    std::uint32_t slowMisses = 0;
    for (std::uint32_t phaseMs = 0; phaseMs < 2000; phaseMs += 50)
    {
        pacedAll = pacedAll && crossesInDocking(phaseMs, true);
        slowMisses += crossesInDocking(phaseMs, false) ? 0 : 1;
    }
    Check(pacedAll && slowMisses > 0,
          "case 15: the master boards late in a short docking: at the scan's pace the follower crosses in it at every "
          "phase; at a 2 s pace it misses at some");
}

// Case 10: a missed exit rides round (stuck_aboard) and leaves at the second docking
void CheckMissedExit()
{
    using TravelLegs::Boarding;
    using TravelLegs::TransportEvent;

    Trip trip = Aboard();
    Step(trip, Riding(250000, PLACE, Docked(STOP_B, 250000)));
    // On the row's deck point too late: 0.5 s left at the stop, the walk needs 0.32 s plus 0.5 s of slack
    Trip late = trip;
    Check(Step(late, Riding(299500, DECK_B0, Docked(STOP_B, 299500))).act == Act::Wait &&
              late.boarding == Boarding::Leave && !TravelLegs::CrossUnderWay(late),
          "case 10: too little time left at the stop: no crossing starts");
    // The ship leaves under the exit walk: the passenger check stops it on the deck
    Trip cut = trip;
    Observation const atRow = Riding(252000, DECK_B0);
    Step(cut, atRow);
    TravelLegs::CrossIssued(cut, atRow);
    Check(Step(cut, With(Riding(301000, DECK_B0, UnderWay(SEA_1)), Passenger::Cancelled)).act == Act::Wait &&
              cut.boarding == Boarding::Ride && cut.crossing.row == 0 && !cut.farSpent &&
              Words(cut) == "attempt,cross,crossed,boarded,place,leave,cross,cross_cut,stuck_aboard",
          "case 10: the ship left under the exit walk: cross_cut, stuck_aboard, the row is not spent");

    Check(Step(trip, Riding(301000, PLACE, UnderWay(SEA_1))).act == Act::Wait && trip.boarding == Boarding::Ride &&
              Last(trip, TransportEvent::StuckAboard, SHIP, 51),
          "case 10: the ship leaves the far stop with the bot: stuck_aboard (51 s since the leave), rides round");
    Decision const again = Step(trip, Riding(730000, PLACE, Docked(STOP_B, 250000)));
    Check(again.act == Act::Deck && trip.boarding == Boarding::Leave && Last(trip, TransportEvent::Leave, SHIP, 718),
          "case 10: the second docking: leave again");
    Observation const second = Riding(732000, DECK_B0);
    Check(Step(trip, second).act == Act::Disembark, "case 10: crosses by the row");
    TravelLegs::CrossIssued(trip, second);
    Decision const done = Step(trip, With(Seen(DOCK_B0, 734000), Passenger::Exited));
    Check(done.act == Act::Done &&
              Words(trip) == "attempt,cross,crossed,boarded,place,leave,stuck_aboard,leave,cross,crossed,arrived",
          "case 10: and arrives");
}

// Cases 12 and 13: the place aboard is tried once; a fight past the far stop ends by the ride clock
void CheckPlaceAndFight()
{
    using TravelLegs::Recovery;
    using TravelLegs::TransportEvent;

    Trip trip = Aboard(false);
    Check(Step(trip, Riding(13000, DECK_A0)).act == Act::Stand && Step(trip, Riding(14000, DECK_A0)).act == Act::Stand,
          "case 12: the place is asked for until the follower tried");
    TravelLegs::NotePlace(trip, false);
    Check(Last(trip, TransportEvent::Place, SHIP, 0) && Step(trip, Riding(15000, DECK_A0)).act == Act::Wait,
          "case 12: a false draw or a path that is not normal: place 0, the bot stays where it is");
    std::size_t const notes = trip.transportNotes.size();
    TravelLegs::NotePlace(trip, true);
    Check(trip.transportNotes.size() == notes && Step(trip, Riding(16000, DECK_A0)).act == Act::Wait,
          "case 12: once per boarding: no second draw");
    Trip ashore = AtDock();
    TravelLegs::NotePlace(ashore, true);
    Check(Words(ashore) == "attempt", "case 12: no place off the vessel");

    // Case 13: the follower does not run in a fight; the ship passed the far stop meanwhile
    Trip fight = Aboard();
    TravelLegs::NoteLife(fight, TravelLegs::Life::Combat, 200000);
    TravelLegs::NoteLife(fight, TravelLegs::Life::Calm, 1040000);
    Decision const late = Step(fight, Riding(1040000, PLACE, UnderWay(SEA_0)));
    Check(late.act == Act::Fail && late.reason == FailReason::Timeout && Last(fight, TransportEvent::Fight, SHIP, 840),
          "case 13: past the ride clock after a fight aboard: timeout, fight (840 s)");
    Check(ReplansWithoutRide(fight, FailReason::Timeout), "case 13: the replan leaves the ride's edge out");
    Trip calm = Aboard();
    Step(calm, With(Seen(SEA_1, 20000, UnderWay(SEA_1)), Passenger::Lost));
    Check(Last(calm, TransportEvent::Lost, SHIP, 8), "case 13: no fight aboard: no fight row");

    // ... and the bot gets off first, by the leaving rows of the stop the ship stands at
    using TravelLegs::OffStep;
    using TravelLegs::StepOffFirst;
    Check(TravelLegs::BeginOffFirst(fight, SHIP, VESSEL, PERIOD, 1041000) &&
              Last(fight, TransportEvent::OffFirst, SHIP, 480),
          "case 13: aboard after the failed leg: off first (one period)");
    Check(StepOffFirst(fight, GetOff(1042000, PLACE, nullptr, UnderWay(SEA_1))) == OffStep::Wait,
          "case 13: under way: waits aboard");
    Observation const stands = GetOff(1210000, PLACE, &STOP_B, Docked(STOP_B, 250000));
    Check(StepOffFirst(fight, stands) == OffStep::Deck && TravelLegs::RowNow(fight, stands).stop == &STOP_B &&
              TravelLegs::RowNow(fight, stands).direction == TC::Direction::Leave &&
              TravelLegs::RowNow(fight, stands).index == 0,
          "case 13: the ship stands at a stop: the deck walk to its first leaving row");
    Observation const atRow = GetOff(1212000, DECK_B0, &STOP_B);
    Check(StepOffFirst(fight, atRow) == OffStep::Disembark, "case 13: on the deck point: crosses by the row");
    TravelLegs::CrossIssued(fight, atRow);
    Check(Last(fight, TransportEvent::Cross, SHIP, 210) && StepOffFirst(fight, atRow) == OffStep::Disembark,
          "case 13: cross (stop 2, leaving, row 0), under way");
    Observation ashoreNow = With(Seen(DOCK_B0, 1214000), Passenger::Exited);
    Check(StepOffFirst(fight, ashoreNow) == OffStep::Off && !fight.offFirst.sinceMs &&
              Last(fight, TransportEvent::Crossed, SHIP, 210) && !TravelLegs::CrossUnderWay(fight),
          "case 13: the passenger check's exit: crossed, off");
}

// WT62: the leg's vessel docks under the bot waiting on the dock point and the passenger check, probing for that
// vessel (BoardingIntent), attached it: boarded without a crossing
void CheckBoardedByIntent()
{
    using TravelLegs::Boarding;
    using TravelLegs::BoardingIntent;
    using TravelLegs::TransportEvent;
    TravelLegs::TransportSight const docked = Docked(STOP_A, 10000);

    Trip approach = StartedTrip({ShipLeg()});
    approach.sight = docked;
    Check(!BoardingIntent(approach), "boarding intent: none on the approach to the dock point");

    Trip waiting = AtDock();
    Check(waiting.boarding == Boarding::Wait && !BoardingIntent(waiting),
          "boarding intent: none while the leg's vessel is not seen");
    Step(waiting, Seen(DOCK_A0, 4000, docked));
    Check(BoardingIntent(waiting) == VESSEL, "boarding intent: the leg's sighted vessel at the dock point");
    Observation docking = Riding(9000, DECK_A0, docked);
    Check(Step(waiting, docking).act == Act::Stand && waiting.boarding == Boarding::Ride &&
              waiting.passengerGuid == VESSEL && Words(waiting) == "attempt,boarded" &&
              Last(waiting, TransportEvent::Boarded, SHIP, 6),
          "the leg's vessel docks under the bot: boarded (6 s waited) without a crossing, rides");
    Check(!BoardingIntent(waiting), "boarding intent: none once the ride owns the vessel");

    Trip other = AtDock();
    Step(other, Seen(DOCK_A0, 4000, docked));
    Observation another = docking;
    another.aboardGuid = VESSEL + 1;
    Step(other, another);
    Check(!other.passengerGuid, "another vessel of the leg's entry: not a boarding");

    Trip pending = AtDock();
    Step(pending, Seen(DOCK_A0, 4000, docked));
    docking.boardMotion = true;
    Step(pending, docking);
    Check(!pending.passengerGuid, "not by intent while the bot's own boarding move is pending");

    Leg const walk = MakeLeg(LegType::Walk, NODES[0], PIER_A, {0, 1}, 30.0f);
    Trip walking = StartedTrip({walk, ShipLeg()});
    walking.sight = docked;
    Check(!BoardingIntent(walking), "boarding intent: none on the walk to the leg");
    // The walk before the leg ends at its node as any walk does and hands the leg to the next tick (the walk's
    // observation holds no stop records: CheckLegHandOver); the leg's approach then goes to the row's dock point
    Check(Go(walking, At({0, 96.0f, 0.0f, 0.0f}, 2000), NodeAt).act == Act::Wait && walking.legIdx == 1 &&
              Near(Go(walking, Seen({0, 96.0f, 0.0f, 0.0f}, 2500), NodeAt).target, DOCK_A0),
          "the walk to a transport leg ends within 5 yd of its node; the approach walks to the dock point");
}

// The get-off before a trip's end, route request or walk aboard a vessel (off_first, bounded by one period); case 14:
// a stop without leaving rows is waited out and the bound gives up
void CheckOffFirst()
{
    using TravelLegs::BeginOffFirst;
    using TravelLegs::OffFirstEnd;
    using TravelLegs::OffStep;
    using TravelLegs::RowNow;
    using TravelLegs::StepOffFirst;
    using TravelLegs::TransportEvent;

    Leg const goalWalk = MakeLeg(LegType::Walk, PIER_B, NODES[4], {3, 4}, 15.0f);
    Trip ashore = StartedTrip({goalWalk});
    Check(!BeginOffFirst(ashore, 0, 0, 300000, 2000, OffFirstEnd::Arrive) && !ashore.offFirst.sinceMs &&
              ashore.transportNotes.empty(),
          "off first: not aboard a vessel: nothing waits");

    // The goal walk ended on the deck: the arrival waits (off_first, the period's 300 s as its bound)
    Trip trip = StartedTrip({goalWalk});
    Check(BeginOffFirst(trip, SHIP, VESSEL, 300000, 2000, OffFirstEnd::Arrive) &&
              trip.offFirst.end == OffFirstEnd::Arrive && Noted(trip, 0, TransportEvent::OffFirst, SHIP, 300),
          "off first: an arrival aboard waits (off_first, 300 s)");
    Check(!BeginOffFirst(trip, SHIP, VESSEL, 300000, 2500, OffFirstEnd::Abort) &&
              trip.offFirst.end == OffFirstEnd::Arrive,
          "off first: one at a time");
    Check(StepOffFirst(trip, GetOff(3000, PLACE, nullptr, UnderWay(SEA_1))) == OffStep::Wait,
          "off first: the ship under way: waits aboard");
    Observation const stands = GetOff(5000, PLACE, &STOP_B, Docked(STOP_B, 250000));
    Check(StepOffFirst(trip, stands) == OffStep::Deck &&
              StepOffFirst(trip, GetOff(5500, PLACE, &STOP_B)) == OffStep::Deck,
          "off first: the ship stands at a stop: walks the deck to the leaving row (between scans too)");
    Trip loss = trip;
    Check(StepOffFirst(loss, Seen(PIER_B, 6000, Gone())) == OffStep::Lost && Last(loss, TransportEvent::Lost, SHIP, 0),
          "off first: loss at a dock cannot authorize arrival");

    // A row fails: the next; all spent: waits the stop out; another stop's rows are unspent
    Trip rows = trip;
    TravelLegs::NoWayToRow(rows, stands);
    Observation const next = GetOff(6000, PLACE, &STOP_B);
    Check(Last(rows, TransportEvent::CrossFailed, SHIP, 210) && StepOffFirst(rows, next) == OffStep::Deck &&
              RowNow(rows, next).index == 1,
          "off first: the deck path refused: cross_failed, the stop's next leaving row");
    Observation const atSecond = GetOff(7000, DECK_B1, &STOP_B);
    Check(StepOffFirst(rows, atSecond) == OffStep::Disembark, "off first: crosses by row 1");
    TravelLegs::CrossIssued(rows, atSecond);
    Check(StepOffFirst(rows, With(GetOff(8000, DECK_B1, &STOP_B, Docked(STOP_B, 253000)), Passenger::Cancelled)) ==
                  OffStep::Wait &&
              Last(rows, TransportEvent::CrossFailed, SHIP, 211) && rows.crossing.row == 2,
          "off first: cancelled while the ship stands: that row is spent too, the stop is waited out");
    Observation const other = GetOff(200000, PLACE, &STOP_A, Docked(STOP_A, 5000));
    Check(StepOffFirst(rows, other) == OffStep::Deck && RowNow(rows, other).stop == &STOP_A &&
              RowNow(rows, other).index == 0,
          "off first: at another stop: its first leaving row");

    Observation const atRow = GetOff(7000, DECK_B0, &STOP_B);
    Check(StepOffFirst(trip, atRow) == OffStep::Disembark, "off first: on the deck point: crosses by the row");
    TravelLegs::CrossIssued(trip, atRow);
    // The first scan after a step that did not succeed finds the ship at its next stop already: it left under the step
    Trip late = trip;
    Observation const nextStop = GetOff(12000, DECK_B0, &STOP_A, Docked(STOP_A, 5000));
    Check(StepOffFirst(late, With(nextStop, Passenger::Cancelled)) == OffStep::Wait &&
              Last(late, TransportEvent::CrossCut, SHIP, 210) && StepOffFirst(late, nextStop) == OffStep::Deck &&
              RowNow(late, nextStop).stop == &STOP_A && RowNow(late, nextStop).index == 0,
          "off first: judged at the next stop: cross_cut with the row used, then that stop's first leaving row");
    Check(StepOffFirst(trip, With(Seen(DOCK_B0, 9000), Passenger::Exited)) == OffStep::Off && !trip.offFirst.sinceMs &&
              trip.offFirst.end == OffFirstEnd::Arrive && Words(trip) == "off_first,cross,crossed",
          "off first: acknowledged exit releases the arrival");
    Check(BeginOffFirst(trip, LIFT, LIFT, 0, 10000) && trip.offFirst.end == OffFirstEnd::None &&
              trip.offFirst.boundMs == TravelLegs::LEG_SLACK_MS,
          "off first: after one that got off another may start; an unknown period bounds it by 60 s");

    // Case 14: a stop without leaving rows, or a place the index has no record of, is waited out; a period after the
    // start: stuck_aboard, the follower gets a failure, no second wait on the trip
    TC::Stop bare = STOP_B;
    bare.leaveCount = 0;
    Trip stuck = StartedTrip({goalWalk});
    BeginOffFirst(stuck, SHIP, VESSEL, 300000, 2000, OffFirstEnd::Arrive);
    Check(StepOffFirst(stuck, GetOff(3000, PLACE, &bare, Docked(bare, 250000))) == OffStep::Wait &&
              StepOffFirst(stuck, GetOff(4000, PLACE, &bare, Docked(bare, 251000))) == OffStep::Wait,
          "case 14: the ship stands at a stop without leaving rows: waits");
    Check(StepOffFirst(stuck, GetOff(5000, PLACE, nullptr, Docked(STOP_B, 252000))) == OffStep::Wait,
          "case 14: it stands where the index has no stop record: waits");
    Check(StepOffFirst(stuck, GetOff(302000, PLACE, &bare, Docked(bare, 250000))) == OffStep::Wait,
          "case 14: aboard at the bound: still waits");
    Check(StepOffFirst(stuck, GetOff(302001, PLACE, &bare)) == OffStep::GiveUp &&
              Noted(stuck, 1, TransportEvent::StuckAboard, SHIP, 300) && stuck.offFirst.gaveUp &&
              !stuck.offFirst.sinceMs && stuck.offFirst.end == OffFirstEnd::Arrive,
          "case 14: one ms past the period: stuck_aboard, the get-off gives up");
    Check(!BeginOffFirst(stuck, SHIP, VESSEL, 300000, 400000, OffFirstEnd::Abort, "timeout", "abort:timeout"),
          "off first: no second wait on a trip after a period aboard");

    // The Transport event words of WT70c
    using TravelLegs::TransportSource;
    Check(std::string(TransportSource(TransportEvent::OffFirst)) == "off_first" &&
              std::string(TransportSource(TransportEvent::Cross)) == "cross" &&
              std::string(TransportSource(TransportEvent::Crossed)) == "crossed" &&
              std::string(TransportSource(TransportEvent::CrossFailed)) == "cross_failed" &&
              std::string(TransportSource(TransportEvent::CrossCut)) == "cross_cut" &&
              std::string(TransportSource(TransportEvent::NoCrossing)) == "no_crossing" &&
              std::string(TransportSource(TransportEvent::Place)) == "place" &&
              std::string(TransportSource(TransportEvent::OffDeck)) == "off_deck" &&
              std::string(TransportSource(TransportEvent::Fight)) == "fight",
          "events: the Transport sources' words");
    Check(std::string(TravelLegs::ActWord(Act::Stand)) == "stand" &&
              std::string(TravelLegs::ActWord(Act::Deck)) == "deck",
          "events: the acts' words for the hold line");
}
}  // namespace

// PA17a: the walk_start row's movement word, one case per word and the order
void CheckWalkStartWord()
{
    Check(std::string(TravelLegs::WalkStartMovement(true, true, true, true, true)) == "flying",
          "walk start word: flying wins over every other state");
    Check(std::string(TravelLegs::WalkStartMovement(false, true, true, true, true)) == "falling",
          "walk start word: falling wins over swimming, a transport and a mount");
    Check(std::string(TravelLegs::WalkStartMovement(false, false, true, true, true)) == "swimming",
          "walk start word: swimming wins over a transport and a mount");
    Check(std::string(TravelLegs::WalkStartMovement(false, false, false, true, true)) == "transport",
          "walk start word: a transport wins over a mount");
    Check(std::string(TravelLegs::WalkStartMovement(false, false, false, false, true)) == "mounted",
          "walk start word: mounted");
    Check(std::string(TravelLegs::WalkStartMovement(false, false, false, false, false)) == "ground",
          "walk start word: ground");
}

// The one expiry (NextDeadlineMs) per leg type and pending state: 0 ms left at the bound, overdue one ms after it
void CheckNextDeadline()
{
    auto const bounded = [](Trip const& trip, std::uint32_t nowMs, std::uint32_t legMs, std::string const& what,
                            TravelLegs::RouteWait const* route = nullptr)
    {
        // One ms later on both clocks: each state reads only its own
        Check(TravelLegs::NextDeadlineMs(trip, nowMs, legMs, route) == 0 &&
                  TravelLegs::NextDeadlineMs(trip, nowMs + 1, legMs + 1, route) == -1,
              "next deadline: " + what);
    };
    // Leg-clock legs: the wall time since the leg's start does not count, only legMs
    std::vector<std::pair<Leg, std::uint32_t>> const legs = {
        {MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 100.0f), 360000},
        {MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f), 20000},
        {MakeLeg(LegType::StaticPortal, NODES[2], NODES[3], {2, 3}, 3.0f), 20000},
        {MakeLeg(LegType::Flight, NODES[5], NODES[6], {5, 6}, 200.0f, FARE), 460000},
        {MakeLeg(LegType::Fly, NODES[0], NODES[1], {0, 1}, 40.0f), 140000},
        {MakeLeg(LegType::Hearth, NODES[0], NODES[3], {}, 10.0f + TravelRoute::HEARTH_WORTH_SECONDS), 40000},
    };
    for (auto const& [leg, bound] : legs)
    {
        Trip trip = StartedTrip({leg}, 0);
        std::string const type = "leg type " + std::to_string(static_cast<int>(leg.type));
        bounded(trip, 9999999, bound, type + " on the leg clock");
        // The follower fails the leg from the same expiry: on the leg clock, whatever the wall time
        Observation seen = At(NODES[leg.type == LegType::Flight ? 5 : 0], 9999999);
        seen.legMs = bound;
        Trip early = trip;
        bool const kept = TravelLegs::StepLeg(early, seen).act != Act::Fail;
        seen.legMs = bound + 1;
        Decision const late = TravelLegs::StepLeg(trip, seen);
        Check(
            kept && late.act == Act::Fail &&
                late.reason == (leg.type == LegType::Portal || leg.type == LegType::StaticPortal ? FailReason::NoArrival
                                                                                                 : FailReason::Timeout),
            "next deadline: the follower fails " + type + " one ms past it, not at it");
    }
    // Transport: off the vessel from the leg's start (fallback, then a read period), aboard from the boarding
    Trip ship = StartedTrip({ShipLeg()}, 1000);
    bounded(ship, 1000 + 2460000, 0, "a transport wait before its period is read");
    ship.periodMs = 300000;
    bounded(ship, 1000 + 1560000, 0, "a transport wait with a read period of 300 s");
    ship.passengerGuid = SHIP;
    ship.boardedMs = 50000;
    bounded(ship, 50000 + 660000, 999999999, "a ride: RIDE_PERIODS from the boarding, the leg clock ignored");
    // Pending states before the leg: the get-off, then a route answer (the clock may wrap while waiting)
    Trip off = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 100.0f)}, 0);
    TravelLegs::BeginOffFirst(off, SHIP, SHIP, 120000, 5000);
    bounded(off, 5000 + 120000, 999999999, "the get-off: its bound from its start");
    TravelLegs::RouteWait const wait{7, 0, 0xFFFFF000u, true};
    bounded(off, 0xFFFFF000u + TravelRoute::ANSWER_KEEP_MS, 999999999, "a route answer, across the clock's wrap",
            &wait);
    TravelLegs::RouteWait const answered{7, 0, 0, false};
    Trip walk = StartedTrip({MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 100.0f)}, 0);
    bounded(walk, 9999999, 360000, "no route pending: the leg's own bound", &answered);
    Trip done;
    Check(TravelLegs::NextDeadlineMs(done, 9999999, 9999999) == TravelLegs::NO_DEADLINE,
          "next deadline: none past the last leg");

    // Who moves the bot (OwnerOf): the follower, unless one fact hands it to the passenger code, a taxi or a vehicle
    auto const passenger = TravelLegs::TravelOwner::Passenger;
    Check(TravelLegs::OwnerOf(walk, false, {}) == TravelLegs::TravelOwner::Follower, "owner: the follower walks");
    Check(TravelLegs::OwnerOf(walk, true, {}) == passenger, "owner: a running passenger move");
    Check(TravelLegs::OwnerOf(off, false, {}) == passenger, "owner: the get-off from a ship");
    Check(TravelLegs::OwnerOf(ship, false, {}) == passenger, "owner: a transport leg");
    Check(TravelLegs::OwnerOf(walk, false, {true, false, false}) == passenger, "owner: on a transport");
    Check(TravelLegs::OwnerOf(walk, false, {false, true, false}) == passenger, "owner: in flight on a taxi");
    Check(TravelLegs::OwnerOf(walk, false, {false, false, true}) == passenger, "owner: in a vehicle");
}

// The rider's contact (WT70e-a): the zeppelins' exit deck points, where the ray found no deck while the vessel's mesh
// held the bot, lost riders that stood there ahead of the docking (WT70g-c, `transport_lost`)
// PA39b (G340): a bot aboard a vessel with no trip of its own gets off at the next stop by the get-off's rows; nobody
// else owns its passage; after a give-up it begins again, one stuck_aboard per period
void CheckVesselLeave()
{
    using TravelLegs::BeginOffFirst;
    using TravelLegs::DecideVesselLeave;
    using TravelLegs::OffStep;
    using TravelLegs::StepOffFirst;
    using TravelLegs::TransportEvent;
    using TravelLegs::VesselLeave;
    using TravelLegs::VesselLeaveFacts;

    VesselLeaveFacts const aboard{VESSEL, false, false, false};
    auto const with = [&aboard](auto change)
    {
        VesselLeaveFacts facts = aboard;
        change(facts);
        return DecideVesselLeave(facts);
    };
    Check(DecideVesselLeave(aboard) == VesselLeave::Begin, "vessel leave: aboard with no trip: the get-off begins");
    Check(with([](VesselLeaveFacts& f) { f.underWay = true; }) == VesselLeave::Step,
          "vessel leave: under way: it steps");
    Check(with([](VesselLeaveFacts& f) { f.tripHeld = true; }) == VesselLeave::None && with(
                                                                                           [](VesselLeaveFacts& f)
                                                                                           {
                                                                                               f.tripHeld = true;
                                                                                               f.underWay = true;
                                                                                           }) == VesselLeave::None,
          "vessel leave: a held trip owns the passage (its own get-off), one under way is dropped");
    Check(with([](VesselLeaveFacts& f) { f.owned = true; }) == VesselLeave::None,
          "vessel leave: a follower at its master's vessel, a player's bot, a pending placement: not this rule");
    Check(with([](VesselLeaveFacts& f) { f.aboardGuid = 0; }) == VesselLeave::None, "vessel leave: ashore: nothing");
    Check(with(
              [](VesselLeaveFacts& f)
              {
                  f.aboardGuid = 0;
                  f.underWay = true;
              }) == VesselLeave::Step,
          "vessel leave: ashore with one under way: steps once more (the exit's sample ends it)");
    // G412: a lift's or the tram's car is left by the same get-off where its stop records have leaving rows; a car
    // without them would give a stuck_aboard every period
    VesselLeaveFacts car = aboard;
    car.car = true;
    car.carLeaves = true;
    Check(DecideVesselLeave(car) == VesselLeave::Begin,
          "vessel leave: a car with leaving rows, no trip: the get-off begins (G412)");
    car.carLeaves = false;
    Check(DecideVesselLeave(car) == VesselLeave::None, "vessel leave: a car without leaving rows: nothing");
    car.carLeaves = true;
    car.tripHeld = true;
    Check(DecideVesselLeave(car) == VesselLeave::None, "vessel leave: a car's rider with a trip: its own get-off");
    car.tripHeld = false;
    car.owned = true;
    Check(DecideVesselLeave(car) == VesselLeave::None, "vessel leave: a car's owned rider: not this rule");

    // The full sequence on a trip without legs: off_first, waits at sea, deck walk, crossing, ashore: left
    Trip off;
    Check(BeginOffFirst(off, SHIP, VESSEL, 300000, 1000) && Noted(off, 0, TransportEvent::OffFirst, SHIP, 300),
          "vessel leave: a trip without legs: off_first, the period as its bound");
    Check(StepOffFirst(off, GetOff(2000, PLACE, nullptr, UnderWay(SEA_1))) == OffStep::Wait,
          "vessel leave: at sea: waits aboard");
    Check(StepOffFirst(off, GetOff(5000, PLACE, &STOP_B, Docked(STOP_B, 250000))) == OffStep::Deck,
          "vessel leave: the vessel stands at a stop: walks the deck to its leaving row");
    Observation const atRow = GetOff(7000, DECK_B0, &STOP_B);
    Check(StepOffFirst(off, atRow) == OffStep::Disembark, "vessel leave: on the deck point: crosses by the row");
    TravelLegs::CrossIssued(off, atRow);
    Check(StepOffFirst(off, With(Seen(DOCK_B0, 9000), Passenger::Exited)) == OffStep::Off && !off.offFirst.sinceMs,
          "vessel leave: the acknowledged exit ends it");
    TravelLegs::NoteLeft(off, SHIP, 1000, 9000);
    Check(Words(off) == "off_first,cross,crossed,left" && Noted(off, 3, TransportEvent::Left, SHIP, 8) &&
              off.legs.empty() && !off.legIdx,
          "vessel leave: ashore: left (8 s since off_first); no leg touched");

    // Bounded: a stop without rows a period long: stuck_aboard; the next check begins again (the glue's facts after a
    // give-up: aboard the same vessel, none under way), so a bot that cannot leave tries at every stop of every period
    // and leaves one stuck_aboard per period, never more
    TC::Stop bare = STOP_B;
    bare.leaveCount = 0;
    Trip stuck;
    BeginOffFirst(stuck, SHIP, VESSEL, 300000, 2000);
    Check(StepOffFirst(stuck, GetOff(3000, PLACE, &bare, Docked(bare, 250000))) == OffStep::Wait &&
              StepOffFirst(stuck, GetOff(302001, PLACE, &bare)) == OffStep::GiveUp &&
              Noted(stuck, 1, TransportEvent::StuckAboard, SHIP, 300),
          "vessel leave: no row a period long: stuck_aboard, given up");
    VesselLeaveFacts const afterGiveUp{VESSEL, false, false, stuck.offFirst.sinceMs != 0};
    Check(DecideVesselLeave(afterGiveUp) == VesselLeave::Begin,
          "vessel leave: given up a period ago, still aboard: the next check begins again");
    Trip again;
    Check(BeginOffFirst(again, SHIP, VESSEL, 300000, 302002) &&
              StepOffFirst(again, GetOff(302500, PLACE, &bare, Docked(bare, 250000))) == OffStep::Wait &&
              StepOffFirst(again, GetOff(450000, PLACE, &bare)) == OffStep::Wait &&
              StepOffFirst(again, GetOff(602003, PLACE, &bare)) == OffStep::GiveUp &&
              Words(again) == "off_first,stuck_aboard",
          "vessel leave: the second period: one off_first, one stuck_aboard, nothing between");
    Check(std::string(TravelLegs::TransportSource(TransportEvent::Left)) == "left", "vessel leave: the word left");
}

// PA76 (G414): a rider whose every leaving row is refused by the deck path while it has not moved on the vessel
// leaves that state by one defined exit, its hearthstone, within a bounded number of give-ups; a rider that crosses,
// moves, or merely runs out of time is never touched. Driven as the glue (GetOffFirst) drives it: each tick
// StepOffFirst, the deck walk's answer (NoWayToRow where the path is refused), then StrandedStep
void CheckStranded()
{
    using TravelLegs::BeginOffFirst;
    using TravelLegs::OffStep;
    using TravelLegs::StepOffFirst;
    using TravelLegs::Stone;
    using TravelLegs::StrandedExit;
    using TravelLegs::TransportEvent;

    TravelLegs::Stranded rider;
    struct Tick
    {
        OffStep step;
        StrandedExit exit;
    };
    auto const tick = [&rider](Trip& trip, Observation const& seen, bool refuse, Stone stone)
    {
        std::uint8_t const boxed = trip.offFirst.boxed;
        OffStep const step = StepOffFirst(trip, seen);
        if (step == OffStep::Deck && refuse)
            TravelLegs::NoWayToRow(trip, seen);
        return Tick{step, TravelLegs::StrandedStep(rider, trip.offFirst, step, boxed, seen.offset, stone)};
    };
    // One get-off begun at t0 (a period of 300 s): stop B stands, its two leaving rows are walked for from `at`
    // (refused or not), the period ends. exit: the bound's answer at the stop; end: the give-up's step
    struct Run
    {
        Trip trip;
        StrandedExit exit{StrandedExit::None};
        OffStep end{OffStep::Wait};
    };
    auto const getOff = [&tick](std::uint32_t t0, TravelLifecycle::Point at, bool refuse, Stone stone = Stone::Ready)
    {
        Run run;
        BeginOffFirst(run.trip, SHIP, VESSEL, 300000, t0);
        for (Observation const& seen : {GetOff(t0 + 1000, at, &STOP_B, Docked(STOP_B, 250000)),
                                        GetOff(t0 + 1500, at, &STOP_B), GetOff(t0 + 2000, at, &STOP_B)})
        {
            StrandedExit const exit = tick(run.trip, seen, refuse, stone).exit;
            if (exit != StrandedExit::None)
                run.exit = exit;
        }
        run.end = tick(run.trip, GetOff(t0 + 300001, at, &STOP_B), false, stone).step;
        return run;
    };
    auto const strandedRows = [](Trip const& trip)
    {
        return std::count_if(trip.transportNotes.begin(), trip.transportNotes.end(),
                             [](TravelLegs::TransportNote const& note)
                             { return note.event == TransportEvent::StrandedHearth; });
    };
    constexpr std::uint32_t P = 301001;  // one get-off's span: the next begins right after its give-up

    // (a) every row refused twice from one place: the third get-off's refusals at the stop take the hearthstone
    Run const first = getOff(1000, PLACE, true);
    Check(first.exit == StrandedExit::None && first.end == OffStep::GiveUp && rider.giveUps == 1 &&
              Words(first.trip) == "off_first,cross_failed,cross_failed,stuck_aboard" && first.trip.offFirst.boxed == 1,
          "stranded: a period with both rows refused: given up, counted once, no exit yet");
    Run const second = getOff(1000 + P, PLACE, true);
    Check(second.exit == StrandedExit::None && second.end == OffStep::GiveUp && rider.giveUps == 2,
          "stranded: the second such period: counted twice; the exit waits for the stop's next refusals");
    Run third = getOff(1000 + 2 * P, PLACE, true);
    Check(third.exit == StrandedExit::Hearth, "stranded: then its rows refused again at the stop: the hearthstone");
    TravelLegs::NoteStrandedExit(third.trip, rider, true);
    Check(Last(third.trip, TransportEvent::StrandedHearth, SHIP, 1) &&
              std::string(TravelLegs::TransportSource(TransportEvent::StrandedHearth)) == "stranded_hearth",
          "stranded: the exit's row, stranded_hearth 1 (the cast began)");
    Trip home;
    BeginOffFirst(home, SHIP, VESSEL, 300000, 5000);
    Check(tick(home, Seen(PIER_B, 6000, Gone()), false, Stone::Ready).step == OffStep::Lost && !rider.giveUps,
          "stranded: the stone took it off (membership lost): the count ends");

    // (b) one period refused, then a crossing tried at the next: never touched
    rider = {};
    getOff(1000, PLACE, true);
    Trip tried;
    BeginOffFirst(tried, SHIP, VESSEL, 300000, 1000 + P);
    Observation const stands = GetOff(4000 + P, PLACE, &STOP_B, Docked(STOP_B, 250000));
    Observation const atSecond = GetOff(6000 + P, DECK_B1, &STOP_B);
    bool const crossTried = tick(tried, stands, true, Stone::Ready).step == OffStep::Deck &&
                            tick(tried, atSecond, false, Stone::Ready).step == OffStep::Disembark;
    TravelLegs::CrossIssued(tried, atSecond);
    tick(tried, With(GetOff(7000 + P, DECK_B1, &STOP_B, Docked(STOP_B, 253000)), Passenger::Cancelled), false,
         Stone::Ready);
    Check(crossTried &&
              tick(tried, GetOff(301002 + P, DECK_B1, &STOP_B), false, Stone::Ready).step == OffStep::GiveUp &&
              !rider.giveUps && getOff(1000 + 2 * P, PLACE, true).exit == StrandedExit::None && rider.giveUps == 1,
          "stranded: a crossing tried (then cancelled) ends the count; the next refused period counts from one");

    // (c) give-ups by time alone (a car's short stand, a stop never stood at): never counted
    rider = {};
    Run const timeOne = getOff(1000, PLACE, false);
    Run const timeTwo = getOff(1000 + P, PLACE, false);
    Run const thenRefused = getOff(1000 + 2 * P, PLACE, true);
    Check(timeOne.end == OffStep::GiveUp && timeTwo.end == OffStep::GiveUp && !timeTwo.trip.offFirst.boxed &&
              thenRefused.exit == StrandedExit::None && rider.giveUps == 1,
          "stranded: two give-ups by time without a refused row count nothing; the refused one after them counts one");

    // (d) the bot moved between two give-ups: the count starts again at its new place
    rider = {};
    TravelLifecycle::Point const moved{-4.0f, 7.0f, 1.0f};  // 5 yd from PLACE
    getOff(1000, PLACE, true);
    Run const elsewhere = getOff(1000 + P, moved, true);
    Check(elsewhere.exit == StrandedExit::None && rider.giveUps == 1 && rider.offset.y == 7.0f,
          "stranded: refused from another place: counted from one there");
    Check(getOff(1000 + 2 * P, moved, true).exit == StrandedExit::None && rider.giveUps == 2 &&
              getOff(1000 + 3 * P, moved, true).exit == StrandedExit::Hearth &&
              getOff(1000 + 4 * P, PLACE, true).exit == StrandedExit::None,
          "stranded: two there, then the exit there; refused from the first place again: no exit");

    // (e) a cooling stone (or a cast under way): waits aboard, the next stop's refusals cast it
    rider = {};
    getOff(1000, PLACE, true);
    getOff(1000 + P, PLACE, true);
    Run cooling = getOff(1000 + 2 * P, PLACE, true, Stone::Cooling);
    Check(cooling.exit == StrandedExit::None && !strandedRows(cooling.trip) && rider.giveUps == 2 &&
              getOff(1000 + 3 * P, PLACE, true).exit == StrandedExit::Hearth,
          "stranded: the stone cools: no cast, no row; the next stop's refusals with the stone ready: the hearthstone");

    // (f) no stone: nothing is done, its row once, never a cast
    rider = {};
    getOff(1000, PLACE, true);
    getOff(1000 + P, PLACE, true);
    Run bare = getOff(1000 + 2 * P, PLACE, true, Stone::Missing);
    TravelLegs::NoteStrandedExit(bare.trip, rider, false);
    Run bareAgain = getOff(1000 + 3 * P, PLACE, true, Stone::Missing);
    TravelLegs::NoteStrandedExit(bareAgain.trip, rider, false);
    Check(bare.exit == StrandedExit::Missing && Last(bare.trip, TransportEvent::StrandedHearth, SHIP, 0) &&
              bareAgain.exit == StrandedExit::Missing && !strandedRows(bareAgain.trip),
          "stranded: no stone: no cast; stranded_hearth 0 once, not again at the next period");
}

// G411: who stays on foot (TravelKeepsOnFoot's rule, TravelLegs::KeepsOnFoot) is one rule for every status: an
// errand's tame or stable visit is one reason among the get-offs and the transport leg, not the errand's only answer
void CheckTravelOnFoot()
{
    using TravelLegs::KeepsOnFoot;
    using TravelLegs::OnFootFacts;

    Trip const lift = StartedTrip({LiftLeg()}, 0);
    Trip offFirst = StartedTrip({MakeLeg(LegType::Walk, PIER_A, PIER_B, {1, 3}, 20.0f)}, 0);
    TravelLegs::BeginOffFirst(offFirst, SHIP, VESSEL, 300000, 2000);
    Trip const walk = StartedTrip({MakeLeg(LegType::Walk, PIER_A, PIER_B, {1, 3}, 20.0f)}, 0);

    OnFootFacts facts;
    facts.trip = &lift;
    Check(KeepsOnFoot(facts), "on foot: an errand's rider at its transport leg stays on foot (G411)");
    facts.trip = &offFirst;
    Check(KeepsOnFoot(facts), "on foot: an errand's rider getting off first stays on foot");
    facts.trip = nullptr;
    facts.vesselOff = true;
    Check(KeepsOnFoot(facts), "on foot: an errand's rider on the trip-less get-off stays on foot");
    facts.vesselOff = false;
    facts.errandVisit = true;
    Check(KeepsOnFoot(facts), "on foot: an errand's tame or stable visit, no trip: on foot");
    facts.errandVisit = false;
    facts.trip = &walk;
    Check(!KeepsOnFoot(facts), "on foot: an errand's walking leg may mount");
    facts.trip = nullptr;
    Check(!KeepsOnFoot(facts), "on foot: an errand with no trip and no visit may mount");

    OnFootFacts other;
    other.trip = &lift;
    Check(KeepsOnFoot(other), "on foot: any other status at its transport leg stays on foot");
    other.trip = &walk;
    Check(!KeepsOnFoot(other), "on foot: any other status on a walking leg may mount");
    other.trip = nullptr;
    Check(!KeepsOnFoot(other), "on foot: no trip, no get-off: may mount");
}

// PA91: what a transport leg lets start beside it (TravelLegs::HoldsUpkeep): no eat or drink from its dock on to its
// end, unless the bot waits or rides with its docking foreseen more than UPKEEP_LEAD_MS ahead
void CheckTravelUpkeep()
{
    using TravelLegs::Boarding;
    using TravelLegs::HoldsUpkeep;
    using TravelLegs::NO_DEADLINE;
    using TravelLegs::UPKEEP_LEAD_MS;

    std::int64_t const far = UPKEEP_LEAD_MS + 90000;
    std::int64_t const near = UPKEEP_LEAD_MS - 10000;
    Trip lift = StartedTrip({LiftLeg()}, 0);
    Check(HoldsUpkeep(&lift, NO_DEADLINE), "upkeep: the walk to the lift's dock holds it");
    lift.boarding = Boarding::Wait;
    Check(HoldsUpkeep(&lift, NO_DEADLINE), "upkeep: a wait for a car without a window holds it (a short period)");
    Check(HoldsUpkeep(&lift, 0), "upkeep: the car standing at the stop holds it");
    lift.crossing.begunMs = 75202;
    Check(HoldsUpkeep(&lift, far), "upkeep: a crossing under way holds it (Washamuz at 20652, PA91)");
    lift.crossing.begunMs = 0;
    lift.crossing.ended = true;
    Check(HoldsUpkeep(&lift, far), "upkeep: a crossing cut, its verdict pending, holds it");
    lift.crossing.ended = false;
    lift.boarding = Boarding::Board;
    Check(HoldsUpkeep(&lift, far), "upkeep: the boarding holds it");

    Trip ship = StartedTrip({ShipLeg()}, 0);
    ship.boarding = Boarding::Wait;
    Check(!HoldsUpkeep(&ship, far), "upkeep: a wait for a vessel far off eats and drinks");
    Check(HoldsUpkeep(&ship, near), "upkeep: a wait with the docking near holds it");
    Check(HoldsUpkeep(&ship, NO_DEADLINE), "upkeep: a wait for a vessel not seen holds it");
    ship.boarding = Boarding::Ride;
    Check(!HoldsUpkeep(&ship, far), "upkeep: a ride far from its docking eats and drinks");
    Check(HoldsUpkeep(&ship, near), "upkeep: a ride near its docking holds it");
    ship.boarding = Boarding::Leave;
    Check(HoldsUpkeep(&ship, far), "upkeep: the leave holds it");
    ship.boarding = Boarding::Back;
    Check(HoldsUpkeep(&ship, far), "upkeep: the way back holds it");

    Trip offFirst = StartedTrip({MakeLeg(LegType::Walk, PIER_A, PIER_B, {1, 3}, 20.0f)}, 0);
    TravelLegs::BeginOffFirst(offFirst, SHIP, VESSEL, 300000, 2000);
    Check(HoldsUpkeep(&offFirst, NO_DEADLINE), "upkeep: the trip's get-off first holds it");
    Trip const walk = StartedTrip({MakeLeg(LegType::Walk, PIER_A, PIER_B, {1, 3}, 20.0f)}, 0);
    Check(!HoldsUpkeep(&walk, NO_DEADLINE), "upkeep: a walking leg eats and drinks");
    Check(!HoldsUpkeep(nullptr, NO_DEADLINE), "upkeep: no trip eats and drinks");
}

// CN.110: a follower puts off meals and stays on foot near a vessel's edge, as the trip's bot does
void CheckFollowNearsEdge()
{
    using TravelLegs::FollowNearsEdge;
    TravelLegs::FollowCrossing follow;
    TravelLegs::FollowView view;
    Check(!FollowNearsEdge(follow, view, std::nullopt, false), "follower's edge: none in sight, it eats and mounts");
    Check(FollowNearsEdge(follow, view, std::nullopt, true), "follower's edge: a docking near holds it");
    Check(FollowNearsEdge(follow, view, true, false) && !FollowNearsEdge(follow, view, false, true),
          "follower's edge: its leader's transport leg says it, waiting and riding");
    TC::Stop ship = LiftStop(0, {1, 0.0f, 0.0f, 0.0f});
    ship.hasWindow = true;
    ship.periodMs = 300000;
    ship.arriveMs = 200000;
    ship.departMs = 260000;
    ship.boardCount = ship.leaveCount = 1;
    view.stop = &ship;
    Check(FollowNearsEdge(follow, view, false, false), "follower's edge: the vessel stands, its leader is over: now");
    view.posed = true;
    Check(!FollowNearsEdge(follow, view, false, false), "follower's edge: it waits by a leader whose ship is far off");
    view.stop = nullptr;
    follow.owed.vessel = 7;
    view.vessel = 7;
    view.owedStop = &ship;
    view.progressMs = 100000;
    Check(!FollowNearsEdge(follow, view, std::nullopt, true), "follower's edge: the ride owed docks in 100 s");
    view.progressMs = 175000;
    Check(FollowNearsEdge(follow, view, false, false), "follower's edge: the ride owed docks in 25 s");
    view.aboard = true;
    Check(!FollowNearsEdge(follow, view, std::nullopt, false) && FollowNearsEdge(follow, view, std::nullopt, true),
          "follower's edge: aboard an owed ride with no exit named, any stop near");
    follow.owed = {};
    follow.crossing.begunMs = 5;
    Check(FollowNearsEdge(follow, view, false, false), "follower's edge: its step is under way");
    TravelLegs::OnFootFacts foot;
    foot.followEdge = true;
    Check(TravelLegs::KeepsOnFoot(foot), "on foot: a follower near a vessel's edge");
}

void CheckDeckContact()
{
    using TravelLifecycle::Contact;
    Check(TravelLegs::DeckContact(Contact::OffSurface, 0.1f) == Contact::OnMesh,
          "deck contact: the vessel's mesh holds a rider the ray finds no deck under");
    Check(TravelLegs::DeckContact(Contact::OffSurface, TravelLegs::OFF_DECK_YARDS) == Contact::OnMesh,
          "deck contact: within the off-deck tolerance");
    Check(TravelLegs::DeckContact(Contact::OffSurface, TravelLegs::OFF_DECK_YARDS + 0.1f) == Contact::OffSurface,
          "deck contact: further off the mesh, off the deck");
    Check(TravelLegs::DeckContact(Contact::OffSurface, -1.0f) == Contact::OffSurface,
          "deck contact: no mesh, the ray decides");
    Check(TravelLegs::DeckContact(Contact::Feet, 0.1f) == Contact::Feet &&
              TravelLegs::DeckContact(Contact::AboveDeck, 0.1f) == Contact::AboveDeck,
          "deck contact: the ray's deck stands");
}

// Case 19 (WT70e, PLAN 3.21 (8)): a follower whose master boarded a vessel without it owes that ride: it waits on the
// boarding row's dock point, issues no follow move, boards at the next docking, leaves where its master left; the
// wait clock, its master back at its stop and a stop without a usable row end the debt
void CheckFollowerOwesRide()
{
    using TravelLegs::FollowAct;
    using TravelLegs::FollowStep;
    using TravelLegs::TransportEvent;
    TC::Direction const on = TC::Direction::Board;
    TC::Direction const off = TC::Direction::Leave;
    Point const away{0, 480.0f, 500.0f, 50.0f};
    Point const dock{0, 495.0f, 500.0f, 50.0f};
    TravelLifecycle::Point const deck{-2.0f, 0.0f, 0.0f};
    TravelLifecycle::Point const place{1.0f, 0.0f, 0.0f};
    std::uint32_t const carPeriod = 20000;
    auto const view = [&](TC::Stop const* stop, TC::Direction direction, std::uint32_t nowMs, Point bot,
                          bool masterAboard, TravelLifecycle::Point offset = {},
                          std::optional<Passenger> outcome = std::nullopt)
    {
        TravelLegs::FollowView seen = FollowAt(stop, direction, nowMs, bot, offset, outcome);
        seen.vessel = VESSEL;
        seen.entry = LIFT;
        seen.periodMs = carPeriod;
        seen.aboard = direction == off;
        seen.masterAboard = masterAboard;
        seen.owedStop = &STOP_TOP;
        return seen;
    };
    TravelLegs::FollowCrossing follow;
    std::vector<TravelLegs::TransportNote> notes;
    Check(FollowStep(follow, view(&STOP_TOP, on, 2000, away, true), notes).act == FollowAct::Walk,
          "case 19: the master aboard at the top, the bot away: walks to the dock point");
    TravelLegs::FollowView const left = view(nullptr, on, 4000, away, true);
    Check(TravelLegs::FollowDue(follow, left),
          "case 19: the car left without the bot: the step has work (no follow move)");
    Check(FollowStep(follow, left, notes).act == FollowAct::Wait && follow.owed.vessel == VESSEL &&
              follow.owed.from == STOP_TOP.stop,
          "case 19: it owes the ride from the top");
    TravelLegs::FollowDecision const walk = FollowStep(follow, view(nullptr, on, 5000, away, false), notes);
    Check(walk.act == FollowAct::Walk && walk.row == &STOP_TOP.board[0],
          "case 19: the master off at the bottom: the bot walks to the top's dock point");
    TravelLegs::FollowView const waits = view(nullptr, on, 8000, dock, false);
    Check(FollowStep(follow, waits, notes).act == FollowAct::Wait && TravelLegs::FollowDue(follow, waits),
          "case 19: on the dock point: waits there, no follow move");
    Check(FollowStep(follow, view(&STOP_TOP, on, 20000, dock, false), notes).act == FollowAct::Wait,
          "case 19: the next docking, the car at the pose since this check: waits a scan's time");
    TravelLegs::FollowDecision const cross = FollowStep(follow, view(&STOP_TOP, on, 21000, dock, false), notes);
    Check(cross.act == FollowAct::Cross && cross.row == &STOP_TOP.board[0],
          "case 19: boards at the next docking by the row");
    TravelLegs::CrossBegun(follow.crossing, STOP_TOP, 21000, notes);
    Check(FollowStep(follow, view(&STOP_TOP, off, 21500, dock, false, place, Passenger::Boarded), notes).act ==
                  FollowAct::Wait &&
              follow.owed.aboard && notes.back().event == TransportEvent::Crossed,
          "case 19: boarded: crossed, the ride still owed");
    Check(FollowStep(follow, view(&STOP_TOP, off, 22000, dock, false, place), notes).act == FollowAct::Wait,
          "case 19: aboard at the top, where it boarded: rides on");
    Check(FollowStep(follow, view(nullptr, off, 26000, dock, false, place), notes).act == FollowAct::Wait &&
              TravelLegs::FollowDue(follow, view(nullptr, off, 26000, dock, false, place)),
          "case 19: under way: rides, no follow move");
    Check(FollowStep(follow, view(&STOP_BOTTOM, off, 30000, dock, false, place), notes).act == FollowAct::Deck,
          "case 19: at the next stop: the deck walk to its leaving row");
    Check(FollowStep(follow, view(&STOP_BOTTOM, off, 31000, dock, false, deck), notes).act == FollowAct::Cross,
          "case 19: on the deck point a scan later: crosses off");
    TravelLegs::CrossBegun(follow.crossing, STOP_BOTTOM, 31000, notes);
    FollowStep(follow, view(&STOP_BOTTOM, off, 31500, dock, false, deck, Passenger::Exited), notes);
    Check(!follow.owed.vessel && notes.back().event == TransportEvent::Crossed &&
              !TravelLegs::FollowDue(follow, FollowAt(nullptr, on, 32000, away)),
          "case 19: exited: the debt is paid, the follow code goes on");

    // Leaves where its master left: a bot master's leg names the stop
    TravelLegs::FollowCrossing named;
    TravelLegs::FollowView release = view(nullptr, on, 2000, away, true);
    release.masterFrom = STOP_TOP.stop;
    release.masterTo = 3;
    FollowStep(named, release, notes);
    Check(named.owed.from == STOP_TOP.stop && named.owed.to == 3,
          "case 19: released after its bot master boarded: owes the ride from the master's leg's stop");
    named.owed.aboard = true;
    Check(FollowStep(named, view(&STOP_BOTTOM, off, 9000, dock, false, place), notes).act == FollowAct::Wait,
          "case 19: aboard at a stop its master did not leave at: rides on");
    Check(!TravelLegs::FollowDue(TravelLegs::FollowCrossing{}, view(nullptr, on, 2000, away, true)),
          "case 19: a player master's vessel under way, its stop never seen: no debt");

    // The wait clock (5 periods) ends the debt: follow_timeout
    TravelLegs::FollowCrossing late;
    notes.clear();
    FollowStep(late, view(&STOP_TOP, on, 2000, away, true), notes);
    FollowStep(late, view(nullptr, on, 3000, away, true), notes);
    std::uint32_t const boundMs = TravelLegs::LEG_SLACK_MS + TravelLegs::WAIT_PERIODS * carPeriod;
    Check(FollowStep(late, view(nullptr, on, 3000 + boundMs - 1, dock, false), notes).act == FollowAct::Wait,
          "case 19: waits until the wait clock's end");
    Check(FollowStep(late, view(nullptr, on, 3000 + boundMs, dock, false), notes).act == FollowAct::None &&
              !late.owed.vessel && !notes.empty() && notes.back().event == TransportEvent::FollowTimeout &&
              notes.back().entry == LIFT &&
              std::string(TravelLegs::TransportSource(TransportEvent::FollowTimeout)) == "follow_timeout",
          "case 19: the wait clock's end: follow_timeout, the follow code goes on");

    // The master back at the bot's stop ends it; so does a stop whose rows are all spent
    TravelLegs::FollowCrossing back;
    FollowStep(back, view(&STOP_TOP, on, 2000, away, true), notes);
    FollowStep(back, view(nullptr, on, 3000, away, true), notes);
    TravelLegs::FollowView home = view(nullptr, on, 9000, dock, false);
    home.masterBack = true;
    Check(FollowStep(back, home, notes).act == FollowAct::None && !back.owed.vessel,
          "case 19: the master back at the bot's stop: the debt ends");
    // A player master names no exit: back is within the player stop's reach of a boarding dock point of the owed stop
    auto const atStop = [](Point pos)
    { return TravelLegs::NearStopRows(STOP_TOP, pos, TC::Direction::Board, TravelLegs::PLAYER_STOP_YARDS); };
    auto const owingFrom = [&](TravelLegs::FollowCrossing& owing)
    {
        FollowStep(owing, view(&STOP_TOP, on, 2000, away, true), notes);
        FollowStep(owing, view(nullptr, on, 3000, away, true), notes);
    };
    TravelLegs::FollowCrossing playerBack;
    owingFrom(playerBack);
    TravelLegs::FollowView ashore = view(nullptr, on, 9000, away, false);
    ashore.masterBack = atStop(dock);
    Check(ashore.masterBack && FollowStep(playerBack, ashore, notes).act == FollowAct::None && !playerBack.owed.vessel,
          "case 19: a player master back at the stop: the debt ends");
    TravelLegs::FollowCrossing offTop;
    FollowStep(offTop, view(&STOP_BOTTOM, on, 2000, away, true), notes);
    FollowStep(offTop, view(nullptr, on, 3000, away, true), notes);
    TravelLegs::FollowView above = view(nullptr, on, 9000, away, false);
    above.owedStop = &STOP_BOTTOM;
    above.masterBack = TravelLegs::NearStopRows(STOP_BOTTOM, dock, TC::Direction::Board, TravelLegs::PLAYER_STOP_YARDS);
    Check(!above.masterBack && FollowStep(offTop, above, notes).act != FollowAct::None && offTop.owed.vessel,
          "case 19: a player master off at the lift's top, above the stop's dock: the debt stays");
    TravelLegs::FollowCrossing standing;
    owingFrom(standing);
    TravelLegs::FollowView carHere = view(&STOP_TOP, on, 20000, dock, false);
    carHere.masterBack = atStop(dock);
    Check(FollowStep(standing, carHere, notes).act == FollowAct::None && !standing.owed.vessel,
          "case 19: the master back with the vessel standing: no boarding, the debt ends");
    TravelLegs::FollowCrossing elsewhere;
    owingFrom(elsewhere);
    Point const otherMap{1, 495.0f, 500.0f, 50.0f};
    Check(FollowStep(elsewhere, view(nullptr, on, 9000, otherMap, false), notes).act == FollowAct::None &&
              !elsewhere.owed.vessel,
          "case 19: the bot ashore on another map than the owed stop: the debt ends");
    // Its own trip to the master ends the debt: beside the master, off the vessel, nothing walks it back to the old
    // stop
    TravelLegs::FollowCrossing ownWay;
    FollowStep(ownWay, view(&STOP_TOP, on, 2000, away, true), notes);
    FollowStep(ownWay, view(nullptr, on, 3000, away, true), notes);
    bool const owing = ownWay.owed.vessel != 0;
    TravelLegs::FollowOwnWay(ownWay);
    Check(owing && !ownWay.owed.vessel && ownWay.crossing.stop == TravelCrossing::NO_STOP &&
              FollowStep(ownWay, view(nullptr, on, 9000, away, false), notes).act == FollowAct::None,
          "case 19: a trip of its own ends the debt");
    // In mid-step the debt ends, and the step is still seen to its end
    TravelLegs::FollowCrossing midStep;
    owingFrom(midStep);
    FollowStep(midStep, view(&STOP_TOP, on, 20000, dock, false), notes);
    FollowStep(midStep, view(&STOP_TOP, on, 21000, dock, false), notes);
    TravelLegs::CrossBegun(midStep.crossing, STOP_TOP, 21000, notes);
    TravelLegs::FollowOwnWay(midStep);
    Check(!midStep.owed.vessel &&
              FollowStep(midStep, view(&STOP_TOP, on, 21200, dock, false), notes).act == FollowAct::UnderWay &&
              FollowStep(midStep, view(&STOP_TOP, off, 21500, dock, false, place, Passenger::Boarded), notes).act ==
                  FollowAct::None &&
              notes.back().event == TransportEvent::Crossed && !midStep.owed.vessel,
          "case 19: a trip of its own in mid-step: no debt, the step is seen to its end");
    // Put ashore by something else than its own step: a leaving row spent aboard counts for no boarding row
    TravelLegs::FollowCrossing thrown;
    owingFrom(thrown);
    thrown.owed.aboard = true;
    FollowStep(thrown, view(&STOP_BOTTOM, off, 9000, dock, false, place), notes);
    bool const rowSpent = TravelLegs::CrossRowRefused(thrown.crossing, STOP_BOTTOM, notes);
    TravelLegs::FollowDecision const ashoreAgain = FollowStep(thrown, view(nullptr, on, 12000, away, false), notes);
    Check(rowSpent && ashoreAgain.act == FollowAct::Walk && ashoreAgain.row == &STOP_TOP.board[0] && thrown.owed.vessel,
          "case 19: put ashore with a leaving row spent: every boarding row of the owed stop is there");
    TravelLegs::FollowCrossing spent;
    FollowStep(spent, view(&STOP_TOP, on, 2000, away, true), notes);
    FollowStep(spent, view(nullptr, on, 3000, away, true), notes);
    FollowStep(spent, view(&STOP_TOP, on, 20000, dock, false), notes);
    FollowStep(spent, view(&STOP_TOP, on, 21000, dock, false), notes);
    TravelLegs::CrossBegun(spent.crossing, STOP_TOP, 21000, notes);
    FollowStep(spent, view(&STOP_TOP, on, 21500, dock, false, {}, Passenger::Cancelled), notes);
    Check(!spent.owed.vessel && !TravelLegs::FollowDue(spent, view(nullptr, on, 22000, dock, false)),
          "case 19: the stop's only row failed while the car stood: no usable row, the debt ends");
}

// Case 20 (WT70e, PLAN 3.21 (13)): the scan's pace is fast only around a docking: from DECK_LEAD_MS before the vessel
// stands at the stop the bot needs until it crossed or the vessel left, and while the vessel has no window; else slow
void CheckScanPace()
{
    using TravelLegs::Boarding;
    using TravelLegs::ScanPaceMs;
    std::uint32_t const fast = TravelLegs::TRANSPORT_SCAN_MS;
    std::uint32_t const slow = TravelLegs::TRANSPORT_SLOW_SCAN_MS;
    TC::Stop far = STOP_BOTTOM;  // stands 2.4 s of a 30 s period
    far.hasWindow = true;
    far.arriveMs = 0;
    far.departMs = 2400;
    far.periodMs = 30000;
    TravelLegs::TransportSight sight = UnderWay({0, 500.0f, 500.0f, 30.0f}, 10000);
    sight.periodMs = far.periodMs;
    Trip ride = StartedTrip({LiftLeg()}, 300000);
    ride.passengerGuid = VESSEL;
    ride.boarding = Boarding::Ride;
    ride.boardedMs = 300000;
    Observation seen = At(LIFT_TOP, 301000);
    seen.transport = sight;
    TravelLegs::NoteScan(ride, seen);
    Check(ScanPaceMs(ride, &STOP_TOP, &far, 0, 301000) == slow, "case 20: riding, the far docking 20 s away: slow");
    Check(ScanPaceMs(ride, &STOP_TOP, &far, 0, 316000) == fast, "case 20: the far docking 5 s away: fast");
    Check(ScanPaceMs(ride, &STOP_TOP, &far, 0, 322000) == fast, "case 20: the car stands at the far stop: fast");
    Check(ScanPaceMs(ride, &STOP_TOP, &far, 0, 324000) == slow,
          "case 20: it left again, the next docking 27 s away: slow");
    ride.boarding = Boarding::Leave;
    Check(ScanPaceMs(ride, &STOP_TOP, &far, 0, 324000) == fast, "case 20: leaving: fast until it crossed");
    Trip wait = StartedTrip({LiftLeg()}, 300000);
    wait.boarding = Boarding::Approach;
    Check(ScanPaceMs(wait, &STOP_TOP, &far, 0, 301000) == slow, "case 20: the walk to the dock: slow");
    wait.boarding = Boarding::Wait;
    Check(ScanPaceMs(wait, &STOP_TOP, &far, 0, 301000) == slow, "case 20: waiting, the car not seen yet: slow");
    Observation atTop = At(LIFT_TOP, 301000);
    atTop.transport = UnderWay({0, 500.0f, 500.0f, 30.0f}, 10000);
    TravelLegs::NoteScan(wait, atTop);
    Check(ScanPaceMs(wait, &STOP_TOP, &far, 0, 301500) == fast,
          "case 20: waiting at a stop without a window, the car on the bot's map: fast");
    Check(ScanPaceMs(wait, &STOP_TOP, &far, 1, 301500) == slow, "case 20: the vessel on another map: slow");
    wait.crossing.begunMs = 301500;
    Check(ScanPaceMs(wait, &far, &STOP_TOP, 1, 301500) == fast, "case 20: a crossing under way: fast");

    // A stand of 2.4 s: the first scan at the pose comes at most a fast scan after the arrival; a 0.13-s row (the
    // deck walk done ahead) and a 1-s boarding walk still have their time plus the slack
    Observation docked = At(LIFT_BOTTOM, 400000 + fast);
    docked.transport = Docked(far, fast);
    docked.leaveAt = &far;
    Check(StepHasTime(docked, 0.13f) && StepHasTime(docked, 1.0f, TC::Direction::Board),
          "case 20: a 2.4-s stand seen a fast scan late: still boarded and left");

    // A follower: its own docking near, or its master's leg's pace; owing a ride far from the docking: slow
    TravelLegs::FollowCrossing owing;
    owing.owed.vessel = VESSEL;
    owing.owed.from = far.stop;
    TravelLegs::FollowView view = FollowAt(nullptr, TC::Direction::Board, 0, LIFT_BOTTOM);
    view.vessel = VESSEL;
    view.owedStop = &far;
    view.progressMs = 10000;
    Check(TravelLegs::FollowPaceMs(owing, view, std::nullopt) == std::optional<std::uint32_t>(slow),
          "case 20: a follower owing a ride, the docking 20 s away: slow");
    Check(TravelLegs::FollowPaceMs(owing, view, fast) == std::optional<std::uint32_t>(fast),
          "case 20: a follower takes its master's vessel's pace");
    view.progressMs = 26000;
    Check(TravelLegs::FollowPaceMs(owing, view, std::nullopt) == std::optional<std::uint32_t>(fast),
          "case 20: the follower's docking 4 s away: fast");
    Check(!TravelLegs::FollowPaceMs(TravelLegs::FollowCrossing{},
                                    FollowAt(nullptr, TC::Direction::Board, 0, LIFT_BOTTOM), std::nullopt),
          "case 20: a follower with nothing at a vessel: the follow code's own pace");
}

// Case 23 (WT70e-d): the check aimed at the docking. The engine starts a check its stagger (the guid's 0-200 ms) after
// the delay asked; at the scan's pace the first check in 152614's 1.33-s stand came up to 450 ms in, and a leaving
// row's 0.2 s plus CROSS_SLACK_MS fitted only after a check within its first ~130 ms. The time to the docking in equal
// steps lands the last check on its first ms, also where a regular step would leave the docking nearer than the
// stagger, and the leg's scan is due at that check
void CheckAimedAtDocking()
{
    using TravelLegs::AimedPaceMs;
    using TravelLegs::Boarding;
    std::uint32_t const fast = TravelLegs::TRANSPORT_SCAN_MS;
    std::uint32_t const staggers[] = {0, 120, 200};
    // The pure rule from every distance within the lead: each delay 1 ms to the pace, the last check on the docking,
    // and with a map tick 20 ms late on every landing, at most that tick late
    bool bounded = true;
    bool lands = true;
    bool tickMadeUp = true;
    for (std::uint32_t const stagger : staggers)
        for (std::int64_t start = stagger + 1; start <= static_cast<std::int64_t>(TravelLegs::DECK_LEAD_MS); ++start)
            for (std::int64_t const tickMs : {std::int64_t{0}, std::int64_t{20}})
            {
                std::int64_t left = start;
                for (std::uint32_t n = 0; left > 0 && n < 100; ++n)
                {
                    std::uint32_t const delayMs = AimedPaceMs(fast, left, stagger);
                    bounded = bounded && delayMs >= 1 && delayMs <= fast;
                    left -= delayMs + stagger + tickMs;
                }
                if (tickMs)
                    tickMadeUp = tickMadeUp && left <= 0 && left >= -tickMs;
                else
                    lands = lands && left == 0;
            }
    Check(bounded, "case 23: every aimed delay is 1 ms to the pace");
    Check(lands,
          "case 23: from anywhere in the lead, stagger 0/120/200: the last check lands on the docking's first ms");
    Check(tickMadeUp, "case 23: a map tick late on every landing: the last check at most that tick late");
    Check(AimedPaceMs(fast, 500, 200) == 50,
          "case 23: a regular step would leave the docking 50 ms ahead, inside the 200-ms stagger: two equal steps");
    Check(AimedPaceMs(fast, 80, 120) == 1, "case 23: the docking inside the stagger already: the shortest delay");
    Check(AimedPaceMs(fast, 0, 120) == fast && AimedPaceMs(fast, TravelLegs::NO_DEADLINE, 120) == fast,
          "case 23: standing, or no docking foreseen: the pace");

    // 152614's far stop: stands 1.33 s of a 6.67 s period; the rider's checks from 4.67 s ahead (within the lead)
    TC::Stop far = STOP_BOTTOM;
    far.hasWindow = true;
    far.arriveMs = 0;
    far.departMs = 1333;
    far.periodMs = 6667;
    Trip ride = StartedTrip({LiftLeg()}, 300000);
    ride.passengerGuid = VESSEL;
    ride.boarding = Boarding::Ride;
    ride.boardedMs = 300000;
    Observation seen = At(LIFT_TOP, 301000);
    seen.transport = UnderWay({0, 500.0f, 500.0f, 30.0f}, 2000);
    seen.transport.periodMs = far.periodMs;
    TravelLegs::NoteScan(ride, seen);
    for (std::uint32_t const stagger : staggers)
    {
        std::uint32_t nowMs = 301000;
        for (std::uint32_t n = 0; TravelLegs::DocksInMs(ride, far, nowMs) > 0 && n < 100; ++n)
            nowMs += TravelLegs::CheckPaceMs(ride, &STOP_TOP, &far, 0, nowMs, stagger) + stagger;
        Observation atStop = At(LIFT_BOTTOM, nowMs);
        atStop.transport = Docked(far, (2000 + nowMs - 301000) % far.periodMs);
        atStop.leaveAt = &far;
        Check(StepHasTime(atStop, 0.2f),
              "case 23: stagger " + std::to_string(stagger) +
                  " ms: the check lands at the stand's start, the leaving row has its time plus the slack");
    }
    Check(TravelLegs::CheckPaceMs(ride, &STOP_TOP, &far, 0, 301000 + 4667, 120) == fast,
          "case 23: the car stands at the far stop: the scan's pace");

    // The leg's scan: due at the check on the docking though the pace has not passed since the last scan
    Check(!TravelLegs::ScanDue(ride, &STOP_TOP, &far, 0, 120, 301000 + 4666),
          "case 23: a check 1 ms before the docking, 120 ms after a scan: no scan");
    Check(TravelLegs::ScanDue(ride, &STOP_TOP, &far, 0, 120, 301000 + 4667),
          "case 23: the check on the docking, 120 ms after a scan that saw the car on its way: a scan");
    Check(TravelLegs::ScanDue(ride, &STOP_TOP, &far, 0, fast, 301000 + 1000),
          "case 23: the pace since the scan: a scan");
}

// Case 22 (WT70e-b3): a crossing in flight owns the bot. The boats' jumps were replaced mid-air by the bot's next check
// 0.3 s after their issue (a stop spline at the bot's place, then off the deck: transport_lost); the next check comes
// after the crossing's end plus the pace, bounded by CROSS_MAX_MS. No crossing running: the pace as it was
void CheckCrossingOwnsTheBot()
{
    using TravelLegs::CrossingPaceMs;
    std::uint32_t const fast = TravelLegs::TRANSPORT_SCAN_MS;
    Check(CrossingPaceMs(fast, 0) == std::optional<std::uint32_t>(fast), "case 22: no crossing: the scan's pace");
    Check(!CrossingPaceMs(std::nullopt, 0), "case 22: no crossing and no pace: none (the follow code's own)");
    Check(CrossingPaceMs(fast, 1370) == std::optional<std::uint32_t>(1370 + fast),
          "case 22: an exit jump with 1.37 s left: the next check after its end plus the scan's pace");
    Check(CrossingPaceMs(std::nullopt, 780) == std::optional<std::uint32_t>(780 + fast),
          "case 22: a follower's jump with no pace of its own: after its end plus TRANSPORT_SCAN_MS");
    Check(CrossingPaceMs(fast, 9000) == std::optional<std::uint32_t>(TravelLegs::CROSS_MAX_MS + fast),
          "case 22: every wait ends: at most CROSS_MAX_MS");
}

// Case 21 (WT70e, PLAN 3.21 (6)): a rider whose far docking is within the lead at its boarding takes no place first
void CheckNoPlaceWithinLead()
{
    using TravelLegs::Boarding;
    TC::Stop brief = STOP_BOTTOM;  // stands 1.3 s of 6.7 s
    brief.hasWindow = true;
    brief.arriveMs = 0;
    brief.departMs = 1333;
    brief.periodMs = 6667;
    auto const aboard = [&brief](std::uint32_t nowMs, std::uint32_t progressMs)
    {
        TravelLegs::TransportSight sight = UnderWay({0, 500.0f, 500.0f, 30.0f}, progressMs);
        sight.periodMs = brief.periodMs;
        Observation seen = At(sight.at, nowMs);
        seen.transport = sight;
        seen.boardAt = &STOP_TOP;
        seen.leaveAt = &brief;
        seen.aboard = LIFT;
        seen.aboardGuid = VESSEL;
        seen.offset = {1.0f, 1.5f, 0.0f};
        return seen;
    };
    auto const boarded = []()
    {
        Trip trip = StartedTrip({LiftLeg()}, 300000);
        trip.passengerGuid = VESSEL;
        trip.boarding = Boarding::Ride;
        trip.boardedMs = 300000;
        return trip;
    };
    Trip soon = boarded();
    Check(Step(soon, aboard(300500, 2000)).act == Act::Deck && soon.placed &&
              Last(soon, TravelLegs::TransportEvent::Place, LIFT, 0),
          "case 21: the far docking 4.7 s away at the boarding: no place (place:0), the deck walk ahead");
    Trip later = boarded();
    Check(Step(later, aboard(300500, 1500)).act == Act::Stand && !later.placed,
          "case 21: the far docking 5.2 s away: takes its place first");
}

// PA117c: a trip leaves its route for its goal near the goal, and joins it at a node ahead near its start
// (TravelLegs::AskLeave, TakeLeave, AskJoin, TakeJoin, ShortcutFailed), against the invariant above PairYards: leave;
// stay when the way is longer; a goal a floor away; join ahead; no answer or a longer way stays; asked once per
// waypoint; only over walk legs; the changed walk still ends; a failed leave or join replans once and is not taken
// again
void CheckShortcuts()
{
    using TravelLegs::JoinCandidate;
    using TravelLegs::NO_NODE;
    using TravelLegs::Recovery;
    using TravelLegs::Shortcut;
    using TravelLegs::ShortcutAsk;
    using TravelLegs::Waypoint;
    // A road along x on map 0, a node every 50 yd; its links walk 55 yd (the graph's stored yards)
    std::vector<Point> const road = {{0, 0.0f, 0.0f, 0.0f},
                                     {0, 50.0f, 0.0f, 0.0f},
                                     {0, 100.0f, 0.0f, 0.0f},
                                     {0, 150.0f, 0.0f, 0.0f},
                                     {0, 200.0f, 0.0f, 0.0f}};
    auto const nodeAt = [&road](std::uint32_t index) { return road[index]; };
    auto const linkYards = [](Waypoint const& from, Waypoint const& to)
    { return from.node != NO_NODE && to.node != NO_NODE ? 55.0f : -1.0f; };
    auto const straight = [](Waypoint const&, Waypoint const&) { return -1.0f; };
    // The links' stored points: each 50 yd pair bends 11.46 yd aside at its middle, 55 yd walked (linkYards); the
    // piece in hand on a held link is priced by them from the bot onward (pathing G509)
    auto const storedOf = [&road](std::uint32_t from, std::uint32_t to)
    {
        Point const& a = road[from];
        Point const& b = road[to];
        return std::vector<Point>{a, {0, (a.x + b.x) / 2.0f, 11.456439f, 0.0f}, b};
    };
    auto const held = [&road, &storedOf](Waypoint const& from, Waypoint const& to, Point const& bot)
    {
        return from.node != NO_NODE && to.node != NO_NODE
                   ? TravelLegs::StoredYardsLeft(storedOf(from.node, to.node), false, bot, road[to.node])
                   : -1.0f;
    };
    auto const noHeld = [](Waypoint const&, Waypoint const&, Point const&) { return -1.0f; };
    auto const same = [](Point const& a, Point const& b)
    { return a.mapId == b.mapId && TravelRoute::Distance(a, b) < 0.01f; };
    auto const nodes = [](Trip const& trip) { return trip.legs[trip.legIdx].nodes; };
    using Nodes = std::vector<std::uint32_t>;
    Point const start{0, -30.0f, 0.0f, 0.0f};
    Point const goal{0, 210.0f, 60.0f, 0.0f};
    // One walk leg: waypoints 0 the start, 1-5 the nodes 0-4, 6 the goal
    auto const walkTrip = [&](Point const& from, Point const& to)
    {
        Trip trip;
        trip.legs = {MakeLeg(LegType::Walk, from, to, {0, 1, 2, 3, 4}, 40.0f)};
        TravelLegs::StartLeg(trip, 0, 1000, nodeAt);
        return trip;
    };

    // Leave (PA.26 item 2: by the route's rest, never the straight line): at node 2, heading for node 3, the rest 55
    // (the held link) + 55 + 60.8 straight to the goal = 170.8 is over LEAVE_YARDS though the goal is 125 yd straight:
    // not asked, the waypoint stays unasked. Halfway along the held link the rest is 27.5 + 55 + 60.8 = 143.3: asked
    // with it as the bound
    auto const within = [](float a, float b) { return std::fabs(a - b) < 0.05f; };
    Point const onLink{0, 125.0f, 11.456439f, 0.0f};
    Trip left = walkTrip(start, goal);
    left.next = 4;
    Check(!TravelLegs::AskLeave(left, road[2], nodeAt, linkYards, held) && left.leaveAsked == 0,
          "leave: not asked at a route's rest of 171 yd, the goal 125 yd straight away");
    std::optional<ShortcutAsk> const ask = TravelLegs::AskLeave(left, onLink, nodeAt, linkYards, held);
    Check(ask && same(ask->to, goal) && within(ask->boundYards, 143.33f),
          "leave: asked at a route's rest of 143 yd, the rest its bound");
    Check(left.leaveAsked == 4 && !TravelLegs::AskLeave(left, onLink, nodeAt, linkYards, held),
          "leave: asked once per waypoint");
    std::uint32_t const clockBefore = TravelLegs::WalkTimeoutMs(left, left.legs[0]);
    Check(ask && TravelLegs::TakeLeave(left, *ask, 130.0f), "leave: a way of 130 walked yd is taken");
    Check(left.legs.size() == 1 && same(left.legs[0].to, goal) && left.waypoints.size() == 5 && left.next == 4 &&
              same(left.waypoints[4].at, goal) && left.waypoints[4].node == NO_NODE && nodes(left) == Nodes{0, 1, 2},
          "leave: the walk heads from node 2 to the goal; nodes 3 and 4 are no waypoints, the leg's nodes the passed");
    Check(left.shortcut == Shortcut::Leave && left.shortcutAt == 4 && left.shortcutNode == 4 &&
              left.shortcutSkipped == 2 && left.joinAsked == 4,
          "leave: the change names the last node not walked onto (4) and the 2 nodes skipped");
    std::vector<Waypoint> const again = TravelLegs::Waypoints(left.legs[0], nodeAt);
    bool sameWaypoints = again.size() == left.waypoints.size();
    for (std::size_t index = 0; sameWaypoints && index < again.size(); ++index)
        sameWaypoints =
            same(again[index].at, left.waypoints[index].at) && again[index].node == left.waypoints[index].node;
    Check(sameWaypoints, "leave: the changed leg's own waypoints are the trip's");
    Check(TravelLegs::WaypointReach(left, 4) == TravelLegs::GOAL_YARDS && TravelLegs::WalksOffGraph(left) &&
              TravelLegs::StuckEdge(left).first == NO_NODE,
          "leave: the goal is reached as the route's end, by a walk off the graph, on no graph edge");
    Check(TravelLegs::WalkTimeoutMs(left, left.legs[0]) >= clockBefore &&
              TravelLegs::WalkTimeoutMs(left, left.legs[0]) >= 130.0f / TravelLegs::WALK_FLOOR_SPEED * 1000.0f,
          "leave: the walk's clock is not shortened and covers the way's yards");
    Trip overdue = left;
    Trip walking = left;
    Decision const toGoal = Step(walking, At(road[2], 2000));
    Check(toGoal.act == Act::Walk && same(toGoal.target, goal), "leave: the follower walks to the goal itself");
    Check(Step(walking, At({0, 205.0f, 58.0f, 0.0f}, 3000)).act == Act::Done &&
              TravelLegs::Advance(walking, At({0, 205.0f, 58.0f, 0.0f}, 3000), nodeAt).act == Act::Arrived,
          "leave: within GOAL_YARDS of the goal the trip arrives");
    std::uint32_t const pastClock = 1000 + TravelLegs::WalkTimeoutMs(overdue, overdue.legs[0]) + 1;
    Decision const stalled = Step(overdue, At(road[2], pastClock));
    Check(stalled.act == Act::Fail && stalled.reason == FailReason::NoWalk,
          "leave: a walk that does not carry the bot ends at its clock (NoWalk)");

    // Leave across two walk legs: the second is dropped and its seconds join the first's clock
    Trip twoLegs;
    twoLegs.legs = {MakeLeg(LegType::Walk, start, road[3], {0, 1, 2, 3}, 20.0f),
                    MakeLeg(LegType::Walk, road[3], goal, {3, 4}, 25.0f)};
    TravelLegs::StartLeg(twoLegs, 0, 1000, nodeAt);
    twoLegs.next = 4;
    std::optional<ShortcutAsk> const askTwo = TravelLegs::AskLeave(twoLegs, onLink, nodeAt, linkYards, held);
    Check(askTwo && within(askTwo->boundYards, 143.33f) && TravelLegs::TakeLeave(twoLegs, *askTwo, 140.0f) &&
              twoLegs.legs.size() == 1 && twoLegs.legs[0].seconds == 45.0f && same(twoLegs.legs[0].to, goal) &&
              twoLegs.shortcutNode == 4 && twoLegs.shortcutSkipped == 2,
          "leave over two walk legs: one leg to the goal with both legs' 45 s; node 3 counted once");

    // Leave before the first node, on a one-leg route: the rest 31.6 + 55 + 60.8 = 147.5
    Point const offRoad{0, 160.0f, 30.0f, 0.0f};
    Trip first;
    first.legs = {MakeLeg(LegType::Walk, offRoad, goal, {3, 4}, 30.0f)};
    TravelLegs::StartLeg(first, 0, 1000, nodeAt);
    std::optional<ShortcutAsk> const askFirst = TravelLegs::AskLeave(first, offRoad, nodeAt, linkYards, held);
    Check(askFirst && TravelLegs::TakeLeave(first, *askFirst, 95.0f) && first.waypoints.size() == 2 &&
              nodes(first).empty() && first.shortcutSkipped == 2 && TravelLegs::WalksOffGraph(first),
          "leave from the start: a walk straight to the goal, no node walked onto");

    // Stay when the way is longer: at node 3 heading for node 4; the rest 55 (the held link) + 60.8 = 115.8 bounds the
    // ask
    Trip longer = walkTrip(start, goal);
    longer.next = 5;
    std::optional<ShortcutAsk> const askLonger = TravelLegs::AskLeave(longer, road[3], nodeAt, linkYards, held);
    Trip shorter = longer;
    Check(askLonger && std::fabs(askLonger->boundYards - 115.83f) < 0.05f,
          "leave: the route's rest of 116 yd bounds it");
    Check(askLonger && !TravelLegs::TakeLeave(longer, *askLonger, 120.0f) && longer.waypoints.size() == 7 &&
              longer.shortcut == Shortcut::None && same(longer.legs[0].to, goal) && nodes(longer).size() == 5,
          "stay: a way of 120 walked yd, within LEAVE_YARDS, is longer than the route's rest");
    Check(askLonger && TravelLegs::TakeLeave(shorter, *askLonger, 100.0f), "leave: a way of 100 is not longer");
    Trip noWay = walkTrip(start, goal);
    noWay.next = 5;
    std::optional<ShortcutAsk> const askNoWay = TravelLegs::AskLeave(noWay, road[3], nodeAt, linkYards, held);
    Check(askNoWay && !TravelLegs::TakeLeave(noWay, *askNoWay, std::nullopt) && noWay.waypoints.size() == 7,
          "stay: the mesh found no way");

    // G509: the held link from node 3 to node 4 climbs aside, 40 yd out and 64.03 back (104.03 walked, 50 straight;
    // the Goldshire inn's stair link walks 86.9 against 23). The piece in hand is its stored points from the bot on
    std::vector<Point> const stairs = {road[3], {0, 150.0f, 40.0f, 0.0f}, road[4]};
    std::vector<Point> const stairsBack = {road[4], {0, 150.0f, 40.0f, 0.0f}, road[3]};
    Check(within(TravelLegs::StoredYardsLeft(stairs, false, road[3], road[4]), 104.03f) &&
              within(TravelLegs::StoredYardsLeft(stairsBack, true, road[3], road[4]), 104.03f) &&
              within(TravelLegs::StoredYardsLeft(stairs, false, {0, 140.0f, 0.0f, 0.0f}, road[4]), 104.03f),
          "G509: at the link's start, or behind it, the whole stored line (either walking order)");
    Check(within(TravelLegs::StoredYardsLeft(stairs, false, {0, 150.0f, 38.0f, 0.0f}, road[4]), 66.03f) &&
              within(TravelLegs::StoredYardsLeft(stairs, false, {0, 175.0f, 20.0f, 0.0f}, road[4]), 32.02f),
          "G509: on the link, the line past the bot's foot (66.03 out, not 62.8 straight; 32.02 back, not 104.03 - "
          "32.02 = 72.0 from the link's start)");
    Check(within(TravelLegs::StoredYardsLeft(stairs, false, {0, 230.0f, 0.0f, 0.0f}, road[4]), 30.0f) &&
              within(TravelLegs::StoredYardsLeft(std::vector<Point>{}, false, road[3], road[4]), 50.0f),
          "G509: never below the straight line (a bot past the far node; no stored points)");
    auto const stairsYards = [&stairs, &road](Waypoint const& from, Waypoint const& to, Point const& bot)
    { return from.node == 3 && to.node == 4 ? TravelLegs::StoredYardsLeft(stairs, false, bot, road[4]) : -1.0f; };
    Trip climb = walkTrip(start, goal);
    climb.next = 5;
    Check(!TravelLegs::AskLeave(climb, road[3], nodeAt, straight, stairsYards) && climb.leaveAsked == 0,
          "G509, PA.26 item 2: at node 3 the stairs' rest 104.03 + 60.83 = 164.9 is over LEAVE_YARDS, the goal 64 yd "
          "straight: not asked");
    Trip climbing = walkTrip(start, goal);
    climbing.next = 5;
    Point const onStairs{0, 175.0f, 20.0f, 0.0f};
    std::optional<ShortcutAsk> const askClimbing =
        TravelLegs::AskLeave(climbing, onStairs, nodeAt, straight, stairsYards);
    Check(
        askClimbing && within(askClimbing->boundYards, 92.85f) && !TravelLegs::TakeLeave(climbing, *askClimbing, 95.0f),
        "G509: halfway back the rest 32.02 + 60.83 = 92.85 stays a lower bound: a way of 95 stays");

    // A goal a floor away, straight above the road beside node 3 (no stored link yards: the rest is straight)
    Point const floor{0, 140.0f, 5.0f, 9.0f};
    Trip upstairs = walkTrip(start, floor);
    upstairs.next = 4;
    Check(!TravelLegs::AskLeave(upstairs, road[2], nodeAt, straight, noHeld) && upstairs.waypoints.size() == 7,
          "floor: 41 yd straight, the route's rest 161: not asked");
    upstairs.next = 5;
    std::optional<ShortcutAsk> const askUpNear = TravelLegs::AskLeave(upstairs, road[3], nodeAt, straight, noHeld);
    Check(askUpNear && askUpNear->boundYards < 115.0f && !TravelLegs::TakeLeave(upstairs, *askUpNear, 130.0f) &&
              upstairs.waypoints.size() == 7,
          "floor: 14 yd straight, 130 walked, within LEAVE_YARDS but over the route's rest of 111: stays");

    // Not asked: the goal farther than LEAVE_YARDS straight; already heading for the goal; a portal left; a failed
    // leave
    Trip distant = walkTrip(start, goal);
    Check(!TravelLegs::AskLeave(distant, start, nodeAt, linkYards, held) && distant.leaveAsked == 0,
          "not asked: the goal 247 yd straight away; the waypoint stays unasked for the bot's approach");
    Trip last = walkTrip(start, goal);
    last.next = 6;
    Check(!TravelLegs::AskLeave(last, road[4], nodeAt, linkYards, held), "not asked: no node left to walk onto");
    Trip portal;
    portal.legs = {MakeLeg(LegType::Walk, start, road[2], {0, 1, 2}, 20.0f),
                   MakeLeg(LegType::Portal, road[2], road[3], {2, 3}, 3.0f),
                   MakeLeg(LegType::Walk, road[3], goal, {3, 4}, 10.0f)};
    TravelLegs::StartLeg(portal, 0, 1000, nodeAt);
    portal.next = 3;
    Check(!TravelLegs::AskLeave(portal, {0, 95.0f, 0.0f, 0.0f}, nodeAt, linkYards, held),
          "not asked: a portal leg is left");
    Trip refused = walkTrip(start, goal);
    refused.next = 4;
    refused.leaveFailed = true;
    Check(!TravelLegs::AskLeave(refused, road[2], nodeAt, linkYards, held), "not asked: a leave failed on the trip");

    // Join ahead (PA.26 item 2: by the route's yards up to the node, never the straight line): 28 yd beside the road's
    // start; the route 28.3 to node 0, then 55 a link (node 1 83.3, node 2 138.3, node 3 193.3, straight 61 within
    // LEAVE_YARDS but not asked)
    Point const beside{0, 20.0f, 20.0f, 0.0f};
    Point const away{0, 400.0f, 0.0f, 0.0f};
    Trip joined = walkTrip(beside, away);
    std::vector<JoinCandidate> const candidates = TravelLegs::AskJoin(joined, beside, linkYards);
    Check(candidates.size() == 2 && candidates[0].node == 2 && candidates[1].node == 1 &&
              within(candidates[0].ask.boundYards, 138.28f) && within(candidates[1].ask.boundYards, 83.28f) &&
              candidates[0].index == 3,
          "join: nodes 1 and 2, within LEAVE_YARDS of route, are asked, the farthest first, their route's yards the "
          "bound");
    Check(joined.joinAsked == 1 && TravelLegs::AskJoin(joined, beside, linkYards).empty(), "join: asked once per leg");
    Check(TravelLegs::TakeJoin(joined, candidates, {140.0f, 70.0f}),
          "join: node 2's way is longer than the route up to it: node 1 is taken");
    Check(joined.next == 1 && joined.waypoints.size() == 6 && joined.waypoints[1].node == 1 &&
              nodes(joined) == Nodes{1, 2, 3, 4} && joined.shortcut == Shortcut::Join && joined.shortcutAt == 1 &&
              joined.shortcutNode == 1 && joined.shortcutSkipped == 1 && joined.leaveAsked == 0,
          "join: the walk heads from the start to node 1; node 0 is no waypoint");
    Check(TravelLegs::WalksOffGraph(joined) && TravelLegs::StuckEdge(joined).first == NO_NODE,
          "join: a walk off the graph, on no graph edge");
    Trip joinWalk = joined;
    Decision const toJoin = Step(joinWalk, At(beside, 2000));
    Check(toJoin.act == Act::Walk && same(toJoin.target, road[1]), "join: the follower walks to node 1");
    Check(!TravelLegs::AskLeave(joinWalk, beside, nodeAt, linkYards, held), "join: the goal 380 yd away is no leave");

    // Join onto the goal's node (pathing PA115e): the leg ends on node 2, so that join's walk is the goal walk, bounded
    // as it is (GoTo::ApproachBound, 100 given here): its way of 120 within the route's 138.3 is too long, node 1 wins
    Trip ontoGoal;
    ontoGoal.legs = {MakeLeg(LegType::Walk, beside, road[2], {0, 1, 2}, 40.0f)};
    TravelLegs::StartLeg(ontoGoal, 0, 1000, nodeAt);
    std::vector<JoinCandidate> goalCandidates = TravelLegs::AskJoin(ontoGoal, beside, linkYards);
    TravelLegs::BoundGoalJoin(ontoGoal, goalCandidates, 100.0f);
    Check(goalCandidates.size() == 2 && goalCandidates[0].node == 2 &&
              TravelLegs::IsGoalWaypoint(ontoGoal, goalCandidates[0].index) &&
              within(goalCandidates[0].ask.boundYards, 100.0f) && within(goalCandidates[1].ask.boundYards, 83.28f),
          "join onto the goal's node: bounded as the goal walk; node 1 by its route");
    Check(TravelLegs::TakeJoin(ontoGoal, goalCandidates, {120.0f, 70.0f}) && ontoGoal.shortcutNode == 1,
          "join onto the goal's node: a way beyond the goal walk's bound is not taken; node 1 is");

    // Join stays: the route 39 to node 0, node 1 94, node 2 149 (bound 150); node 3, 204 by the route and 125 straight,
    // is not asked
    Point const besideStart{0, 25.0f, 30.0f, 0.0f};
    Trip stay = walkTrip(besideStart, away);
    Trip noJoinWay = stay;
    std::vector<JoinCandidate> const stayCandidates = TravelLegs::AskJoin(stay, besideStart, linkYards);
    Check(stayCandidates.size() == 2 && stayCandidates[0].node == 2 && stayCandidates[1].node == 1,
          "join: nodes 1-2 within LEAVE_YARDS of route are asked, not node 3 125 yd straight");
    Check(!TravelLegs::TakeJoin(stay, stayCandidates, {149.5f, 95.0f}) && stay.waypoints.size() == 7 &&
              stay.shortcut == Shortcut::None && nodes(stay).size() == 5,
          "join: each way longer than the route up to its node: stays");
    Check(!TravelLegs::TakeJoin(noJoinWay, stayCandidates, {std::nullopt, std::nullopt}) &&
              noJoinWay.waypoints.size() == 7,
          "join: the mesh found no way: stays");
    Trip atNode = walkTrip(road[0], away);
    Trip onward = walkTrip(beside, away);
    onward.next = 2;
    Trip joinRefused = walkTrip(beside, away);
    joinRefused.joinFailed = true;
    Check(TravelLegs::AskJoin(atNode, road[0], linkYards).empty() &&
              TravelLegs::AskJoin(onward, road[0], linkYards).empty() &&
              TravelLegs::AskJoin(joinRefused, beside, linkYards).empty(),
          "join: not asked from a node, past the first waypoint, or after a failed join");

    // PA163 (pathing PA.51): a link's stored points count as route points. The three trips' shapes: a long first link
    // whose node lies behind the bot (PA162 a11 432 yd, a15 354 yd), the route passing its goal on a long link (a22)
    auto const longLink = [](float length, std::uint32_t segments)
    {
        std::vector<Point> points;
        for (std::uint32_t index = 0; index <= segments; ++index)
            points.push_back({0, length * static_cast<float>(index) / static_cast<float>(segments), 0.0f, 0.0f});
        return points;
    };
    auto const longJoin = [&](float length, std::uint32_t segments, Point const& bot)
    {
        std::vector<Point> const points = longLink(length, segments);
        std::vector<Point> const nodePoints = {points.front(), points.back(), {0, length + 80.0f, 0.0f, 0.0f}};
        auto const at = [&nodePoints](std::uint32_t index) { return nodePoints[index]; };
        auto const yards = [length](Waypoint const& from, Waypoint const& to)
        { return from.node == 0 && to.node == 1 ? length : -1.0f; };
        auto const linkOf = [&points](Waypoint const& from, Waypoint const& to)
        {
            TravelLegs::StoredLink link;
            if (from.node == 0 && to.node == 1)
                link.points = points;
            return link;
        };
        Trip trip;
        trip.legs = {MakeLeg(LegType::Walk, bot, {0, length + 80.0f, 40.0f, 0.0f}, {0, 1, 2}, 60.0f)};
        TravelLegs::StartLeg(trip, 0, 1000, at);
        std::vector<JoinCandidate> const candidates = TravelLegs::AskJoinOn(trip, bot, yards, linkOf);
        return std::pair{trip, candidates};
    };
    // a11: 14 yd beside a 432 yd first link whose node 0 lies behind: the join is a stored point ahead of the foot
    {
        Point const bot{0, 20.0f, 14.0f, 0.0f};
        auto [trip, candidates] = longJoin(432.0f, 12, bot);
        Check(candidates.size() == 1 && candidates[0].ask.point == 4 && candidates[0].node == 1 &&
                  candidates[0].ask.linkFrom == 0 && candidates[0].ask.linkTo == 1 && candidates[0].index == 2 &&
                  within(candidates[0].ask.to.x, 144.0f) && within(candidates[0].ask.boundYards, 129.26f),
              "join on a 432 yd first link: the farthest stored point ahead of the foot within LEAVE_YARDS, not the "
              "node");
        std::vector<Point> const before = {trip.waypoints[1].at};
        Check(
            TravelLegs::TakeJoin(trip, candidates, {100.0f}) && trip.next == 1 && trip.waypoints.size() == 5 &&
                trip.waypoints[1].node == 0 && within(trip.waypoints[1].at.x, 144.0f) &&
                trip.shortcut == Shortcut::Join && trip.shortcutNode == 1 && trip.shortcutSkipped == 0 &&
                before[0].x < 1.0f,
            "join on a stored point: the walk heads for the point, never the node behind the bot; the link's far node "
            "follows");
        Trip walkOn = trip;
        Decision const toPoint = Step(walkOn, At(bot, 2000));
        Check(toPoint.act == Act::Walk && within(toPoint.target.x, 144.0f),
              "join on a stored point: the follower walks to it");
    }
    // a15: 354 yd, the bot 44 yd beside the link
    {
        Point const bot{0, 40.0f, 44.0f, 0.0f};
        auto const [trip, candidates] = longJoin(354.0f, 12, bot);
        Check(candidates.size() == 1 && candidates[0].ask.point != TravelWalk::NO_POINT &&
                  candidates[0].ask.to.x > bot.x && candidates[0].ask.boundYards < TravelLegs::LEAVE_YARDS &&
                  candidates[0].ask.linkFrom == 0,
              "join on a 354 yd first link: a stored point ahead of the foot, never the node");
        Trip way = trip;
        Check(!TravelLegs::TakeJoin(way, candidates, {candidates[0].ask.boundYards + 1.0f}) &&
                  way.waypoints.size() == 5 && way.shortcut == Shortcut::None && within(way.waypoints[1].at.x, 0.0f),
              "join on a stored point: a mesh way over its bound keeps the route");
    }
    // a22: the route passes its goal on a long link and goes on: the leave is asked at the link's point nearest the
    // goal
    {
        std::vector<Point> const points = longLink(432.0f, 12);
        std::vector<Point> const nodePoints = {points.front(), points.back(), {0, 900.0f, 0.0f, 0.0f}};
        auto const at = [&nodePoints](std::uint32_t index) { return nodePoints[index]; };
        auto const yards = [](Waypoint const& from, Waypoint const& to)
        {
            if (from.node == 0 && to.node == 1)
                return 432.0f;
            return from.node != NO_NODE && to.node != NO_NODE ? 468.0f : -1.0f;
        };
        auto const piece = [&points, &nodePoints](Waypoint const& from, Waypoint const& to, Point const& bot)
        {
            return from.node == 0 && to.node == 1 ? TravelLegs::StoredYardsLeft(points, false, bot, nodePoints[1])
                                                  : -1.0f;
        };
        bool roads = false;
        auto const linkOf = [&points, &roads](Waypoint const& from, Waypoint const& to)
        {
            TravelLegs::StoredLink link;
            if (from.node == 0 && to.node == 1)
            {
                link.points = points;
                link.road = roads;
            }
            return link;
        };
        Point const goalAt{0, 300.0f, 20.0f, 0.0f};
        auto const route = [&]()
        {
            Trip trip;
            trip.legs = {MakeLeg(LegType::Walk, {0, -50.0f, 0.0f, 0.0f}, goalAt, {0, 1, 2}, 60.0f)};
            TravelLegs::StartLeg(trip, 0, 1000, at);
            trip.next = 2;  // heading for node 1 on the long link
            return trip;
        };
        Point const bot{0, 200.0f, 5.0f, 0.0f};
        Trip plain = route();
        Check(!TravelLegs::AskLeave(plain, bot, at, yards, piece) && plain.leaveAsked == 0,
              "leave: the route's rest past the goal and back is over LEAVE_YARDS without the link's points");
        std::optional<TravelLegs::ShortcutAsk> const leave =
            TravelLegs::AskLeaveOn(plain, bot, at, yards, piece, linkOf);
        Check(leave && leave->point == 6 && leave->linkFrom == 0 && leave->linkTo == 1 &&
                  leave->boundYards == TravelLegs::LEAVE_YARDS && plain.leaveAsked == plain.next,
              "leave: asked at the long link's stored point nearest the goal (103 yd by its straight line); the bound "
              "is the route's real rest through the goal, at most LEAVE_YARDS (PA167)");
        // roads (PA.51): the link's yards count 3 times: not asked where it is off the road, asked further along
        roads = true;
        Point const earlier{0, 170.0f, 5.0f, 0.0f};
        roads = false;
        Trip offAt = route();
        bool const offAsked = TravelLegs::AskLeaveOn(offAt, earlier, at, yards, piece, linkOf).has_value();
        roads = true;
        Trip onRoad = route();
        Check(offAsked && !TravelLegs::AskLeaveOn(onRoad, earlier, at, yards, piece, linkOf) && onRoad.leaveAsked == 0,
              "leave: off the road the place is asked, on a road link it is not asked yet");
        Trip later = route();
        Point const further{0, 260.0f, 5.0f, 0.0f};
        Check(TravelLegs::AskLeaveOn(later, further, at, yards, piece, linkOf).has_value(),
              "leave: on a road the leave is asked later along the link");
        // PA163b: points stored against the walking order (a link read from its far node) give the same ask
        auto const reversedOf = [&points](Waypoint const& from, Waypoint const& to)
        {
            TravelLegs::StoredLink link;
            if (from.node == 0 && to.node == 1)
            {
                link.points.assign(points.rbegin(), points.rend());
                link.reversed = true;
            }
            return link;
        };
        Trip backwards = route();
        std::optional<TravelLegs::ShortcutAsk> const same =
            TravelLegs::AskLeaveOn(backwards, bot, at, yards, piece, reversedOf);
        Check(same && same->point == 6 && same->boundYards == TravelLegs::LEAVE_YARDS,
              "leave: a link stored against the walking order is read in walking order");
    }
    // PA167 (pa117c-ends/upstairs-inn): a goal up stairs beside a link's end. The stored points' least route yards
    // plus straight line to the goal is the bot's own, about 62 yd: that decides only that the leave is asked. The way
    // up is longer than any such line; the bound is the route's real rest through the goal, 80 + 25.4 = 105.4: a way
    // of 95 is taken, one of 110 is not
    {
        std::vector<Point> points;
        for (int index = 0; index <= 6; ++index)
            points.push_back({0, 20.0f * static_cast<float>(index), 0.0f, 0.0f});
        std::vector<Point> const nodePoints = {points.front(), points.back()};
        auto const at = [&nodePoints](std::uint32_t index) { return nodePoints[index]; };
        auto const yards = [](Waypoint const& from, Waypoint const& to)
        { return from.node == 0 && to.node == 1 ? 120.0f : -1.0f; };
        auto const piece = [&points, &nodePoints](Waypoint const& from, Waypoint const& to, Point const& bot)
        {
            return from.node == 0 && to.node == 1 ? TravelLegs::StoredYardsLeft(points, false, bot, nodePoints[1])
                                                  : -1.0f;
        };
        auto const linkOf = [&points](Waypoint const& from, Waypoint const& to)
        {
            TravelLegs::StoredLink link;
            if (from.node == 0 && to.node == 1)
                link.points = points;
            return link;
        };
        Point const upstairs{0, 100.0f, 10.0f, 12.0f};
        auto const route = [&]()
        {
            Trip trip;
            trip.legs = {MakeLeg(LegType::Walk, {0, -20.0f, 0.0f, 0.0f}, upstairs, {0, 1}, 30.0f)};
            TravelLegs::StartLeg(trip, 0, 1000, at);
            trip.next = 2;  // heading for node 1
            return trip;
        };
        Point const bot{0, 40.0f, 0.0f, 0.0f};
        Trip taken = route();
        std::optional<TravelLegs::ShortcutAsk> const ask = TravelLegs::AskLeaveOn(taken, bot, at, yards, piece, linkOf);
        Check(ask && ask->point != TravelWalk::NO_POINT && std::fabs(ask->boundYards - 105.38f) < 0.1f &&
                  TravelLegs::TakeLeave(taken, *ask, 95.0f) && taken.shortcut == Shortcut::Leave,
              "leave up stairs: asked by a stored point's 62 yd; the way of 95 within the route's real rest of 105.4 "
              "is taken");
        Trip kept = route();
        std::optional<TravelLegs::ShortcutAsk> const askKept =
            TravelLegs::AskLeaveOn(kept, bot, at, yards, piece, linkOf);
        Check(askKept && !TravelLegs::TakeLeave(kept, *askKept, 110.0f) && kept.shortcut == Shortcut::None &&
                  kept.leaveAsked == kept.next && !TravelLegs::AskLeaveOn(kept, bot, at, yards, piece, linkOf),
              "leave up stairs: a way of 110, over the route's real rest, stays; asked once at the waypoint");
    }
    // roads (PA.51): a road's yards count 5 times in a join: it is joined sooner than the same way off the road
    {
        Point const bot{0, 0.0f, 0.0f, 0.0f};
        std::vector<Point> const nodePoints = {{0, 30.0f, 0.0f, 0.0f}, {0, 130.0f, 0.0f, 0.0f}};
        std::vector<Point> points;
        for (int index = 0; index <= 5; ++index)
            points.push_back({0, 30.0f + 20.0f * static_cast<float>(index), 0.0f, 0.0f});
        auto const at = [&nodePoints](std::uint32_t index) { return nodePoints[index]; };
        auto const yards = [](Waypoint const& from, Waypoint const& to)
        { return from.node != NO_NODE && to.node != NO_NODE ? 100.0f : -1.0f; };
        bool roads = true;
        auto const linkOf = [&points, &roads](Waypoint const&, Waypoint const&)
        {
            TravelLegs::StoredLink link;
            link.points = points;
            link.road = roads;
            return link;
        };
        auto const joinTrip = [&]()
        {
            Trip trip;
            trip.legs = {MakeLeg(LegType::Walk, bot, {0, 500.0f, 0.0f, 0.0f}, {0, 1}, 60.0f)};
            TravelLegs::StartLeg(trip, 0, 1000, at);
            return trip;
        };
        Trip road = joinTrip();
        std::vector<JoinCandidate> const onRoad = TravelLegs::AskJoinOn(road, bot, yards, linkOf);
        roads = false;
        Trip off = joinTrip();
        std::vector<JoinCandidate> const offRoad = TravelLegs::AskJoinOn(off, bot, yards, linkOf);
        Check(onRoad.size() == 1 && onRoad[0].ask.point == 1 && within(onRoad[0].ask.to.x, 50.0f),
              "join: a road past an off-road node is joined on the road, 20 yd along it (5 times the yards)");
        Check(offRoad.size() == 2 && offRoad[0].ask.point == TravelWalk::NO_POINT && offRoad[1].ask.point == 4 &&
                  within(offRoad[1].ask.to.x, 110.0f),
              "join: the same way off the road is joined at its node, farther along");
    }

    // A failed leave: one replan outside MAX_REPLANS, no refused end; the replan's route takes no leave
    Trip failedLeave = overdue;
    failedLeave.replans = TravelLegs::MAX_REPLANS;
    Check(TravelLegs::AfterFailure(failedLeave, FailReason::NoWalk) == Recovery::Replan && failedLeave.leaveFailed &&
              !failedLeave.endRefused && failedLeave.replans == TravelLegs::MAX_REPLANS,
          "a refused leave replans outside MAX_REPLANS and is no refused end");
    failedLeave.legs = {MakeLeg(LegType::Walk, road[2], goal, {2, 3, 4}, 30.0f)};
    TravelLegs::StartLeg(failedLeave, 0, 5000, nodeAt);
    Check(failedLeave.shortcut == Shortcut::None && failedLeave.leaveAsked == 0 &&
              !TravelLegs::AskLeave(failedLeave, road[2], nodeAt, linkYards, held),
          "a refused leave is not taken again by the replan");
    Trip offMesh = overdue;
    Check(TravelLegs::AfterFailure(offMesh, FailReason::OffMesh) == Recovery::Abort && !offMesh.leaveFailed,
          "a bot off the mesh still ends its trip after a leave");
    Trip died = overdue;
    died.deaths = 1;
    Check(
        TravelLegs::AfterFailure(died, FailReason::Death) == Recovery::Replan && died.replans == 1 && !died.leaveFailed,
        "a death on a leave's walk is no failed leave: a counted replan");
    Trip twice = overdue;
    twice.replans = TravelLegs::MAX_REPLANS;
    twice.leaveFailed = true;
    twice.shortcut = Shortcut::None;
    Check(TravelLegs::AfterFailure(twice, FailReason::NoWalk) == Recovery::Abort,
          "without a leave in hand the replans' bound holds");

    // A failed join: the same, by its own kind
    Trip failedJoin = joined;
    failedJoin.replans = TravelLegs::MAX_REPLANS;
    Check(TravelLegs::AfterFailure(failedJoin, FailReason::Stuck) == Recovery::Replan && failedJoin.joinFailed &&
              !failedJoin.leaveFailed && !failedJoin.stuckSeen,
          "a stuck join replans outside MAX_REPLANS and is no stuck walk of the route's");
    failedJoin.legs = {MakeLeg(LegType::Walk, beside, away, {0, 1, 2, 3, 4}, 60.0f)};
    TravelLegs::StartLeg(failedJoin, 0, 5000, nodeAt);
    Check(TravelLegs::AskJoin(failedJoin, beside, linkYards).empty(), "a failed join is not taken again by the replan");
    Trip pastJoin = joined;
    pastJoin.next = 2;
    Check(TravelLegs::AfterFailure(pastJoin, FailReason::NoPath) == Recovery::Replan && pastJoin.replans == 1 &&
              !pastJoin.joinFailed,
          "a failure past the joined node is the route's: a counted replan");
}

// pathing-2 PB12: a join goes to the near side of a link that comes back (the invariant above PairYards)
void CheckJoinComesBack()
{
    using TravelLegs::JoinCandidate;
    using TravelLegs::Waypoint;
    // The route's nodes: 0 before the link (3 yd from it: one place would be one waypoint), 1 its start, 2 its end, 3
    // beyond; before: the yards of the pair 0 to 1
    struct Asked
    {
        Trip trip;
        std::vector<JoinCandidate> candidates;
    };
    auto const askOf =
        [](std::vector<Point> const& points, bool reversed, bool first, float before, bool roadLink, Point const& bot)
    {
        Point const& a = points.front();
        Point const& b = points.back();
        std::vector<Point> const nodes = {{a.mapId, a.x + 3.0f, a.y, a.z}, a, b, {a.mapId, b.x + 900.0f, b.y, b.z}};
        auto const at = [&nodes](std::uint32_t node) { return nodes[node]; };
        auto const yards = [&](Waypoint const& from, Waypoint const& to)
        { return from.node == 0 && to.node == 1 ? before : -1.0f; };
        auto const linkOf = [&](Waypoint const& from, Waypoint const& to)
        {
            TravelLegs::StoredLink link;
            if (from.node != 1 || to.node != 2)
                return link;
            link.points = points;
            link.reversed = reversed;
            link.road = roadLink;
            if (reversed)
                std::reverse(link.points.begin(), link.points.end());
            return link;
        };
        Asked asked;
        std::vector<std::uint32_t> const route =
            first ? std::vector<std::uint32_t>{1, 2, 3} : std::vector<std::uint32_t>{0, 1, 2, 3};
        asked.trip.legs = {MakeLeg(LegType::Walk, bot, {a.mapId, b.x + 900.0f, b.y + 50.0f, b.z}, route, 400.0f)};
        TravelLegs::StartLeg(asked.trip, 0, 1000, at);
        asked.candidates = TravelLegs::AskJoinOn(asked.trip, bot, yards, linkOf);
        return asked;
    };

    // Two links of the graph that come back by the start (nodes 6268 to 12343 and 3096 to 14837), and the one of
    // trips 722 and 735, which runs away from it
    std::vector<Point> const hill = {
        {0, -9216.0f, -2216.0f, 66.0f}, {0, -9217.0f, -2213.0f, 66.0f}, {0, -9219.0f, -2209.0f, 66.0f},
        {0, -9220.0f, -2206.0f, 66.0f}, {0, -9222.0f, -2203.0f, 66.0f}, {0, -9223.0f, -2200.0f, 66.0f},
        {0, -9225.0f, -2197.0f, 66.0f}, {0, -9227.0f, -2197.0f, 66.0f}, {0, -9230.0f, -2198.0f, 65.0f},
        {0, -9231.0f, -2201.0f, 65.0f}, {0, -9231.0f, -2204.0f, 66.0f}, {0, -9232.0f, -2207.0f, 66.0f},
        {0, -9235.0f, -2208.0f, 66.0f}, {0, -9239.0f, -2210.0f, 66.0f}, {0, -9242.0f, -2210.0f, 66.0f},
        {0, -9246.0f, -2211.0f, 66.0f}, {0, -9249.0f, -2212.0f, 66.0f}, {0, -9252.0f, -2213.0f, 65.0f},
        {0, -9256.0f, -2214.0f, 64.0f}, {0, -9258.0f, -2216.0f, 64.0f}, {0, -9260.0f, -2217.0f, 64.0f},
        {0, -9261.0f, -2219.0f, 64.0f}, {0, -9261.0f, -2221.0f, 64.0f}, {0, -9260.0f, -2224.0f, 64.0f},
        {0, -9259.0f, -2227.0f, 64.0f}, {0, -9259.0f, -2230.0f, 64.0f}, {0, -9258.0f, -2233.0f, 64.0f},
        {0, -9256.0f, -2236.0f, 64.0f}, {0, -9253.0f, -2237.0f, 64.0f}, {0, -9251.0f, -2239.0f, 64.0f},
        {0, -9250.0f, -2239.0f, 64.0f}, {0, -9249.0f, -2242.0f, 64.0f}, {0, -9248.0f, -2245.0f, 67.0f},
        {0, -9248.0f, -2248.0f, 64.0f}, {0, -9246.0f, -2251.0f, 64.0f}, {0, -9244.0f, -2254.0f, 64.0f},
        {0, -9242.0f, -2258.0f, 64.0f}, {0, -9240.0f, -2261.0f, 64.0f}, {0, -9238.0f, -2264.0f, 64.0f},
        {0, -9237.0f, -2268.0f, 64.0f}, {0, -9235.0f, -2271.0f, 65.0f}, {0, -9233.0f, -2274.0f, 67.0f},
        {0, -9231.0f, -2278.0f, 69.0f}, {0, -9229.0f, -2281.0f, 72.0f}, {0, -9227.0f, -2284.0f, 75.0f},
        {0, -9225.0f, -2288.0f, 79.0f}, {0, -9223.0f, -2290.0f, 83.0f}};
    std::vector<Point> const coast = {
        {1, 958.0f, -4740.0f, 29.0f}, {1, 956.0f, -4743.0f, 28.0f}, {1, 954.0f, -4747.0f, 28.0f},
        {1, 951.0f, -4750.0f, 27.0f}, {1, 949.0f, -4753.0f, 25.0f}, {1, 947.0f, -4756.0f, 24.0f},
        {1, 945.0f, -4759.0f, 24.0f}, {1, 942.0f, -4762.0f, 24.0f}, {1, 939.0f, -4764.0f, 24.0f},
        {1, 937.0f, -4767.0f, 24.0f}, {1, 934.0f, -4769.0f, 24.0f}, {1, 931.0f, -4772.0f, 24.0f},
        {1, 929.0f, -4774.0f, 23.0f}, {1, 926.0f, -4777.0f, 23.0f}, {1, 923.0f, -4779.0f, 23.0f},
        {1, 921.0f, -4781.0f, 22.0f}, {1, 918.0f, -4783.0f, 22.0f}, {1, 915.0f, -4786.0f, 22.0f},
        {1, 913.0f, -4788.0f, 20.0f}, {1, 910.0f, -4790.0f, 20.0f}, {1, 907.0f, -4792.0f, 19.0f},
        {1, 905.0f, -4794.0f, 18.0f}, {1, 902.0f, -4796.0f, 16.0f}, {1, 899.0f, -4798.0f, 15.0f},
        {1, 896.0f, -4800.0f, 15.0f}, {1, 893.0f, -4802.0f, 17.0f}, {1, 889.0f, -4803.0f, 18.0f},
        {1, 885.0f, -4805.0f, 18.0f}, {1, 882.0f, -4807.0f, 17.0f}, {1, 878.0f, -4808.0f, 17.0f},
        {1, 875.0f, -4810.0f, 16.0f}, {1, 871.0f, -4811.0f, 16.0f}, {1, 867.0f, -4813.0f, 15.0f},
        {1, 864.0f, -4813.0f, 14.0f}, {1, 861.0f, -4813.0f, 14.0f}, {1, 857.0f, -4813.0f, 13.0f},
        {1, 854.0f, -4813.0f, 11.0f}, {1, 851.0f, -4813.0f, 11.0f}, {1, 847.0f, -4812.0f, 11.0f},
        {1, 844.0f, -4812.0f, 11.0f}, {1, 841.0f, -4812.0f, 11.0f}, {1, 838.0f, -4811.0f, 11.0f},
        {1, 835.0f, -4810.0f, 11.0f}, {1, 835.0f, -4810.0f, 11.0f}, {1, 835.0f, -4810.0f, 11.0f}};
    std::vector<Point> const straight = {
        {0, -9074.0f, -344.0f, 74.0f}, {0, -9071.0f, -342.0f, 74.0f}, {0, -9068.0f, -341.0f, 74.0f},
        {0, -9065.0f, -339.0f, 74.0f}, {0, -9061.0f, -337.0f, 74.0f}, {0, -9058.0f, -335.0f, 74.0f},
        {0, -9055.0f, -333.0f, 74.0f}, {0, -9052.0f, -331.0f, 74.0f}, {0, -9049.0f, -329.0f, 74.0f},
        {0, -9045.0f, -327.0f, 74.0f}, {0, -9042.0f, -325.0f, 74.0f}, {0, -9039.0f, -323.0f, 74.0f},
        {0, -9036.0f, -322.0f, 74.0f}, {0, -9033.0f, -320.0f, 74.0f}, {0, -9030.0f, -319.0f, 74.0f},
        {0, -9028.0f, -317.0f, 74.0f}, {0, -9024.0f, -316.0f, 74.0f}, {0, -9020.0f, -314.0f, 74.0f},
        {0, -9017.0f, -313.0f, 74.0f}, {0, -9013.0f, -312.0f, 74.0f}, {0, -9009.0f, -310.0f, 74.0f},
        {0, -9006.0f, -309.0f, 73.0f}, {0, -9002.0f, -308.0f, 72.0f}, {0, -8999.0f, -306.0f, 72.0f},
        {0, -8996.0f, -303.0f, 71.0f}, {0, -8993.0f, -301.0f, 72.0f}, {0, -8990.0f, -298.0f, 72.0f},
        {0, -8987.0f, -295.0f, 72.0f}, {0, -8985.0f, -292.0f, 72.0f}, {0, -8982.0f, -290.0f, 71.0f},
        {0, -8979.0f, -287.0f, 72.0f}, {0, -8978.0f, -283.0f, 73.0f}, {0, -8978.0f, -279.0f, 73.0f},
        {0, -8977.0f, -275.0f, 74.0f}, {0, -8977.0f, -271.0f, 74.0f}, {0, -8976.0f, -267.0f, 74.0f},
        {0, -8975.0f, -263.0f, 76.0f}, {0, -8975.0f, -259.0f, 77.0f}, {0, -8974.0f, -256.0f, 74.0f},
        {0, -8972.0f, -252.0f, 74.0f}, {0, -8971.0f, -248.0f, 74.0f}, {0, -8970.0f, -244.0f, 75.0f},
        {0, -8969.0f, -240.0f, 75.0f}, {0, -8967.0f, -237.0f, 76.0f}, {0, -8966.0f, -233.0f, 76.0f},
        {0, -8965.0f, -229.0f, 76.0f}, {0, -8964.0f, -225.0f, 77.0f}, {0, -8963.0f, -221.0f, 77.0f},
        {0, -8961.0f, -218.0f, 77.0f}, {0, -8960.0f, -214.0f, 77.0f}, {0, -8959.0f, -210.0f, 77.0f},
        {0, -8958.0f, -206.0f, 78.0f}, {0, -8957.0f, -202.0f, 78.0f}};

    // The yards before the link that leave its point `last` the route's yards `bound` (the trip's join row)
    auto const beforeOf = [](std::vector<Point> const& points, std::uint32_t last, float bound, Point const& bot)
    {
        float yards = TravelRoute::Distance(bot, {points[0].mapId, points[0].x + 3.0f, points[0].y, points[0].z});
        for (std::uint32_t index = 1; index <= last; ++index)
            yards += TravelRoute::Distance(points[index - 1], points[index]);
        return bound - yards;
    };
    Point const hillStart{0, -9275.8f, -2283.4f, 64.0f};
    Asked hillJoin = askOf(hill, false, false, beforeOf(hill, 4, 149.5f, hillStart), false, hillStart);
    Check(hillJoin.candidates.size() >= 2 && hillJoin.candidates[0].ask.point == 39 &&
              hillJoin.candidates[1].ask.point == 4 && hillJoin.candidates[0].ask.boundYards == TravelLegs::LEAVE_YARDS,
          "join, a link that comes back: its near side is asked before the farthest point of the route's yards");
    Trip hillRound = hillJoin.trip;
    Check(TravelLegs::TakeJoin(hillJoin.trip, hillJoin.candidates, {45.0f, 120.0f}) &&
              hillJoin.trip.waypoints[1].node == 1 && hillJoin.trip.waypoints[1].at.x == hill[39].x &&
              hillJoin.trip.waypoints[2].node == 2,
          "join, a link that comes back: the walk joins it at its near side and goes on to its far node");
    Check(TravelLegs::TakeJoin(hillRound, hillJoin.candidates, {std::nullopt, 120.0f}) &&
              hillRound.waypoints[1].at.x == hill[4].x,
          "join, a link that comes back: no way to its near side (a wall): the farthest point, as before");
    Point const coastStart{coast[0].mapId, 865.6f, -4813.6f, 14.0f};
    Asked const coastJoin = askOf(coast, false, false, beforeOf(coast, 5, 149.0f, coastStart), false, coastStart);
    std::cout << "join, links that come back: points " << hillJoin.candidates[0].ask.point << " and "
              << coastJoin.candidates[0].ask.point << "\n";
    Check(coastJoin.candidates.size() >= 2 && coastJoin.candidates[0].ask.point == 33 &&
              coastJoin.candidates[1].ask.point == 5,
          "join, a link that comes back within 2 yd of the start: that point first");
    Asked const trip722 = askOf(straight, false, true, 0.0f, false, {straight[0].mapId, -9070.2f, -305.8f, 73.9f});
    Asked const trip735 = askOf(straight, false, true, 0.0f, false, {straight[0].mapId, -9064.7f, -320.6f, 73.9f});
    std::cout << "join, trips 722 and 735: points " << trip722.candidates[0].ask.point << " and "
              << trip735.candidates[0].ask.point << "\n";
    Check(trip722.candidates.size() == 1 && trip722.candidates[0].ask.point == 37 && trip735.candidates.size() == 1 &&
              trip735.candidates[0].ask.point == 40,
          "join, a link that runs away: trips 722 and 735 join where they did, by one ask");

    // Searched over drawn links with bends and hairpins: a mesh with ways to some points only
    int joins = 0;
    int cameBack = 0;
    int broken = 0;
    int extraAsks = 0;
    int order = 0;
    for (int seed = 0; seed < 20000; ++seed)
    {
        std::mt19937 random(static_cast<std::uint32_t>(seed));
        auto const draw = [&random](float low, float high)
        { return std::uniform_real_distribution<float>(low, high)(random); };
        std::vector<Point> points = {{0, 0.0f, 0.0f, 0.0f}};
        float heading = draw(0.0f, 6.2831853f);
        int const count = 10 + static_cast<int>(random() % 90);
        while (static_cast<int>(points.size()) < count)
        {
            Point const last = points.back();
            points.push_back({0, last.x + 4.0f * std::cos(heading), last.y + 4.0f * std::sin(heading), 0.0f});
            unsigned const turn = random() % 20;
            heading += turn == 0 ? 3.0f : turn == 1 ? draw(-1.6f, 1.6f) : draw(-0.1f, 0.1f);
        }
        Point const bot{0, draw(-90.0f, 90.0f), draw(-90.0f, 90.0f), 0.0f};
        bool const first = random() % 2 != 0;
        Asked asked = askOf(points, random() % 2 != 0, first, draw(0.0f, 60.0f), random() % 4 == 0, bot);
        std::uint32_t const salt = random();
        auto const mesh = [&](Point const& to) -> std::optional<float>
        {
            std::uint32_t const drawn = (static_cast<std::uint32_t>(std::fabs(to.x) * 977.0f) ^
                                         static_cast<std::uint32_t>(std::fabs(to.y) * 1553.0f) ^ salt) *
                                            2654435761u >>
                                        28;
            if (drawn < 3)
                return std::nullopt;
            return TravelRoute::Distance(bot, to) * (1.0f + 0.1f * static_cast<float>(drawn - 3));
        };
        std::vector<std::optional<float>> walked;
        int stored = 0;
        for (JoinCandidate const& candidate : asked.candidates)
        {
            walked.push_back(mesh(candidate.ask.to));
            stored += candidate.ask.point != TravelWalk::NO_POINT;
        }
        extraAsks += stored == 2;
        order += stored > 2 || (stored == 2 && asked.candidates[0].ask.point <= asked.candidates[1].ask.point &&
                                asked.candidates[0].ask.point != TravelWalk::NO_POINT &&
                                asked.candidates[1].ask.point != TravelWalk::NO_POINT);
        if (!TravelLegs::TakeJoin(asked.trip, asked.candidates, walked) || asked.trip.waypoints[1].node != 1)
            continue;
        Point const& at = asked.trip.waypoints[1].at;
        std::size_t joined = points.size();
        for (std::size_t index = 0; index < points.size() && joined == points.size(); ++index)
            if (TravelRoute::Distance(points[index], at) < 0.001f)
                joined = index;
        if (joined == points.size() || joined == 0)
            continue;  // the link's start is its node, no stored point's join
        ++joins;
        std::size_t nearest = joined;
        for (std::size_t index = joined + 1; index < points.size(); ++index)
            if (TravelRoute::Distance(bot, points[index]) < TravelRoute::Distance(bot, points[nearest]))
                nearest = index;
        if (TravelRoute::Distance(bot, points[nearest]) >= TravelRoute::Distance(bot, at) - TravelWalk::REACH_YARDS)
            continue;
        ++cameBack;
        // A later point nearer to the bot: right only where its way is none or over the bound (at most LEAVE_YARDS, or
        // the route's yards to it, which are no less than the joined point's and the points' between)
        std::optional<float> const way = mesh(points[nearest]);
        float yards = TravelRoute::Distance(bot, at);
        for (std::size_t index = joined + 1; index <= nearest; ++index)
            yards += TravelRoute::Distance(points[index - 1], points[index]);
        broken += way && *way <= std::min(yards, TravelLegs::LEAVE_YARDS);
    }
    std::cout << "join, drawn links: " << joins << " joins at a stored point, " << extraAsks << " with a second ask, "
              << cameBack << " with a nearer later point the mesh had no way to, " << broken << " broken\n";
    Check(joins > 2000 && extraAsks > 500 && cameBack > 50, "join, drawn links: both kinds of link are drawn");
    Check(!broken, "join, drawn links: no later point of the joined link is 10 yd nearer unless the mesh had no way");
    Check(!order, "join, drawn links: at most one more ask a link, its later point first");
}

// pathing-2 PB13f: a portal's own use forgets the walk's order, so its landing moves nothing; a foreign teleport
// before the use, or on a walk, is measured from the order and still moves the trip
// Dungeons-4 WJ16b: a lasting refusal at a door ends the trip in the same tick; a passing one and a merely slow portal
void CheckDoorRefused()
{
    Trip trip = StartedTrip({MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)});
    Check(TravelLegs::AfterFailure(trip, FailReason::PortalRefused) == TravelLegs::Recovery::Abort && !trip.replans,
          "door: a lasting refusal aborts the trip with no replan");

    Trip slow = StartedTrip({MakeLeg(LegType::Portal, NODES[2], NODES[3], {2, 3}, 3.0f)});
    slow.triggered = true;
    std::uint32_t const start = slow.legStartMs;
    Observation at = At(NODES[2], start + 19000);
    Check(TravelLegs::StepLeg(slow, at).act == Act::Wait, "door: a portal merely slow still waits at 19 s");

    TravelLegs::DoorWaits(slow, start + 19000);
    at.nowMs = start + 19000 + TravelLegs::DOOR_RETRY_MS - 1;
    Check(!slow.triggered && TravelLegs::StepLeg(slow, at).act == Act::Wait, "door: a passing refusal waits 10 s");
    at.nowMs = start + 19000 + TravelLegs::DOOR_RETRY_MS;
    Check(TravelLegs::StepLeg(slow, at).act == Act::UseTrigger, "door: then the trigger is used again");
}

void CheckPortalLanding()
{
    struct Order
    {
        float x{0.0f};
        bool given{false};
        float To(float landing) const { return given ? std::fabs(landing - x) : -1.0f; }
    };
    constexpr float LANDING = 5000.0f;  // the portal's exit, far beyond a direct walk from the order
    Order const given{10.0f, true};
    for (LegType const type : {LegType::Portal, LegType::StaticPortal})
    {
        Trip trip = StartedTrip({MakeLeg(type, NODES[2], NODES[3], {2, 3}, 3.0f)});
        Order order = given;
        Check(TravelLegs::TeleportMoves(order.To(LANDING)), "portal landing: a teleport before the use moves the trip");
        TravelLegs::UsePortalNote(trip, [&] { order = Order{}; });
        Check(trip.triggered && !TravelLegs::TeleportMoves(order.To(LANDING)),
              "portal landing: the portal's own teleport moves nothing");
    }
    Order const walking = given;
    Check(TravelLegs::TeleportMoves(walking.To(LANDING)) && !TravelLegs::TeleportMoves(walking.To(50.0f)),
          "portal landing: a foreign teleport on a walk moves the trip, a short hop does not");
}

// Pathing-2 PB11a: the search over drawn routes for the invariant of an order through a node (TravelWalkRules.h, before
// ThroughTarget). A drawn walk leg: links that turn by up to 180 degrees at each node, with stored points (some stored
// against the walk, some sparse, some links without any). Its ground either lies between ridges (the mesh's way follows
// the links, each lane 4 to 8 yd beside the straight line, so a hairpin's lanes lie close) or is open (the way is the
// straight line). The walker runs its last order between ticks, stands at its end, and may be stopped anywhere, pushed
// aside and made to order anew; the follower's tick is the rules' own calls in the order PB11b makes them
enum class ThroughMutant
{
    None,
    NoNote,           // NotePassed is never called
    NoNearness,       // (c) left out: the mesh's way is taken wherever it runs
    NoteAfterFailure  // a failure is read before the pass is booked
};

struct DrawnRoute
{
    std::vector<Point> nodes;
    std::vector<std::vector<Point>> links;  // stored points, in walking order
    std::vector<bool> reversed;             // held the other way round, as PickRows finds them
    std::vector<Point> ground;              // the walkable line through all nodes
    std::vector<float> yards;               // along the ground, per ground point
    std::vector<float> nodeYards;           // along the ground, per node
    bool open{false};
};

struct ThroughRun
{
    bool passedInOrder{true};  // every node passed once, in order, near it or on the next link's line
    bool nothingBehind{true};
    bool oneOutcome{true};
    bool blameRight{true};
    bool neverStood{true};
    int through{0};  // nodes passed on an order through them
    int refused{0};  // nodes whose order (c) refused

    bool All() const { return passedInOrder && nothingBehind && oneOutcome && blameRight && neverStood; }
};

float YardsToSegment(Point const& at, Point const& a, Point const& b)
{
    return TravelWalk::FootOn(std::vector<Point>{}, false, at, a, b).away;
}

DrawnRoute DrawRoute(std::mt19937& random, float shortest)
{
    auto const draw = [&random](float low, float high)
    { return std::uniform_real_distribution<float>(low, high)(random); };
    for (;;)
    {
        DrawnRoute route;
        route.open = draw(0.0f, 1.0f) < 0.4f;
        std::size_t const count = 3 + random() % 6;
        float heading = 0.0f;
        route.nodes.push_back({0, 0.0f, 0.0f, 0.0f});
        route.ground.push_back(route.nodes.back());
        for (std::size_t link = 0; link < count; ++link)
        {
            // A third of the bends are slight, the rest anything up to a hairpin
            float const bend = draw(0.0f, 1.0f) < 0.33f ? 0.3f : 3.14159265f;
            heading += draw(-bend, bend);
            float const length = draw(shortest, 220.0f);
            float const lane = route.open ? 0.0f : draw(4.0f, 8.0f);
            float const spacing = draw(0.0f, 1.0f) < 0.2f ? draw(40.0f, 120.0f) : draw(4.0f, 12.0f);
            Point const from = route.nodes.back();
            auto const at = [&](float along, float aside)
            {
                return Point{0, from.x + along * std::cos(heading) - aside * std::sin(heading),
                             from.y + along * std::sin(heading) + aside * std::cos(heading), 0.0f};
            };
            std::vector<Point> points;
            bool const bare = draw(0.0f, 1.0f) < 0.1f;
            if (!bare)
            {
                points.push_back(from);
                for (float along = spacing; along < length - 3.0f; along += spacing)
                    points.push_back(at(along, lane));
                points.push_back(at(length, 0.0f));
            }
            for (Point const& point : points)
                if (TravelWalk::Distance(point, route.ground.back()) > 0.0f)
                    route.ground.push_back(point);
            route.nodes.push_back(at(length, 0.0f));
            if (bare)
                route.ground.push_back(route.nodes.back());
            route.reversed.push_back(random() % 2 == 0);
            route.links.push_back(std::move(points));
        }
        // A node that lies on the link before the one that leads to it is passed there, as before this step: not drawn
        bool apart = true;
        for (std::size_t link = 0; link + 1 < count; ++link)
            apart = apart && TravelWalk::FootOn(route.links[link], false, route.nodes[link + 2], route.nodes[link],
                                                route.nodes[link + 1])
                                     .away > 12.0f;
        if (!apart)
            continue;
        route.yards.push_back(0.0f);
        for (std::size_t index = 1; index < route.ground.size(); ++index)
            route.yards.push_back(route.yards.back() +
                                  TravelWalk::Distance(route.ground[index - 1], route.ground[index]));
        std::size_t index = 0;
        for (Point const& node : route.nodes)
        {
            while (TravelWalk::Distance(route.ground[index], node) > 0.001f)
                ++index;
            route.nodeYards.push_back(route.yards[index]);
        }
        return route;
    }
}

ThroughRun WalkDrawnRoute(DrawnRoute const& route, std::mt19937& random, float speed, float longestTick,
                          bool interrupted, ThroughMutant mutant)
{
    auto const draw = [&random](float low, float high)
    { return std::uniform_real_distribution<float>(low, high)(random); };
    ThroughRun run;
    std::size_t const count = route.links.size();
    std::vector<std::uint32_t> nodes;
    for (std::uint32_t node = 0; node <= count; ++node)
        nodes.push_back(node);
    Trip trip;
    // A leg after it, so that its last node is no goal; no clock runs out in here
    trip.legs = {MakeLeg(LegType::Walk, route.nodes.front(), route.nodes.back(), nodes, 1e5f),
                 MakeLeg(LegType::Walk, route.nodes.back(), {0, 9e4f, 9e4f, 0.0f}, {}, 1e5f)};
    TravelLegs::StartLeg(trip, 0, 1000, [&route](std::uint32_t node) { return route.nodes[node]; });
    if (trip.waypoints.size() != count + 1)
        return {false, false, false, false, false};

    using Row = TravelLegs::LinkRowOf<std::vector<Point>>;
    auto const linkOf = [&route](std::uint32_t from, std::uint32_t)
    {
        std::vector<Point> points = route.links[from];
        if (route.reversed[from])
            std::reverse(points.begin(), points.end());
        return Row{points, route.reversed[from], points.empty() ? TravelWalk::NO_LINK : from};
    };
    // The place on the ground after so many yards
    auto const placeAt = [&route](float yards)
    {
        for (std::size_t index = 1; index < route.ground.size(); ++index)
            if (yards <= route.yards[index])
            {
                Point const& a = route.ground[index - 1];
                Point const& b = route.ground[index];
                float const share = (yards - route.yards[index - 1]) / (route.yards[index] - route.yards[index - 1]);
                return Point{0, a.x + (b.x - a.x) * share, a.y + (b.y - a.y) * share, 0.0f};
            }
        return route.ground.back();
    };

    Point bot = route.nodes.front();
    float truth = 0.0f;        // the bot's yards along the ground between ridges
    float aside = 0.0f;        // how far it was pushed off the ground
    bool passedAside = false;  // the last pass was booked there, on the next lane: the bot walks back to its node first
    std::vector<Point> way{bot};
    std::vector<float> wayTruth{0.0f};
    std::vector<int> booked(count, 0);
    std::vector<float> nearest(count + 1, 1e9f);  // the walked line's least yards to each node
    std::vector<bool> refusedAt(count + 1, false);
    std::size_t reachedNodes = 1;  // nodes the walked line came to, in order: the next one is watched
    nearest[0] = 0.0f;
    int const failTick = static_cast<int>(random() % 40);
    float orderedTo = -1.0f;
    bool stopped = false;

    for (int tick = 0; tick < 1500; ++tick)
    {
        // The follower's tick
        std::uint32_t const before = trip.next;
        bool const byThrough = trip.walk.through;
        auto const blame = [&]
        {
            // Between ridges only is the bot's link known; near a node either of its links is right
            if (tick != failTick || route.open || aside > 0.0f)
                return;
            std::pair<std::uint32_t, std::uint32_t> const named = TravelLegs::StuckEdge(trip);
            if (named.first == TravelLegs::NO_NODE)
                return;
            if (passedAside && truth < route.nodeYards[named.first])
                return;
            float const slack = TravelLegs::WAYPOINT_YARDS + 0.1f;
            run.blameRight = run.blameRight && truth >= route.nodeYards[named.first] - slack &&
                             truth <= route.nodeYards[named.second] + slack;
        };
        if (mutant == ThroughMutant::NoteAfterFailure)
            blame();
        if (mutant != ThroughMutant::NoNote)
            if (std::optional<TravelWalk::LinkWalk> const left = TravelLegs::NotePassed(trip, bot, linkOf))
            {
                ++booked[left->from];
                ++run.through;
                passedAside = aside > 0.0f;
                float const line =
                    TravelWalk::FootOn(route.links[before], false, bot, route.nodes[before], route.nodes[before + 1])
                        .away;
                run.passedInOrder = run.passedInOrder && trip.next == before + 1 &&
                                    (nearest[before] <= TravelLegs::WAYPOINT_YARDS + 0.01f ||
                                     (interrupted && line <= TravelWalk::REACH_YARDS));
            }
        if (mutant != ThroughMutant::NoteAfterFailure)
            blame();
        TravelWalk::LinkWalk const walkBefore = trip.walk;
        std::uint32_t const nextBefore = trip.next;
        Decision const step = Step(trip, At(bot, 1000));
        std::pair<std::uint32_t, std::uint32_t> const edge = TravelLegs::StuckEdge(trip);
        if (walkBefore.Active() && !walkBefore.On(edge.first, edge.second))
        {
            ++booked[walkBefore.from];
            trip.walk = {};
        }
        for (std::uint32_t node = nextBefore; node < trip.next; ++node)
            run.passedInOrder =
                run.passedInOrder && TravelWalk::Distance(bot, route.nodes[node]) <= TravelLegs::WAYPOINT_YARDS;
        if (step.act == Act::Done)
        {
            for (int const outcomes : booked)
                run.oneOutcome = run.oneOutcome && outcomes == 1;
            for (std::size_t node = 1; node < count; ++node)
                run.refused += refusedAt[node];
            return run;
        }
        if (step.act != Act::Walk)
            break;

        // The order: the link's own (WalkLinkTarget), else through its node
        Row const row = linkOf(edge.first, edge.second);
        Point const& far = route.nodes[edge.second];
        if (!trip.walk.On(edge.first, edge.second))
            TravelWalk::Begin(trip.walk, edge.first, edge.second, row.link, row.points, row.reversed,
                              route.nodes[edge.first], far);
        std::uint32_t const own = TravelWalk::Target(trip.walk, row.points, bot, far);
        Point target = own == TravelWalk::NO_POINT ? far : TravelWalk::PointAt(row.points, row.reversed, own);

        // The mesh's way to a place, with the ground's yards of its points between ridges
        auto const search = [&](Point const& to, std::uint32_t link, std::vector<float>& yards)
        {
            std::vector<Point> points{bot};
            yards = {truth};
            float goal = route.nodeYards[link];
            for (std::size_t index = 0; index < route.ground.size(); ++index)
                if (route.yards[index] >= route.nodeYards[link] && route.yards[index] <= route.nodeYards[link + 1] &&
                    TravelWalk::Distance(route.ground[index], to) < 0.001f)
                    goal = route.yards[index];
            if (!route.open)
            {
                if (goal >= truth)
                {
                    for (std::size_t index = 0; index < route.ground.size(); ++index)
                        if (route.yards[index] > truth && route.yards[index] < goal)
                        {
                            points.push_back(route.ground[index]);
                            yards.push_back(route.yards[index]);
                        }
                }
                else
                {
                    for (std::size_t index = route.ground.size(); index-- > 0;)
                        if (route.yards[index] < truth && route.yards[index] > goal)
                        {
                            points.push_back(route.ground[index]);
                            yards.push_back(route.yards[index]);
                        }
                }
            }
            points.push_back(to);
            yards.push_back(goal);
            return points;
        };
        std::vector<float> yards;
        std::vector<Point> found;
        std::uint32_t targetLink = edge.first;
        while (std::optional<TravelLegs::ThroughOrder> const order = TravelLegs::OrderThrough(trip, bot, linkOf))
        {
            std::vector<Point> const beyond = search(order->at, edge.second, yards);
            TravelWalk::EngineAnswer answer;
            answer.result = true;
            answer.type = TravelWalk::PATH_NORMAL;
            bool const taken =
                TravelWalk::JudgeThrough(trip.walk, order->point, answer,
                                         mutant == ThroughMutant::NoNearness ? std::vector<Point>{far} : beyond, far);
            if (taken)
            {
                target = order->at;
                targetLink = edge.second;
                found = beyond;
                break;
            }
            // Refused before any order ran through: the bot halts at the node, as without the rule
            if (!trip.walk.through)
                refusedAt[edge.second] = true;
        }
        if (found.empty())
            found = search(target, targetLink, yards);

        // Nothing behind: not behind a node the walked line came to, nor behind the bot on the ground
        float const targetYards = yards.back();
        run.nothingBehind = run.nothingBehind && targetYards >= route.nodeYards[reachedNodes - 1] - 0.01f &&
                            (route.open || targetYards >= truth - TravelLegs::WAYPOINT_YARDS);
        if (targetYards != orderedTo || stopped)
        {
            way = found;
            wayTruth = yards;
            orderedTo = targetYards;
            stopped = false;
        }
        if (byThrough && trip.next == before && !trip.walk.through)
            run.passedInOrder = false;  // an order through the node was taken back

        // The bot runs until the next tick
        float left = draw(0.1f, longestTick) * speed;
        bool const stop = interrupted && draw(0.0f, 1.0f) < 0.1f;
        if (stop)
            left *= draw(0.0f, 1.0f);
        while (way.size() > 1 && left > 0.0f)
        {
            float const piece = TravelWalk::Distance(way[0], way[1]);
            float const share = piece > left ? left / piece : 1.0f;
            Point const to{0, way[0].x + (way[1].x - way[0].x) * share, way[0].y + (way[1].y - way[0].y) * share, 0.0f};
            // The nodes to come only: a drawn route may cross itself
            for (std::size_t node = trip.next; node <= count && node <= trip.next + 1; ++node)
                nearest[node] = std::min(nearest[node], YardsToSegment(route.nodes[node], way[0], to));
            truth = wayTruth[0] + (wayTruth[1] - wayTruth[0]) * share;
            bot = to;
            left -= piece;
            if (share < 1.0f)
            {
                way[0] = to;
                wayTruth[0] = truth;
                break;
            }
            aside = 0.0f;  // back on the ground
            way.erase(way.begin());
            wayTruth.erase(wayTruth.begin());
        }
        // The nodes come to, in order; between ridges by the ground's own yards
        while (reachedNodes <= count &&
               (route.open ? trip.next > reachedNodes || (trip.next == reachedNodes && nearest[reachedNodes] < 0.5f)
                           : truth > route.nodeYards[reachedNodes]))
            ++reachedNodes;
        if (way.size() == 1 && left > 0.0f && !stop)
            for (std::size_t node = 1; node < count; ++node)
                if (!refusedAt[node] && TravelWalk::Distance(bot, route.nodes[node]) < 0.5f)
                    run.neverStood = false;
        if (stop)
        {
            stopped = true;
            if (random() % 2)
            {
                aside = draw(1.0f, 30.0f);
                float const heading = draw(0.0f, 6.2831853f);
                Point const ground = route.open ? bot : placeAt(truth);
                Point const pushed{0, ground.x + aside * std::cos(heading), ground.y + aside * std::sin(heading), 0.0f};
                // Not onto the node after the next: StepLeg skips a link so, as before this step
                if (trip.next < count &&
                    TravelWalk::Distance(pushed, route.nodes[trip.next + 1]) <= TravelLegs::WAYPOINT_YARDS)
                    aside = 0.0f;
                else
                    bot = pushed;
            }
        }
    }
    run.passedInOrder = false;  // the walk never ended
    return run;
}

void CheckThroughNodes()
{
    struct Tally
    {
        int routes{0};
        int order{0};
        int behind{0};
        int outcome{0};
        int blame{0};
        int stood{0};
        int through{0};
        int refused{0};
    };
    // steady: ticks up to 5 s and no link shorter than such a tick's walk, where the bot must never stand at a node
    auto const search = [](ThroughMutant mutant, bool steady, bool interrupted, int routes)
    {
        Tally tally;
        for (int seed = 0; seed < routes; ++seed)
        {
            std::mt19937 random(static_cast<std::uint32_t>(seed));
            float const speed = seed % 2 ? 7.0f : 14.0f;
            DrawnRoute const route = DrawRoute(random, steady ? speed * 5.0f + 5.0f : 13.0f);
            ThroughRun const run = WalkDrawnRoute(route, random, speed, steady ? 5.0f : 6.0f, interrupted, mutant);
            ++tally.routes;
            tally.order += !run.passedInOrder;
            tally.behind += !run.nothingBehind;
            tally.outcome += !run.oneOutcome;
            tally.blame += !run.blameRight;
            tally.stood += steady && !run.neverStood;
            tally.through += run.through;
            tally.refused += run.refused;
        }
        std::cout << "through nodes: mutant " << static_cast<int>(mutant) << (steady ? " steady" : " any")
                  << (interrupted ? " interrupted" : "") << ": " << tally.routes << " routes, " << tally.through
                  << " nodes passed on an order through them, " << tally.refused << " refused; broken: order "
                  << tally.order << ", behind " << tally.behind << ", outcome " << tally.outcome << ", blame "
                  << tally.blame << ", stood " << tally.stood << "\n";
        return tally;
    };
    constexpr int ROUTES = 4000;
    for (bool const steady : {true, false})
        for (bool const interrupted : {false, true})
        {
            Tally const tally = search(ThroughMutant::None, steady, interrupted, ROUTES);
            Check(tally.through > ROUTES && tally.refused > 0,
                  "through nodes: the drawn routes hold both kinds of node");
            Check(!tally.order, "through nodes: every node is passed once and in order");
            Check(!tally.behind, "through nodes: no order's target lies behind the bot");
            Check(!tally.outcome, "through nodes: each link books one outcome, on itself");
            Check(!tally.blame, "through nodes: a failure names the link the bot is on");
            Check(!tally.stood, "through nodes: the bot never stands at an inner node");
        }
    Tally const noNote = search(ThroughMutant::NoNote, true, false, ROUTES);
    Check(noNote.order > 0, "mutant killed: a node passed between two ticks is never noted");
    Tally const noNearness = search(ThroughMutant::NoNearness, true, false, ROUTES);
    Check(noNearness.order > 0, "mutant killed: a hairpin's corner is cut");
    Tally const late = search(ThroughMutant::NoteAfterFailure, true, false, ROUTES);
    Check(late.blame > 0, "mutant killed: a failure read before the pass names the link left");
}

// PD21a: a flight goes on into the next fly leg, and a walk's "blocked" stamp does not end it
void CheckFlyLegHandOver()
{
    Leg const walk = MakeLeg(LegType::Walk, NODES[0], NODES[1], {0, 1}, 30.0f);
    Leg const fly = MakeLeg(LegType::Fly, NODES[1], NODES[2], {1, 2}, 30.0f);
    Leg const noOp = MakeLeg(LegType::Walk, NODES[2], NODES[2], {}, 0.0f);

    Trip const two = StartedTrip({walk, fly, fly, walk});
    Check(!TravelLegs::LandsAfter(two, 1), "a fly leg after a fly leg does not land");
    Check(TravelLegs::LandsAfter(two, 2), "a fly leg before a walk leg lands");
    Check(!TravelLegs::LandsAfter(StartedTrip({fly, noOp, fly}), 0), "a no-op walk between two fly legs is no landing");
    Check(TravelLegs::LandsAfter(StartedTrip({walk, fly}), 1), "the last fly leg lands");
    Check(TravelLegs::LandsAfter(StartedTrip({fly, noOp}), 0), "a fly leg before the trip's end walk lands");

    Check(TravelLegs::BlockedFailsLeg(LegType::Walk), "a blocked stamp fails a walk leg");
    Check(!TravelLegs::BlockedFailsLeg(LegType::Fly), "a blocked stamp does not fail a fly leg");
}

int main()
{
    CheckFullRoute();
    CheckFreeWalk();
    CheckGoneRound();
    CheckTimeouts();
    CheckProbedLimit();
    CheckStuckAndReplans();
    CheckRescueAsk();
    CheckRefusedEnd();
    CheckStuckAvoid();
    CheckWrongMapAndFare();
    CheckPredicates();
    CheckWaypointsAndAnswers();
    CheckResetAndDeadline();
    CheckFlightFailureAndDeadline();
    CheckEventSources();
    CheckStaticPortal();
    CheckPortalLanding();
    CheckWayBlockedEnd();
    CheckDeathsAndRecord();
    CheckTripDeaths();
    CheckSickEnd();
    CheckJoinedLanding();
    CheckSkyLanding();
    CheckStartRows();
    CheckFlyLeg();
    CheckFlyLegHandOver();
    CheckYardsAhead();
    CheckFlyLegMountOwner();
    CheckMountTries();
    CheckLanding();
    CheckPlaces();
    CheckClearLanding();
    CheckInTheAir();
    CheckFlyFlag();
    CheckFightStep();
    CheckCombatLanding();
    CheckBodyZ();
    CheckDescent();
    CheckCrossing();
    CheckLegHandOver();
    CheckStandTest();
    CheckCutCrossing();
    CheckFailedRows();
    CheckNoCrossing();
    CheckRefusedOrderWalk();
    CheckWayBlocked();
    CheckDoorRefused();
    CheckWaitClockAndLoss();
    CheckBack();
    CheckDeckReach();
    CheckCarWindow();
    CheckShortStandPhase();
    CheckNearStop();
    CheckFollowAboard();
    CheckFollowerOwesRide();
    CheckScanPace();
    CheckNoPlaceWithinLead();
    CheckCrossingOwnsTheBot();
    CheckAimedAtDocking();
    CheckMissedExit();
    CheckPlaceAndFight();
    CheckBoardedByIntent();
    CheckOffFirst();
    CheckDeckContact();
    CheckVesselLeave();
    CheckStranded();
    CheckTravelOnFoot();
    CheckTravelUpkeep();
    CheckFollowNearsEdge();
    CheckNextDeadline();
    CheckWalkStartWord();
    CheckShortcuts();
    CheckJoinComesBack();
    CheckThroughNodes();
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
