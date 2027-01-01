/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the route search (src/Ai/World/Rpg/RouteRules.h) on the shipped travel graph and the 3.3.5
// TaxiPath/TaxiNodes DBC files: the fixed snapshots a) - f) and the fare budget h) of TravelRoute::Selftest and the
// worker test g) of TravelRoute::ServiceSelftest (RouteSelftest.h) and the named places p) of TravelPlaces::Selftest
// (TravelPlaces.h); i) a trip's replans after
// stuck walks (TravelLegRules.h) on that graph; n) replans after walks off the graph the navmesh refused (WT56) at
// Thunder Bluff's foot and near a road node, and a source check that the planner holds no slope or climb rule; and
// w) a crossing through wait points on a hand-made graph; water) the water's price on a hand-made graph; x) the two
// ends of every ride on one map (WT70g); y) no walk leg holds a wait point's link and no transport leg is without a
// ride (WT70g-d and its review); z) an end at a node joins the graph there alone at no cost (NodeEnds, with a mutant
// per rule); q) the search without a goal (TravelRoute::CostsFrom, questing QS20) held against the trip's search node
// by node, on hand-made graphs and on the shipped graph from the starts of a logged seed. Usage: route-rules-selftest
// [module root] [dbc dir] [graph dir] [full] (defaults: the current directory, C:/Games/AzerothCore/Server/data/dbc,
// the shipped graph; full: q) holds every node of every start, minutes)
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "RouteRules.h"
#include "RouteSelftest.h"
#include "RouteService.h"
#include "TravelGraphSql.h"
#include "TravelLegRules.h"
#include "TravelPlaces.h"

namespace
{
// The record of failed attempts as the follower writes it at a leg's typed end (NewRpgTravelAction::LegFailed): the
// leg's key (TravelLegs::FailureOf) under its fail word, then AfterFailure. The replan's request carries the plain copy
// of the live entries (TravelLegs::NextRequest)
constexpr std::uint32_t RECORD_NOW_MS = 1000;
constexpr std::uint32_t RECORD_BASE_MS = 600 * 1000;

TravelLegs::Recovery Failed(FailedAttempts::Record& record, TravelLegs::Trip& trip, TravelLegs::FailReason reason,
                            TravelRoute::Point const& goal, TravelRoute::Point const& spot, bool spotClosed = false)
{
    if (TravelLegs::NotesFailure(trip, reason))
        FailedAttempts::NoteFailure(record, TravelLegs::FailWord(reason), TravelLegs::FailureOf(trip, goal, spot),
                                    RECORD_NOW_MS, RECORD_BASE_MS);
    return TravelLegs::AfterFailure(trip, reason, spotClosed);
}

TravelRoute::Request Copied(FailedAttempts::Record const& record, TravelRoute::Request const& request)
{
    TravelRoute::Request next =
        TravelLegs::NextRequest(request.snapshot, request.goal, FailedAttempts::LiveEntries(record, RECORD_NOW_MS));
    next.freeRides = request.freeRides;
    return next;
}

// i) Replans after stuck walks (the record's walk entries, through the request's copy) near a road node: a goal 60 yd
//    off is walked straight; stuck there, the new route runs through nodes; stuck on its first hop, the next starts at
//    another node; stuck on that one's goal hop, the next ends at another node (or there is none)
std::uint32_t StuckReplanSelftest(TravelGraph const& graph, std::vector<std::string>& failures,
                                  std::vector<std::string>& notes)
{
    using TravelLegs::FailReason;
    using TravelLegs::Recovery;
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back(what);
        return ok;
    };
    auto const nodeAt = [&graph](std::uint32_t index) -> TravelRoute::Point
    {
        TravelGraphNode const& node = graph.GetNode(index);
        return {node.mapId, node.x, node.y, node.z};
    };
    std::uint32_t road = TravelGraph::NO_NODE;
    for (std::uint32_t index = 0; index < graph.NodeCount() && road == TravelGraph::NO_NODE; ++index)
    {
        std::size_t walks = 0;
        for (TravelGraphLink const& link : graph.LinksOf(index))
            walks += link.type == TravelLinkType::Walk ? 1 : 0;
        if (walks >= 2)
            road = index;
    }
    if (!check(road != TravelGraph::NO_NODE, "i) no node with two walk links"))
        return checks;

    TravelRoute::Point const at = nodeAt(road);
    TravelRoute::Request request;
    request.snapshot.position = {at.mapId, at.x + 15.0f, at.y, at.z};
    request.goal = {at.mapId, at.x + 75.0f, at.y, at.z};
    TravelLegs::Trip trip;
    FailedAttempts::Record record;
    auto const replan = [&]() -> TravelRoute::Result
    {
        request = Copied(record, request);
        TravelRoute::Result route =
            TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{});
        trip.legs = route.legs;
        TravelLegs::StartLeg(trip, 0, 0, nodeAt);
        return route;
    };
    auto const firstNode = [](TravelRoute::Result const& route)
    {
        return route.legs.empty() || route.legs.front().nodes.empty() ? TravelGraph::NO_NODE
                                                                      : route.legs.front().nodes.front();
    };
    auto const lastNode = [](TravelRoute::Result const& route)
    {
        return route.legs.empty() || route.legs.back().nodes.empty() ? TravelGraph::NO_NODE
                                                                     : route.legs.back().nodes.back();
    };

    TravelRoute::Result const straight = replan();
    check(straight.ok && straight.legs.size() == 1 && straight.legs.front().nodes.empty(),
          "i) a goal 60 yd off is walked straight");
    check(Failed(record, trip, FailReason::Stuck, request.goal, request.snapshot.position) == Recovery::Replan &&
              TravelRoute::RefusalsOf(Copied(record, request)).AvoidsWalk(request.snapshot.position, request.goal),
          "i) stuck on the straight walk: a replan without it");
    TravelRoute::Result const viaNodes = replan();
    std::uint32_t const first = firstNode(viaNodes);
    if (!check(viaNodes.ok && first != TravelGraph::NO_NODE && trip.waypoints.size() >= 3 && trip.next == 1 &&
                   trip.waypoints[1].node == first,
               "i) the route without the straight walk runs through nodes"))
        return checks;

    check(Failed(record, trip, FailReason::Stuck, request.goal, request.snapshot.position) == Recovery::Replan &&
              TravelRoute::RefusalsOf(Copied(record, request)).AvoidsWalk(request.snapshot.position, nodeAt(first)),
          "i) stuck on the first hop: a replan without the walk to its node");
    TravelRoute::Result const around = replan();
    check(!around.ok || (firstNode(around) != TravelGraph::NO_NODE && firstNode(around) != first),
          "i) the route after a stuck first hop starts at another node");
    std::string summary = "i) node " + std::to_string(graph.GetNode(road).id) + ": straight, then via " +
                          std::to_string(viaNodes.legs.front().nodes.size()) + " nodes, then " +
                          (around.ok ? "around via " + std::to_string(around.legs.front().nodes.size()) + " nodes"
                                     : std::string(TravelRoute::FailureWord(around.failure)));
    if (around.ok && trip.waypoints.size() >= 3)
    {
        trip.next = static_cast<std::uint32_t>(trip.waypoints.size() - 1);  // heading for the goal from the last node
        std::uint32_t const before = trip.waypoints[trip.next - 1].node;
        check(Failed(record, trip, FailReason::Stuck, request.goal, request.snapshot.position) == Recovery::Replan &&
                  before != TravelGraph::NO_NODE,
              "i) stuck on the goal hop: a replan");
        TravelRoute::Result const goalSide = replan();
        check(!goalSide.ok || (lastNode(goalSide) != before && lastNode(goalSide) != TravelGraph::NO_NODE),
              "i) the route after a stuck goal hop ends at another node");
        summary += goalSide.ok ? ", then to the goal from another node"
                               : std::string(", then ") + TravelRoute::FailureWord(goalSide.failure);
    }
    notes.push_back(summary);
    return checks;
}

// n) Walks off the graph (WT56): the planner's source holds no slope or climb rule (it proposes such walks by distance
//    alone; the bot's map thread probes them on the navmesh). With a model of the navmesh, the follower's refusals
//    (AfterFailure with NoWalk, from where the refused walk starts) never plan the same walk again, and the trip ends
//    in a route without a refused walk, in no route, or in an abort within MAX_REPLANS. Thunder Bluff's foot, whose
//    model refuses every walk off the graph between the mesa's top and the ground below; a road node whose goal 60 yd
//    off takes no walk from the start (the bot's start walks only along the graph): the first node's walk is refused
//    and the next route starts at another node; and one whose goal takes no walk to it (a goal in a closed building)
std::uint32_t NoWalkReplanSelftest(TravelGraph const& graph, std::filesystem::path const& root,
                                   std::vector<std::string>& failures, std::vector<std::string>& notes)
{
    using TravelRoute::Point;
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("n) " + what);
        return ok;
    };
    std::ifstream in(root / "src/Ai/World/Rpg/RouteRules.h", std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    std::string const source = text.str();
    check(source.find("GraphSearch") != std::string::npos, "RouteRules.h not read");
    for (char const* token : {"StraightWalk", "CLIMB_", "fabs(a.z - b.z)"})
        check(source.find(token) == std::string::npos, std::string("the planner's source holds ") + token);

    auto const nodeAt = [&graph](std::uint32_t index) -> Point
    {
        TravelGraphNode const& node = graph.GetNode(index);
        return {node.mapId, node.x, node.y, node.z};
    };
    auto const samePiece = [](std::pair<Point, Point> const& a, std::pair<Point, Point> const& b)
    {
        return TravelRoute::Distance(a.first, b.first) <= TravelLegs::WAYPOINT_YARDS &&
               TravelRoute::Distance(a.second, b.second) <= TravelRoute::SAME_WALK_YARDS;
    };
    struct Loop
    {
        bool proposedDirect{false};
        bool repeated{false};
        std::vector<std::pair<Point, Point>> refused;
        std::vector<TravelRoute::Result> routes;
        std::string outcome;
        std::string story;
    };
    // Plans, refuses the first walk off the graph the model refuses, replans from that walk's start, until a route
    // takes no refused walk, there is no route or the trip aborts
    auto const loop = [&](TravelRoute::Request request, auto const& refuses)
    {
        Loop run;
        TravelLegs::Trip trip;
        FailedAttempts::Record record;
        for (std::uint32_t round = 0; round <= TravelLegs::MAX_REPLANS + 1u && run.outcome.empty(); ++round)
        {
            request = Copied(record, request);
            TravelRoute::Result const route =
                TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{});
            run.routes.push_back(route);
            if (!route.ok)
            {
                run.outcome = TravelRoute::FailureWord(route.failure);
                break;
            }
            if (round == 0)
                run.proposedDirect = route.legs.size() == 1 && route.legs.front().type == TravelRoute::LegType::Walk &&
                                     route.legs.front().nodes.empty();
            trip.legs = route.legs;
            bool found = false;
            for (std::uint32_t i = 0; i < trip.legs.size() && !found; ++i)
            {
                if (trip.legs[i].type != TravelRoute::LegType::Walk || TravelLegs::IsNoOp(trip.legs[i]))
                    continue;
                TravelLegs::StartLeg(trip, i, 0, nodeAt);
                for (std::uint32_t k = 1; k < trip.waypoints.size() && !found; ++k)
                {
                    TravelLegs::Waypoint const& from = trip.waypoints[k - 1];
                    TravelLegs::Waypoint const& to = trip.waypoints[k];
                    if ((from.node != TravelGraph::NO_NODE && to.node != TravelGraph::NO_NODE) || !refuses(from, to))
                        continue;
                    std::pair<Point, Point> const piece{from.at, to.at};
                    for (auto const& before : run.refused)
                        run.repeated = run.repeated || samePiece(before, piece);
                    run.refused.push_back(piece);
                    trip.next = k;
                    found = true;
                    run.story += from.node == TravelGraph::NO_NODE && to.node == TravelGraph::NO_NODE ? " direct"
                                 : to.node == TravelGraph::NO_NODE                                    ? " to the goal"
                                                                                                      : " to a node";
                    request.snapshot.position = from.at;  // the follower refuses a walk where it starts
                }
            }
            if (!found)
            {
                run.outcome = "a route of";
                for (TravelRoute::Leg const& leg : route.legs)
                    run.outcome += std::string(" ") + TravelRoute::LegTypeWord(leg.type);
                break;
            }
            if (Failed(record, trip, TravelLegs::FailReason::NoWalk, request.goal, request.snapshot.position) ==
                TravelLegs::Recovery::Abort)
                run.outcome = "abort:no_walk";
        }
        return run;
    };
    auto const firstNode = [](TravelRoute::Result const& route)
    {
        return !route.ok || route.legs.empty() || route.legs.front().nodes.empty() ? TravelGraph::NO_NODE
                                                                                   : route.legs.front().nodes.front();
    };

    // Thunder Bluff: the mesa's top is its own mesh
    Point const bluffFoot{1, -1290.7f, 172.0f, 67.4f};
    Point const bluffTop{1, -1283.0f, 108.0f, 132.5f};
    auto const onTop = [&](Point const& at)
    { return at.mapId == 1 && at.z > 120.0f && std::hypot(at.x - bluffTop.x, at.y - bluffTop.y) < 150.0f; };
    auto const below = [&](Point const& at)
    { return at.mapId == 1 && at.z < 100.0f && std::hypot(at.x - bluffTop.x, at.y - bluffTop.y) < 250.0f; };
    TravelRoute::Request climb;
    climb.snapshot.position = bluffFoot;
    climb.snapshot.team = 1;
    climb.snapshot.level = 10;
    climb.snapshot.money = 10000;
    climb.snapshot.allowTransport = true;
    climb.goal = bluffTop;
    Loop const mesa = loop(climb, [&](TravelLegs::Waypoint const& from, TravelLegs::Waypoint const& to)
                           { return (onTop(from.at) && below(to.at)) || (below(from.at) && onTop(to.at)); });
    check(mesa.proposedDirect, "Thunder Bluff: the planner does not propose the 92 yd direct walk from the foot");
    check(!mesa.refused.empty() && !mesa.repeated && !mesa.outcome.empty(),
          "Thunder Bluff: a refused walk was planned again, or the refusals did not end within MAX_REPLANS");
    notes.push_back("n) Thunder Bluff foot -> mesa, refused:" + mesa.story + ", then " + mesa.outcome);

    // A road node (two walk links) with a goal 60 yd off, as i)
    std::uint32_t road = TravelGraph::NO_NODE;
    for (std::uint32_t index = 0; index < graph.NodeCount() && road == TravelGraph::NO_NODE; ++index)
    {
        std::size_t walks = 0;
        for (TravelGraphLink const& link : graph.LinksOf(index))
            walks += link.type == TravelLinkType::Walk ? 1 : 0;
        if (walks >= 2)
            road = index;
    }
    if (!check(road != TravelGraph::NO_NODE, "no node with two walk links"))
        return checks;
    Point const at = nodeAt(road);
    TravelRoute::Request near;
    near.snapshot.position = {at.mapId, at.x + 15.0f, at.y, at.z};
    near.goal = {at.mapId, at.x + 75.0f, at.y, at.z};
    // The start takes the direct walk and the walk to the first route's first node only
    TravelRoute::Request viaNodes = near;
    TravelRoute::RefuseWalk(viaNodes, near.snapshot.position, near.goal);
    std::uint32_t const firstRefused =
        firstNode(TravelRoute::Search(graph, viaNodes, TravelRoute::StuckEdges{}, TravelRoute::Params{}));
    // AV5a: a creature that shut the way, midway on the direct walk: the route goes another way
    TravelRoute::Request shut = near;
    shut.blocked = {{1, at.mapId, at.x + 45.0f, at.y, at.z, 10.0f, 100.0f, 0}};
    TravelRoute::Result const round = TravelRoute::Search(graph, shut, TravelRoute::StuckEdges{}, {});
    TravelRoute::Refusals const shutOnly = TravelRoute::RefusalsOf(shut);
    check(shutOnly.AvoidsWalk(near.snapshot.position, near.goal) && !shutOnly.AvoidsWalk(near.goal, near.goal) &&
              firstNode(round) != TravelGraph::NO_NODE,
          "a shut circle on the direct walk is walked through");

    Loop const start = loop(near,
                            [&](TravelLegs::Waypoint const& from, TravelLegs::Waypoint const& to)
                            {
                                return TravelRoute::Distance(from.at, near.snapshot.position) <= 1.0f &&
                                       (to.node == TravelGraph::NO_NODE || to.node == firstRefused);
                            });
    check(start.proposedDirect && start.refused.size() == 2 && !start.repeated && start.routes.size() == 3 &&
              firstRefused != TravelGraph::NO_NODE && firstNode(start.routes[1]) == firstRefused &&
              (!start.routes[2].ok ||
               (firstNode(start.routes[2]) != TravelGraph::NO_NODE && firstNode(start.routes[2]) != firstRefused)),
          "road: after the direct walk and the walk to the first node were refused, the route does not start at "
          "another node");
    notes.push_back("n) road node " + std::to_string(graph.GetNode(road).id) + ", refused:" + start.story + ", then " +
                    start.outcome);
    // The goal takes no walk to it: every refusal is a new walk, and the trip ends
    Loop const closed =
        loop(near, [&](TravelLegs::Waypoint const&, TravelLegs::Waypoint const& to)
             { return to.node == TravelGraph::NO_NODE && TravelRoute::Distance(to.at, near.goal) < 1.0f; });
    check(!closed.repeated && closed.refused.size() >= 2 &&
              (closed.outcome == "abort:no_walk" || closed.outcome == "no route" ||
               closed.outcome == "no travel node on the goal map"),
          "road: a goal without a walk to it does not end the trip by refusals, or repeats one");
    notes.push_back("n) road node, closed goal, refused:" + closed.story + ", then " + closed.outcome);
    return checks;
}

// w) Wait points on a hand-made graph: land A (map 0) - wait point W1 - stop S1 = ship = stop S2 (map 1) - wait point
//    W2 - land B, with walks straight onto both stops that no route takes, and a second wait point W3 of S1 up a
//    cliff. The crossing is one transport leg W1, S1, S2, W2; without the wait points' links (the shipped graph's
//    shape) it is S1, S2 as before; a timed-out crossing leaves the ride out; no route walks through a stop over two
//    wait-point links
std::uint32_t WaitPointSelftest(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("w) " + what);
        return ok;
    };
    enum : std::uint32_t
    {
        A,
        W1,
        S1,
        S2,
        W2,
        B,
        W3
    };
    constexpr std::uint32_t SHIP = 20808;
    constexpr std::uint32_t SHIP_PERIOD_MS = 240000;  // an explicit test period: the wait is half of it
    constexpr float SHIP_RIDE_S = 90.0f;
    // near, far: the wait points of S1, S2; a stop with one is reached only through it (no tie with a direct walk)
    auto const build = [](TravelGraph& graph, bool near, bool far)
    {
        TravelGraphBuilder builder;
        builder.AddNode(A, "A", 0, 0.0f, 0.0f, 0.0f);
        builder.AddNode(W1, "W1dock", 0, 60.0f, 0.0f, 0.0f);
        builder.AddNode(S1, "S1", 0, 80.0f, 0.0f, 0.0f);
        builder.AddNode(S2, "S2", 1, 0.0f, 0.0f, 0.0f);
        builder.AddNode(W2, "W2dock", 1, 20.0f, 0.0f, 0.0f);
        builder.AddNode(B, "B", 1, 80.0f, 0.0f, 0.0f);
        builder.AddNode(W3, "W3dock", 0, 90.0f, 0.0f, 200.0f);
        // The ship's stored crossings (WT70c: no crossing, no ride): a boarding and a leaving row at both stops
        for (std::uint32_t stop = 0; stop < 2; ++stop)
            for (std::uint32_t direction = 0; direction < 2; ++direction)
            {
                TravelGraphBuilder::CrossingRow row;
                row.entry = SHIP;
                row.stop = stop;
                row.mapId = stop;
                row.x = stop ? 0.0f : 80.0f;
                row.direction = direction;
                builder.AddCrossing(row);
            }
        auto const link =
            [&builder](std::uint32_t from, std::uint32_t to, std::uint32_t type, std::uint32_t object, float distance)
        {
            for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
            {
                TravelGraphBuilder::LinkRow row;
                row.fromId = a;
                row.toId = b;
                row.type = type;
                row.object = object;
                row.distance = distance;
                row.extraCost = type == 3 && object ? 0.0033f : 0.0f;
                row.periodMs = type == 3 && object ? SHIP_PERIOD_MS : 0;
                row.rideSeconds = type == 3 && object ? SHIP_RIDE_S : 0.0f;
                builder.AddLink(row);
            }
        };
        link(A, W1, 1, 0, 60.0f);
        link(W2, B, 1, 0, 60.0f);
        link(S1, S2, 3, SHIP, 0.1f);
        if (near)
        {
            link(W1, S1, 3, 0, 20.0f);
            link(S1, W3, 3, 0, 30.0f);
        }
        else
            link(A, S1, 1, 0, 80.0f);
        if (far)
            link(S2, W2, 3, 0, 20.0f);
        else
            link(S2, B, 1, 0, 80.0f);
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(A, W1, 0, 0, 0.0f, 0.0f, 0.0f);
        builder.Finish(graph, error);
        graph.Publish(0, 0);
    };

    TravelRoute::Request request;
    request.snapshot.position = {0, 1.0f, 0.0f, 0.0f};
    request.snapshot.allowTransport = true;
    request.goal = {1, 81.0f, 0.0f, 0.0f};
    auto const ids = [](TravelGraph const& graph, TravelRoute::Leg const& leg)
    {
        std::vector<std::uint32_t> out;
        for (std::uint32_t const node : leg.nodes)
            out.push_back(graph.GetNode(node).id);
        return out;
    };
    auto const transports = [](TravelRoute::Result const& route)
    {
        return std::count_if(route.legs.begin(), route.legs.end(),
                             [](TravelRoute::Leg const& leg) { return leg.type == TravelRoute::LegType::Transport; });
    };

    TravelGraph waits;
    build(waits, true, true);
    TravelRoute::Result const crossed = TravelRoute::Search(waits, request, TravelRoute::StuckEdges{}, {});
    auto const ride = std::find_if(crossed.legs.begin(), crossed.legs.end(), [](TravelRoute::Leg const& leg)
                                   { return leg.type == TravelRoute::LegType::Transport; });
    if (check(crossed.ok && transports(crossed) == 1 && ride != crossed.legs.end(), "no single transport leg"))
    {
        check(ids(waits, *ride) == std::vector<std::uint32_t>{W1, S1, S2, W2} && ride->object == SHIP,
              "the transport leg runs W1, S1, S2, W2 with the ship");
        check(ride->from.x == 60.0f && ride->to.mapId == 1 && ride->to.x == 20.0f,
              "the transport leg runs from wait point to wait point");
        check(ride->rideAt == 1 && ride->waitFrom && ride->waitTo && ride->stopFrom.x == 80.0f &&
                  ride->stopTo.mapId == 1 && ride->stopTo.x == 0.0f,
              "the transport leg knows its ride and its stops");
        check(crossed.legs.size() == 3 && crossed.legs.front().type == TravelRoute::LegType::Walk &&
                  crossed.legs.back().type == TravelRoute::LegType::Walk,
              "a walk to the wait point, the crossing, a walk on");
        float const walks = (20.0f + 20.0f) / request.snapshot.runSpeed;
        check(std::fabs(ride->seconds - (walks + SHIP_PERIOD_MS / 2000.0f + SHIP_RIDE_S)) < 0.01f &&
                  ride->periodMs == SHIP_PERIOD_MS,
              "the wait points' links cost their walk, the ride half its period plus the crossing; the leg has the "
              "period");

        TravelLegs::Trip trip;
        trip.legs = crossed.legs;
        trip.legIdx = static_cast<std::uint32_t>(ride - crossed.legs.begin());
        FailedAttempts::Record record;
        Failed(record, trip, TravelLegs::FailReason::Timeout, request.goal, request.snapshot.position);
        TravelRoute::Request const again = Copied(record, request);
        TravelRoute::Refusals const refused = TravelRoute::RefusalsOf(again);
        check(refused.links.size() == 1 && refused.links.front().from == waits.IndexOfId(S1) &&
                  refused.links.front().to == waits.IndexOfId(S2),
              "a timed-out crossing leaves its ride out");
        check(TravelRoute::Search(waits, again, TravelRoute::StuckEdges{}, {}).failure == TravelRoute::Failure::NoRoute,
              "without the ride no route");
    }
    TravelRoute::Request ashore = request;
    ashore.snapshot.allowTransport = false;
    check(TravelRoute::Search(waits, ashore, TravelRoute::StuckEdges{}, {}).failure == TravelRoute::Failure::NoRoute,
          "without transports no route");

    TravelGraph plain;
    build(plain, false, false);
    TravelRoute::Result const old = TravelRoute::Search(plain, request, TravelRoute::StuckEdges{}, {});
    auto const oldRide = std::find_if(old.legs.begin(), old.legs.end(), [](TravelRoute::Leg const& leg)
                                      { return leg.type == TravelRoute::LegType::Transport; });
    check(old.ok && transports(old) == 1 && oldRide != old.legs.end() &&
              ids(plain, *oldRide) == std::vector<std::uint32_t>{S1, S2} && oldRide->from.x == 80.0f,
          "without wait points the ride runs S1, S2 from the stop");
    check(oldRide != old.legs.end() && oldRide->rideAt == 0 && !oldRide->waitFrom && !oldRide->waitTo,
          "without wait points the leg has none");

    // A wait point at one end only (WT55b): a timeout leaves the ride out, not the wait point's link
    for (bool const nearEnd : {true, false})
    {
        std::string const side = nearEnd ? "near wait point only" : "far wait point only";
        TravelGraph half;
        build(half, nearEnd, !nearEnd);
        TravelRoute::Result const route = TravelRoute::Search(half, request, TravelRoute::StuckEdges{}, {});
        auto const leg = std::find_if(route.legs.begin(), route.legs.end(), [](TravelRoute::Leg const& each)
                                      { return each.type == TravelRoute::LegType::Transport; });
        if (!check(route.ok && transports(route) == 1 && leg != route.legs.end(), side + ": no single transport leg"))
            continue;
        std::vector<std::uint32_t> const expected =
            nearEnd ? std::vector<std::uint32_t>{W1, S1, S2} : std::vector<std::uint32_t>{S1, S2, W2};
        check(ids(half, *leg) == expected && leg->waitFrom == nearEnd && leg->waitTo == !nearEnd &&
                  leg->rideAt == (nearEnd ? 1u : 0u) && leg->stopFrom.x == 80.0f && leg->stopTo.x == 0.0f &&
                  leg->from.x == (nearEnd ? 60.0f : 80.0f) && leg->to.x == (nearEnd ? 0.0f : 20.0f),
              side + ": its nodes, ends and stops");
        TravelLegs::Trip trip;
        trip.legs = route.legs;
        trip.legIdx = static_cast<std::uint32_t>(leg - route.legs.begin());
        FailedAttempts::Record record;
        Failed(record, trip, TravelLegs::FailReason::Timeout, request.goal, request.snapshot.position);
        TravelRoute::Refusals const refused = TravelRoute::RefusalsOf(Copied(record, request));
        check(refused.links.size() == 1 && refused.links.front().from == half.IndexOfId(S1) &&
                  refused.links.front().to == half.IndexOfId(S2),
              side + ": a timed-out crossing leaves its ride out");
    }

    TravelRoute::Request up = request;
    up.goal = {0, 91.0f, 0.0f, 200.0f};
    TravelRoute::Result const climbed = TravelRoute::Search(waits, up, TravelRoute::StuckEdges{}, {});
    check(std::none_of(climbed.legs.begin(), climbed.legs.end(),
                       [&](TravelRoute::Leg const& leg)
                       {
                           std::vector<std::uint32_t> const nodes = ids(waits, leg);
                           return std::find(nodes.begin(), nodes.end(), S1) != nodes.end();
                       }),
          "no route walks through a stop over two wait-point links (WT.56)");
    return checks;
}

// x) Air links (WT61) on a made-up Northrend graph: a coast A - B, an island I - J (five nodes each: an end's nearest
//    nodes stay on its side) that only an air link B <-> I joins, and with bridge a long walk A - J. Over a flat open
//    height map a bot that may fly gets a fly leg onto the island, one that may not gets no route; without the air rows
//    both routes on the coast are as before; an island whose cells are closed fails the flight, and the search then
//    leaves the link out
std::uint32_t AirSelftest(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("x) " + what);
        return ok;
    };
    constexpr std::uint32_t SIDE_NODES = 5;
    constexpr std::uint32_t A = 0;
    constexpr std::uint32_t B = SIDE_NODES - 1;
    constexpr std::uint32_t I = SIDE_NODES;
    constexpr std::uint32_t J = 2 * SIDE_NODES - 1;
    constexpr std::uint32_t MAP = TravelRoute::FLY_MAP_NORTHREND;
    std::vector<TravelRoute::Point> at;
    for (std::uint32_t node = 0; node < SIDE_NODES; ++node)
        at.push_back({MAP, 100.0f * static_cast<float>(node), 0.0f, 100.0f});
    for (std::uint32_t node = 0; node < SIDE_NODES; ++node)
        at.push_back({MAP, 400.0f + 60.0f * static_cast<float>(node), 700.0f, 300.0f});
    // outdoorB, outdoorI: the stored outdoor flag of the air link's two ends (-1 = NULL, no answer), every other node
    // NULL
    auto const build = [&at](TravelGraph& graph, std::uint32_t airLinks, bool bridge, std::int8_t outdoorB = -1,
                             std::int8_t outdoorI = -1)
    {
        TravelGraphBuilder builder;
        for (std::uint32_t node = A; node <= J; ++node)
            builder.AddNode(node, "n" + std::to_string(node), MAP, at[node].x, at[node].y, at[node].z,
                            node == B ? outdoorB : (node == I ? outdoorI : static_cast<std::int8_t>(-1)));
        auto const link = [&builder, &at](std::uint32_t from, std::uint32_t to, std::uint32_t type, float distance)
        {
            for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
            {
                TravelGraphBuilder::LinkRow row;
                row.fromId = a;
                row.toId = b;
                row.type = type;
                row.distance = distance > 0.0f ? distance : TravelRoute::Distance(at[a], at[b]);
                builder.AddLink(row);
            }
        };
        for (std::uint32_t node = 0; node + 1 < SIDE_NODES; ++node)
        {
            link(A + node, A + node + 1, 1, 0.0f);
            link(I + node, I + node + 1, 1, 0.0f);
        }
        for (std::uint32_t k = 0; k < airLinks; ++k)
            link(B - k, I + k, 7, 0.0f);
        if (bridge)
            link(A, J, 1, 6000.0f);
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(A, A + 1, 0, MAP, 0.0f, 0.0f, 100.0f);
        builder.Finish(graph, error);
        graph.Publish(0, 0);
        return error;
    };
    TravelGraph withAir;
    TravelGraph without;
    TravelGraph bridged;
    TravelGraph threeAir;
    TravelGraph walkBridge;
    std::string const error = build(withAir, 1, false) + build(without, 0, false) + build(bridged, 1, true) +
                              build(threeAir, 3, true) + build(walkBridge, 0, true);
    if (!check(error.empty() && withAir.IsReady() && withAir.Stats().linksByType[7] == 2 &&
                   without.Stats().linksByType[7] == 0 && withAir.Stats().skippedLinks == 0,
               "the loader keeps the air links (2 and 0): " + error + " air " +
                   std::to_string(withAir.Stats().linksByType[7]) + ", skipped " +
                   std::to_string(withAir.Stats().skippedLinks)))
        return checks;

    auto const maps = [](std::function<bool(float, float)> const& openAt)
    {
        auto set = std::make_shared<FlightRules::FlightMapSet>();
        set->maps.push_back(
            FlightRules::MakeMap(MAP, -1500.0f, -1500.0f, 67.0f, 60, 60, [](float, float) { return 100.0f; }, openAt));
        return std::shared_ptr<FlightRules::FlightMapSet const>(std::move(set));
    };
    TravelRoute::Params open;
    open.flightMaps = maps([](float, float) { return true; });
    TravelRoute::Params closedIsland;
    closedIsland.flightMaps = maps([](float, float y) { return y < 500.0f; });

    TravelRoute::Snapshot flyer;
    flyer.position = {MAP, 2.0f, 0.0f, 100.0f};
    flyer.level = 80;
    flyer.flyNorthrend = true;
    flyer.flySpeed = 7.0f * 3.8f;
    TravelRoute::Snapshot walker = flyer;
    walker.flyNorthrend = false;
    walker.flySpeed = 0.0f;
    TravelRoute::Point const island{MAP, 642.0f, 700.0f, 300.0f};
    TravelRoute::Point const coast{MAP, 402.0f, 0.0f, 100.0f};
    auto const search = [](TravelGraph const& graph, TravelRoute::Snapshot const& bot, TravelRoute::Point const& goal,
                           TravelRoute::Params const& params)
    { return TravelRoute::Search(graph, TravelRoute::Request{bot, goal}, TravelRoute::StuckEdges{}, params); };
    auto const airLegs = [](TravelRoute::Result const& route)
    {
        return std::count_if(route.legs.begin(), route.legs.end(), [](TravelRoute::Leg const& leg) { return leg.air; });
    };
    auto const same = [](TravelRoute::Point const& a, TravelRoute::Point const& b)
    { return a.mapId == b.mapId && TravelRoute::Distance(a, b) < 0.5f; };

    TravelRoute::Result const flown = search(withAir, flyer, island, open);
    auto const fly =
        std::find_if(flown.legs.begin(), flown.legs.end(), [](TravelRoute::Leg const& leg) { return leg.air; });
    bool const flies = flown.ok && airLegs(flown) == 1 && fly != flown.legs.end();
    check(flies, "a bot that may fly gets a route with one air leg onto the island");
    if (flies)
        check(fly->type == TravelRoute::LegType::Fly && same(fly->from, at[B]) && same(fly->to, at[I]) &&
                  fly->flightPoints.size() >= 2 && same(fly->flightPoints.front(), at[B]) &&
                  same(fly->flightPoints.back(), at[I]) && fly->nodes.size() == 2 &&
                  withAir.GetNode(fly->nodes.front()).id == B && withAir.GetNode(fly->nodes.back()).id == I &&
                  flown.legs.back().type == TravelRoute::LegType::Walk && same(flown.legs.back().to, island),
              "the air leg is a fly leg from B to I over its planned flight, then a walk on the island");
    TravelRoute::Params dijkstra = open;
    dijkstra.heuristic = false;
    TravelRoute::Result const reference = search(withAir, flyer, island, dijkstra);
    check(reference.ok && std::fabs(reference.totalSeconds - flown.totalSeconds) < 0.01f,
          "A* and Dijkstra plan the same seconds over an air link");
    // Without flight maps every point may take off and land (WT61b): the flyer's legs are fly legs, listed unflown
    TravelRoute::Result const unflown = search(withAir, flyer, island, {});
    check(unflown.ok && unflown.flightSearches == 0 &&
              std::any_of(unflown.legs.begin(), unflown.legs.end(),
                          [](TravelRoute::Leg const& leg) { return leg.type == TravelRoute::LegType::Fly; }) &&
              std::all_of(unflown.legs.begin(), unflown.legs.end(),
                          [](TravelRoute::Leg const& leg) { return leg.flightPoints.empty(); }),
          "without flight maps the fly legs are listed unflown");
    check(search(withAir, walker, island, open).failure == TravelRoute::Failure::NoRoute,
          "a bot that may not fly gets no route onto the island");
    TravelRoute::Request grounded{flyer, island};
    TravelRoute::RefuseFlying(grounded);
    check(TravelRoute::Search(withAir, grounded, TravelRoute::StuckEdges{}, open).failure ==
              TravelRoute::Failure::NoRoute,
          "a request refused flying takes no air link");
    check(search(without, flyer, island, open).failure == TravelRoute::Failure::NoRoute,
          "without air links the island has no route");
    for (TravelRoute::Snapshot const& bot : {flyer, walker})
    {
        TravelRoute::Result const before = search(without, bot, coast, open);
        TravelRoute::Result const after = search(withAir, bot, coast, open);
        bool equal = before.ok && after.ok && before.legs.size() == after.legs.size() &&
                     std::fabs(before.totalSeconds - after.totalSeconds) < 0.001f;
        for (std::size_t k = 0; equal && k < before.legs.size(); ++k)
            equal = before.legs[k].type == after.legs[k].type && before.legs[k].nodes == after.legs[k].nodes;
        check(equal, std::string(bot.flySpeed > 0.0f ? "flyer" : "walker") +
                         ": a coast route with air links is the one without");
    }
    // WT72: a node the graph marks as indoors (outdoor 0: a cave, a building under open ground) is no takeoff and no
    // landing, whatever the flight map says; NULL (-1) and 1 behave as without the flag
    TravelGraph caveTakeoff;
    TravelGraph caveLanding;
    TravelGraph openTakeoff;
    TravelGraph caveBridged;
    std::string const flagError = build(caveTakeoff, 1, false, 0, 1) + build(caveLanding, 1, false, 1, 0) +
                                  build(openTakeoff, 1, false, 1, 1) + build(caveBridged, 1, true, 0, 0);
    check(flagError.empty() && caveTakeoff.GetNode(caveTakeoff.IndexOfId(B)).outdoor == 0 &&
              withAir.GetNode(withAir.IndexOfId(B)).outdoor == -1,
          "the loader keeps the outdoor flag of a node: 0 and NULL");
    check(search(caveTakeoff, flyer, island, open).failure == TravelRoute::Failure::NoRoute,
          "a node marked indoors is no takeoff: no air leg from it");
    check(search(caveLanding, flyer, island, open).failure == TravelRoute::Failure::NoRoute,
          "a node marked indoors is no landing: no air leg to it");
    TravelRoute::Result const outdoors = search(openTakeoff, flyer, island, open);
    check(outdoors.ok && airLegs(outdoors) == 1, "nodes marked outdoors take the air leg as a NULL flag does");
    TravelRoute::Result const caveWalk = search(caveBridged, flyer, island, open);
    check(caveWalk.ok && airLegs(caveWalk) == 0, "a takeoff marked indoors leaves the bridge: the bot walks");
    // Without flight maps the flag is not read (as today: every point may take off)
    check(search(caveTakeoff, flyer, island, {}).ok, "without flight maps the indoors flag is not read");
    TravelRoute::Result const refused = search(withAir, flyer, island, closedIsland);
    check(refused.failure == TravelRoute::Failure::NoRoute && refused.flightSearches >= 1,
          "a closed island fails the air leg's flight: no route");
    TravelRoute::Result const around = search(bridged, flyer, island, closedIsland);
    check(around.ok && airLegs(around) == 0 && around.flightSearches >= 1,
          "a failed air flight leaves the link out: the bot takes the bridge");
    TravelRoute::Result const over = search(bridged, flyer, island, open);
    check(over.ok && airLegs(over) == 1, "with the bridge the open island is still reached by air");
    // WT61b: more failed flights than the search's tries never hide the ground way (the last search flies no edge)
    TravelRoute::Result const afterThree = search(threeAir, flyer, island, closedIsland);
    check(afterThree.ok && airLegs(afterThree) == 0 && afterThree.flightSearches >= 1,
          "after three failed air flights the bot takes the bridge");
    TravelRoute::Snapshot fromB = flyer;
    fromB.position = at[B];
    fromB.takeoffHere = false;
    TravelRoute::Result const spot = search(bridged, fromB, island, open);
    check(spot.ok && airLegs(spot) == 0, "no air leg starts where the bot stands and cannot take off");
    // A trip whose takeoff onto the link failed asks with the link refused (the record's link entry)
    if (flies)
    {
        TravelRoute::Request avoided{flyer, island};
        TravelRoute::RefuseLink(avoided, fly->nodes.front(), fly->nodes.back());
        check(TravelRoute::Search(withAir, avoided, TravelRoute::StuckEdges{}, open).failure ==
                  TravelRoute::Failure::NoRoute,
              "a trip that avoids the air link gets no route onto the island");
        TravelRoute::Result const walked = TravelRoute::Search(bridged, avoided, TravelRoute::StuckEdges{}, open);
        check(walked.ok && airLegs(walked) == 0, "a trip that avoids the air link takes the bridge");
    }
    // WT61b review: a trip that could not take off at a spot starts no air link there either
    FailedAttempts::Record atB;
    FailedAttempts::Failure takeoffB;
    takeoffB.leg = FailedAttempts::Leg::Fly;
    takeoffB.spot = TravelLegs::FailurePoint(at[B]);
    FailedAttempts::NoteFailure(atB, "takeoff", takeoffB, RECORD_NOW_MS, RECORD_BASE_MS);
    TravelRoute::Request const spotB = Copied(atB, TravelRoute::Request{flyer, island});
    TravelRoute::Result const notFromB = TravelRoute::Search(bridged, spotB, TravelRoute::StuckEdges{}, open);
    check(notFromB.ok && airLegs(notFromB) == 0, "no air leg starts at a spot the trip could not take off at");
    // Takeoffs refused spot after spot (lab10: a cave, indoors at every node; the bot went to and fro between two of
    // them). The bot stands at the coast's second node, the goal lies on open ground far north; each refused takeoff
    // replans from the refused spot (the record's takeoff spot, NextRequest). Every replan takes off at a spot whose
    // takeoff did not fail before (the start's own spot is closed by its snapshot only: no failure), and with every
    // node of the coast refused the route walks
    TravelRoute::Point const north{MAP, 200.0f, 1400.0f, 100.0f};
    TravelLegs::Trip cave;
    FailedAttempts::Record caveRecord;
    TravelRoute::Snapshot inCave = flyer;
    inCave.position = at[A + 1];
    inCave.takeoffHere = false;
    std::vector<TravelRoute::Point> spots;
    bool fresh = true;
    TravelRoute::Result last;
    TravelRoute::Request asked;
    for (std::uint32_t round = 0; round < 2 * SIDE_NODES; ++round)
    {
        asked = Copied(caveRecord, TravelRoute::Request{inCave, north});
        last = TravelRoute::Search(walkBridge, asked, TravelRoute::StuckEdges{}, open);
        auto const takeoff = std::find_if(last.legs.begin(), last.legs.end(), [](TravelRoute::Leg const& leg)
                                          { return leg.type == TravelRoute::LegType::Fly; });
        if (!last.ok || takeoff == last.legs.end())
            break;
        fresh = fresh && std::none_of(spots.begin(), spots.end(), [&](TravelRoute::Point const& spot)
                                      { return TravelRoute::Distance(spot, takeoff->from) <= 10.0f; });
        spots.push_back(takeoff->from);
        cave.legs = last.legs;
        cave.legIdx = static_cast<std::uint32_t>(takeoff - last.legs.begin());
        if (Failed(caveRecord, cave, TravelLegs::FailReason::Takeoff, north, takeoff->from, true) !=
            TravelLegs::Recovery::Replan)
            break;
        inCave.position = takeoff->from;
    }
    check(fresh && spots.size() + 1 >= SIDE_NODES && spots.size() <= SIDE_NODES,
          "refused takeoffs: each replan takes off at a new spot (" + std::to_string(spots.size()) + " takeoffs, " +
              (fresh ? "none" : "one") + " at a spot refused before)");
    check(last.ok && !TravelRoute::RefusalsOf(asked).flying &&
              std::none_of(last.legs.begin(), last.legs.end(),
                           [](TravelRoute::Leg const& leg) { return leg.type == TravelRoute::LegType::Fly; }),
          "with a takeoff refused at every node of the coast the route walks");
    return checks;
}

// Case 18 (WT.55): freeride prices every ride at no time, so a test's bot rides where a walk is quicker; a request
// without it is unchanged. The ride leg keeps its own seconds (a lift's period is read from them)
std::uint32_t FreeRideSelftest(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("r) " + what);
        return ok;
    };
    enum : std::uint32_t
    {
        LOW,
        HIGH
    };
    constexpr std::uint32_t LIFT = 4170;
    constexpr float WALK_YARDS = 280.0f;  // 40 s at 7 yd/s
    constexpr float RIDE_SECONDS = 60.0f;
    TravelGraph graph;
    TravelGraphBuilder builder;
    builder.AddNode(LOW, "low", 0, 0.0f, 0.0f, 0.0f);
    builder.AddNode(HIGH, "high", 0, WALK_YARDS, 0.0f, 0.0f);
    for (std::uint32_t stop = 0; stop < 2; ++stop)  // its stored crossings (no crossing, no ride)
        for (std::uint32_t direction = 0; direction < 2; ++direction)
        {
            TravelGraphBuilder::CrossingRow row;
            row.entry = LIFT;
            row.stop = stop;
            row.x = stop ? WALK_YARDS : 0.0f;
            row.direction = direction;
            builder.AddCrossing(row);
        }
    for (auto const& [from, to] : {std::pair{LOW, HIGH}, std::pair{HIGH, LOW}})
    {
        TravelGraphBuilder::LinkRow walk;
        walk.fromId = from;
        walk.toId = to;
        walk.type = 1;
        walk.distance = WALK_YARDS;
        builder.AddLink(walk);
        TravelGraphBuilder::LinkRow ride = walk;
        ride.type = 3;
        ride.object = LIFT;
        ride.extraCost = RIDE_SECONDS;
        builder.AddLink(ride);
    }
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(LOW, HIGH, 0, 0, 0.0f, 0.0f, 0.0f);
    builder.Finish(graph, error);
    graph.Publish(0, 0);

    TravelRoute::Request plain;
    plain.snapshot.position = {0, -1.0f, 0.0f, 0.0f};
    plain.snapshot.runSpeed = 7.0f;
    plain.snapshot.allowTransport = true;
    plain.goal = {0, WALK_YARDS + 1.0f, 0.0f, 0.0f};
    TravelRoute::Request riding = plain;
    riding.freeRides = true;
    auto const rides = [](TravelRoute::Result const& route)
    {
        return std::count_if(route.legs.begin(), route.legs.end(),
                             [](TravelRoute::Leg const& leg) { return leg.type == TravelRoute::LegType::Transport; });
    };
    TravelRoute::Result const walked = TravelRoute::Search(graph, plain, TravelRoute::StuckEdges{}, {});
    check(error.empty() && walked.ok && rides(walked) == 0 && walked.totalSeconds < RIDE_SECONDS,
          "case 18: without freeride the walk (40 s) beats the ride (60 s): " + error);
    // A test's straight: the walk the mesh found is the route at any distance; without the mesh's word it changes
    // nothing
    TravelRoute::Request straight = riding;
    straight.straight = true;
    check(rides(TravelRoute::Search(graph, straight, TravelRoute::StuckEdges{}, {})) == 1,
          "case 18: straight without a walk of the mesh leaves the route as it is");
    straight.direct = {true, WALK_YARDS + 20.0f};
    TravelRoute::Result const direct = TravelRoute::Search(graph, straight, TravelRoute::StuckEdges{}, {});
    check(WALK_YARDS > TravelRoute::DIRECT_YARDS && direct.ok && direct.legs.size() == 1 && rides(direct) == 0,
          "case 18: with straight the bot walks the mesh's way past the lift");
    // ... also a bot that would rather fly
    constexpr std::uint32_t OUTLAND = 530;
    constexpr float FLOWN_YARDS = 2000.0f;
    TravelGraph open;
    TravelGraphBuilder two;
    two.AddNode(LOW, "from", OUTLAND, 0.0f, 0.0f, 0.0f);
    two.AddNode(HIGH, "to", OUTLAND, FLOWN_YARDS, 0.0f, 0.0f);
    TravelGraphBuilder::LinkRow road;
    road.fromId = LOW;
    road.toId = HIGH;
    road.type = 1;
    road.distance = FLOWN_YARDS;
    two.AddLink(road);
    two.EndLinks(error);
    two.AddPoint(LOW, HIGH, 0, OUTLAND, 0.0f, 0.0f, 0.0f);
    two.Finish(open, error);
    open.Publish(0, 0);
    TravelRoute::Request flyer = plain;
    flyer.snapshot.position = {OUTLAND, -20.0f, 0.0f, 0.0f};
    flyer.goal = {OUTLAND, FLOWN_YARDS + 20.0f, 0.0f, 0.0f};
    flyer.snapshot.flyOutland = true;
    flyer.snapshot.flySpeed = 19.0f;
    flyer.direct = {true, FLOWN_YARDS + 60.0f};
    auto const flies = [](TravelRoute::Result const& route)
    {
        return std::any_of(route.legs.begin(), route.legs.end(),
                           [](TravelRoute::Leg const& leg) { return leg.type == TravelRoute::LegType::Fly; });
    };
    bool const flown = flies(TravelRoute::Search(open, flyer, TravelRoute::StuckEdges{}, {}));
    flyer.straight = true;
    TravelRoute::Result const onFoot = TravelRoute::Search(open, flyer, TravelRoute::StuckEdges{}, {});
    check(flown && onFoot.ok && onFoot.legs.size() == 1 && !flies(onFoot),
          "case 18: with straight a bot that would fly walks the mesh's way");
    TravelRoute::Result const ridden = TravelRoute::Search(graph, riding, TravelRoute::StuckEdges{}, {});
    auto const lift = std::find_if(ridden.legs.begin(), ridden.legs.end(), [](TravelRoute::Leg const& leg)
                                   { return leg.type == TravelRoute::LegType::Transport; });
    if (check(ridden.ok && rides(ridden) == 1 && lift != ridden.legs.end(),
              "case 18: with freeride the lift is ridden"))
    {
        float sum = 0.0f;
        for (TravelRoute::Leg const& leg : ridden.legs)
            sum += leg.seconds;
        check(lift->object == LIFT && std::fabs(lift->seconds - RIDE_SECONDS) < 0.01f &&
                  std::fabs(sum - ridden.totalSeconds) < 0.01f,
              "case 18: the ride leg keeps its 60 s and the legs sum to the route's seconds");
    }
    TravelRoute::Params dijkstra;
    dijkstra.heuristic = false;
    TravelRoute::Result const reference = TravelRoute::Search(graph, riding, TravelRoute::StuckEdges{}, dijkstra);
    check(reference.ok && rides(reference) == 1 && std::fabs(reference.totalSeconds - ridden.totalSeconds) < 0.01f,
          "case 18: A* and Dijkstra plan the same free ride");
    return checks;
}

// Pathing-instances PI8: a ghost's route (Snapshot::AsGhost). Per way beside a walk of 1000 s, one graph with the
// quicker way: a living bot takes each; its ghost takes the lift and the area trigger and walks where the way is a
// ship, a taxi, its own flight, a portal object, the hearthstone or a class teleport
std::uint32_t GhostRouteSelftest(std::vector<std::string>& failures)
{
    using TravelRoute::LegType;
    enum : std::uint32_t
    {
        NEAR_END,
        FAR_END
    };
    constexpr float WALK_YARDS = 7000.0f;
    constexpr std::uint32_t MAP = TravelRoute::FLY_MAP_OUTLAND;
    constexpr std::uint32_t OBJECT = 7;
    struct Way
    {
        char const* name;
        std::uint32_t link;  // playerbots_travelnode_link.type, 0: no link but a spell
        LegType leg;
        bool ghostTakes;
        float extraCost;
        std::uint32_t periodMs;
    };
    Way const ways[] = {{"lift", 3, LegType::Transport, true, 60.0f, 0},
                        {"area trigger", 2, LegType::Portal, true, 5.0f, 0},
                        {"ship", 3, LegType::Transport, false, 0.0f, 60000},
                        {"taxi", 4, LegType::Flight, false, 0.0f, 0},
                        {"own flight", 7, LegType::Fly, false, 0.0f, 0},
                        {"portal object", 6, LegType::StaticPortal, false, 5.0f, 0},
                        {"hearthstone", 0, LegType::Hearth, false, 0.0f, 0},
                        {"class teleport", 0, LegType::Teleport, false, 0.0f, 0}};
    std::uint32_t checks = 0;
    for (Way const& way : ways)
    {
        TravelGraph graph;
        TravelGraphBuilder builder;
        builder.AddNode(NEAR_END, "near", MAP, 0.0f, 0.0f, 0.0f);
        builder.AddNode(FAR_END, "far", MAP, WALK_YARDS, 0.0f, 0.0f);
        for (std::uint32_t stop = 0; way.link == 3 && stop < 2; ++stop)
            for (std::uint32_t direction = 0; direction < 2; ++direction)
            {
                TravelGraphBuilder::CrossingRow row;
                row.entry = OBJECT;
                row.stop = stop;
                row.mapId = MAP;
                row.x = stop ? WALK_YARDS : 0.0f;
                row.direction = direction;
                builder.AddCrossing(row);
            }
        builder.AddTaxiNode(1, true, true);
        builder.AddTaxiNode(2, true, true);
        builder.AddTaxiPath(OBJECT, 1, 2, 1);
        TravelGraphBuilder::LinkRow walk;
        walk.fromId = NEAR_END;
        walk.toId = FAR_END;
        walk.type = 1;
        walk.distance = WALK_YARDS;
        builder.AddLink(walk);
        if (way.link)
        {
            TravelGraphBuilder::LinkRow quick = walk;
            quick.type = way.link;
            quick.object = way.link == 7 ? 0 : OBJECT;
            quick.extraCost = way.extraCost;
            quick.periodMs = way.periodMs;
            builder.AddLink(quick);
        }
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(NEAR_END, FAR_END, 0, MAP, 0.0f, 0.0f, 0.0f);
        builder.Finish(graph, error);
        graph.Publish(0, 0);

        TravelRoute::Request living;
        TravelRoute::Snapshot& bot = living.snapshot;
        bot.position = {MAP, -1.0f, 0.0f, 0.0f};
        bot.level = 80;
        bot.money = 100000;
        bot.allowTransport = true;
        bot.knownTaxi.fill(0xFFFFFFFFu);
        living.goal = {MAP, WALK_YARDS + 1.0f, 0.0f, 0.0f};
        if (way.leg == LegType::Hearth)
        {
            bot.hasHearthstone = true;
            bot.hearth = living.goal;
        }
        if (way.leg == LegType::Teleport)
            bot.teleports.push_back({18960, living.goal, 10.0f, 0});
        if (way.leg == LegType::Fly)
        {
            bot.flyOutland = true;
            bot.flySpeed = 20.0f;
        }
        TravelRoute::Request dead = living;
        dead.snapshot.AsGhost();
        auto const takes = [&](TravelRoute::Request const& request)
        {
            TravelRoute::Result const route = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
            return route.ok ? static_cast<int>(std::count_if(route.legs.begin(), route.legs.end(),
                                                             [&](TravelRoute::Leg const& leg)
                                                             { return leg.type == way.leg; }))
                            : -1;
        };
        int const alive = takes(living);
        int const ghost = takes(dead);
        checks += 2;
        if (!error.empty() || alive != 1)
            failures.push_back(std::string("PI8: a living bot takes the ") + way.name + ": " + std::to_string(alive) +
                               " legs " + error);
        if (ghost != (way.ghostTakes ? 1 : 0))
            failures.push_back(std::string("PI8: a ghost ") + (way.ghostTakes ? "takes the " : "never takes the ") +
                               way.name + ": " + std::to_string(ghost) + " legs");
    }
    return checks;
}

// Water movement WM15b: a flooded way of two links, 60 and 50 yd under water, beside a dry way of 7000 yd. The node
// between them has no air, so a bot takes either link only when one breath covers both; a ghost always does. A lake's
// link of 500 swum yards is at the surface and asks for no breath
std::uint32_t FloodedWaySelftest(std::vector<std::string>& failures)
{
    enum : std::uint32_t
    {
        LAND,
        TUNNEL,
        HALL,
        SHORE
    };
    TravelGraph graph;
    TravelGraphBuilder builder;
    builder.AddNode(LAND, "land", 0, 0.0f, 0.0f, 0.0f);
    builder.AddNode(TUNNEL, "Flooded way test", 0, 60.0f, 0.0f, -30.0f);
    builder.AddNode(HALL, "hall", 0, 110.0f, 0.0f, 0.0f);
    builder.AddNode(SHORE, "shore", 0, 0.0f, 500.0f, 0.0f);
    auto const link = [&builder](std::uint32_t a, std::uint32_t b, float yards, float swim)
    {
        TravelGraphBuilder::LinkRow row;
        row.type = 1;
        row.distance = yards;
        row.swim = swim;
        for (auto const& [from, to] : {std::pair(a, b), std::pair(b, a)})
        {
            row.fromId = from;
            row.toId = to;
            builder.AddLink(row);
        }
    };
    link(LAND, TUNNEL, 65.0f, 60.0f);
    link(TUNNEL, HALL, 55.0f, 50.0f);
    link(LAND, HALL, 7000.0f, 0.0f);
    link(LAND, SHORE, 600.0f, 500.0f);
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(LAND, HALL, 0, 0, 0.0f, 0.0f, 0.0f);
    builder.Finish(graph, error);
    graph.Publish(0, 0);

    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("WM15b: " + what + " " + error);
    };
    auto const pointOf = [&graph](std::uint32_t id)
    {
        TravelGraphNode const& node = graph.GetNode(graph.IndexOfId(id));
        return TravelRoute::Point{node.mapId, node.x, node.y, node.z};
    };
    // The seconds of the way at 1 yd/s, on foot and in water; 0: no route
    auto const seconds = [&](std::uint32_t from, std::uint32_t to, float diveYards, bool ghost)
    {
        TravelRoute::Request request;
        request.snapshot.position = pointOf(from);
        request.snapshot.runSpeed = 1.0f;
        request.snapshot.swimSpeed = 1.0f;
        request.snapshot.diveYards = diveYards;
        if (ghost)
            request.snapshot.AsGhost();
        request.goal = pointOf(to);
        TravelRoute::Result const route = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
        return route.ok ? route.totalSeconds : 0.0f;
    };
    constexpr float FLOODED = 120.0f;
    constexpr float DRY = 7000.0f;
    auto const near = [](float a, float b) { return std::fabs(a - b) < 1.0f; };
    for (auto const& [from, to] : {std::pair(LAND, HALL), std::pair(HALL, LAND)})
    {
        std::string const way = from == LAND ? " in" : " out";
        check(near(seconds(from, to, 111.0f, false), FLOODED), "a breath of 111 yd takes the way" + way);
        check(near(seconds(from, to, 109.0f, false), DRY), "a breath of 109 yd covers each link and not both" + way);
        check(near(seconds(from, to, 0.0f, true), FLOODED), "a ghost takes the way" + way);
    }
    check(near(seconds(LAND, SHORE, 0.0f, false), 600.0f), "a lake's surface asks for no breath");
    return checks;
}

// x) The two ends of every ride on one map in the shipped graph (WT70g, WT.56): a bot at a stop's wait point (the stop
//    itself where it has none) bound for the far stop's wait point. With freeRides the route rides, also where the
//    direct walk is shorter (the crossing's wait-point links are part of the free ride). Without it no pair is a
//    direct walk: both ends are at nodes (NodeEnds, PA11); a direct walk refused (the record walk entry, the replan
//    after no_walk) is never walked again. A short trip with no ride near gets its
//    direct walk at the cost it had, with or without freeRides
std::uint32_t RideEndsSelftest(TravelGraph const& graph, std::vector<std::string>& failures,
                               std::vector<std::string>& notes)
{
    using TravelRoute::LegType;
    using TravelRoute::Point;
    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("x) " + what);
        return ok;
    };
    auto const pointOf = [&graph](std::uint32_t index) -> Point
    {
        TravelGraphNode const& node = graph.GetNode(index);
        return {node.mapId, node.x, node.y, node.z};
    };
    auto const endOf = [&](std::uint32_t stop) -> Point
    {
        for (TravelGraphLink const& link : graph.LinksOf(stop))
            if (TravelGraph::IsWaitPointLink(link))
                return pointOf(link.to);
        return pointOf(stop);
    };
    auto const rides = [](TravelRoute::Result const& route)
    {
        return std::any_of(route.legs.begin(), route.legs.end(),
                           [](TravelRoute::Leg const& leg) { return leg.type == LegType::Transport; });
    };
    auto const directWalk = [](TravelRoute::Result const& route)
    {
        return route.ok && route.legs.size() == 1 && route.legs.front().type == LegType::Walk &&
               route.legs.front().nodes.empty();
    };
    auto const name = [&](std::uint32_t object, std::uint32_t from, std::uint32_t to)
    {
        return std::to_string(object) + " " + std::to_string(graph.GetNode(from).id) + " -> " +
               std::to_string(graph.GetNode(to).id);
    };
    std::uint32_t pairs = 0;
    std::uint32_t walkedPairs = 0;
    for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
        for (TravelGraphLink const& link : graph.LinksOf(index))
        {
            if (link.type != TravelLinkType::Transport || TravelGraph::IsWaitPointLink(link) ||
                graph.GetNode(link.to).mapId != graph.GetNode(index).mapId)
                continue;
            ++pairs;
            TravelRoute::Request request;
            request.snapshot.position = endOf(index);
            request.snapshot.runSpeed = 7.0f;
            request.snapshot.team = 1;
            request.snapshot.level = 80;
            request.snapshot.money = 100000;
            request.snapshot.allowTransport = true;
            request.goal = endOf(link.to);
            TravelRoute::Request riding = request;
            riding.freeRides = true;
            TravelRoute::Result const ridden = TravelRoute::Search(graph, riding, TravelRoute::StuckEdges{}, {});
            check(ridden.ok && rides(ridden), "with freeRides " + name(link.object, index, link.to) + " does not ride");
            TravelRoute::Result const plain = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
            if (!directWalk(plain))
                continue;
            ++walkedPairs;
            TravelRoute::Request refused = request;
            TravelRoute::RefuseWalk(refused, request.snapshot.position, request.goal);
            TravelRoute::Result const replanned = TravelRoute::Search(graph, refused, TravelRoute::StuckEdges{}, {});
            check(!directWalk(replanned),
                  "the direct walk " + name(link.object, index, link.to) + " refused: the replan walks it again");
        }
    check(pairs > 0 && walkedPairs == 0, "the graph has no rides, or a ride's two ends at nodes are walked directly");
    // A short trip off any ride: 40 yd beside a road node, once with and once without freeRides
    for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
    {
        Point const at = pointOf(index);
        bool rideNear = false;
        for (std::uint32_t const node : graph.NearestNodes(at.mapId, at.x, at.y, at.z, 20))
            for (TravelGraphLink const& link : graph.LinksOf(node))
                rideNear = rideNear || link.type == TravelLinkType::Transport;
        if (rideNear || graph.LinksOf(index).empty())
            continue;
        TravelRoute::Request request;
        request.snapshot.position = {at.mapId, at.x + 1.0f, at.y + 1.0f, at.z};
        request.snapshot.runSpeed = 7.0f;
        request.snapshot.allowTransport = true;
        request.goal = {at.mapId, at.x + 41.0f, at.y + 1.0f, at.z};
        TravelRoute::Request riding = request;
        riding.freeRides = true;
        TravelRoute::Result const walked = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
        TravelRoute::Result const free = TravelRoute::Search(graph, riding, TravelRoute::StuckEdges{}, {});
        check(directWalk(walked) && directWalk(free) && std::fabs(walked.totalSeconds - 40.0f / 7.0f) < 0.01f &&
                  std::fabs(free.totalSeconds - walked.totalSeconds) < 0.01f,
              "a short trip beside node " + std::to_string(graph.GetNode(index).id) +
                  " is not one direct walk at its distance's cost");
        break;
    }
    notes.push_back("x) ride ends: " + std::to_string(pairs) + " rides, " + std::to_string(walkedPairs) +
                    " with a direct walk that wins without freeRides");
    return checks;
}

// y) A wait point's link to its stop is part of the ride (WT70g-d, WT.56): no route walks it. Every ride pair of x)
//    and the replans of a bot at lift 190118's top wait point bound for its foot (WT70g-c, Almin's seed: the direct
//    walk and the walk to the foot's node refused), with and without freeRides: no walk leg has two nodes in a row
//    joined only by a wait-point link, and no transport leg is without a ride (the review of WT70g-d: the route kept
//    the link 2210 -> 2209, which joins no stop, as a transport leg of its own). Across every wait-point link of the
//    graph the same; the shipped graph's stops have one wait point each (the search keeps one label per vertex, so a
//    second wait point of a stop is not reached after a ride when the first one labelled the stop: a per-arrival
//    label is due when this check fails); and on a hand-made lift a bot that may fly does not leave a stop it
//    entered over its wait point's link by a fly edge
std::uint32_t WaitLinkWalkSelftest(TravelGraph const& graph, std::vector<std::string>& failures)
{
    using TravelRoute::LegType;
    using TravelRoute::Point;
    std::uint32_t checks = 0;
    auto const pointOf = [&graph](std::uint32_t index) -> Point
    {
        TravelGraphNode const& node = graph.GetNode(index);
        return {node.mapId, node.x, node.y, node.z};
    };
    // The first wait-point link a walk leg of the route walks, as "leg i: id -> id"; empty when none
    auto const walkedWaitLink = [&graph](TravelRoute::Result const& route) -> std::string
    {
        for (std::size_t i = 0; i < route.legs.size(); ++i)
        {
            TravelRoute::Leg const& leg = route.legs[i];
            if (leg.type != LegType::Walk)
                continue;
            for (std::size_t k = 1; k < leg.nodes.size(); ++k)
            {
                bool walk = false;
                bool wait = false;
                for (TravelGraphLink const& link : graph.LinksOf(leg.nodes[k - 1]))
                    if (link.to == leg.nodes[k])
                    {
                        walk = walk || link.type == TravelLinkType::Walk;
                        wait = wait || TravelGraph::IsWaitPointLink(link);
                    }
                if (wait && !walk)
                    return "leg " + std::to_string(i + 1) + "/" + std::to_string(route.legs.size()) + ": " +
                           std::to_string(graph.GetNode(leg.nodes[k - 1]).id) + " -> " +
                           std::to_string(graph.GetNode(leg.nodes[k]).id);
            }
        }
        return {};
    };
    // The first transport leg of the route without a ride, as "leg i/n: id id"; empty when none
    auto const ridelessLeg = [](TravelGraph const& of, TravelRoute::Result const& route) -> std::string
    {
        for (std::size_t i = 0; i < route.legs.size(); ++i)
        {
            TravelRoute::Leg const& leg = route.legs[i];
            if (leg.type != LegType::Transport || leg.object)
                continue;
            std::string nodes;
            for (std::uint32_t const node : leg.nodes)
                nodes += " " + std::to_string(of.GetNode(node).id);
            return "leg " + std::to_string(i + 1) + "/" + std::to_string(route.legs.size()) + ":" + nodes;
        }
        return {};
    };
    auto const check = [&](TravelRoute::Request const& request, std::string const& what)
    {
        ++checks;
        TravelRoute::Result const route = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
        std::string const walked = walkedWaitLink(route);
        std::string const rideless = ridelessLeg(graph, route);
        if (!walked.empty())
            failures.push_back("y) " + what + (request.freeRides ? " (freeRides)" : "") +
                               " walks a wait point's link, " + walked);
        else if (!rideless.empty())
            failures.push_back("y) " + what + (request.freeRides ? " (freeRides)" : "") +
                               " has a transport leg without a ride, " + rideless);
    };
    TravelRoute::Request base;
    base.snapshot.runSpeed = 7.0f;
    base.snapshot.team = 1;
    base.snapshot.level = 80;
    base.snapshot.money = 100000;
    base.snapshot.allowTransport = true;
    for (bool const freeRides : {false, true})
    {
        TravelRoute::Request lift = base;
        lift.freeRides = freeRides;
        lift.snapshot.position = {571, 423.0f, -6186.8f, 305.8f};
        lift.goal = {571, 418.7f, -6197.1f, 69.7f};
        check(lift, "190118 top to foot");
        TravelRoute::Result const first = TravelRoute::Search(graph, lift, TravelRoute::StuckEdges{}, {});
        for (TravelRoute::Leg const& leg : first.legs)
            if (leg.type == LegType::Transport && leg.rideAt + 1 < leg.nodes.size())
                TravelRoute::RefuseLink(lift, leg.nodes[leg.rideAt], leg.nodes[leg.rideAt + 1]);
        check(lift, "190118 top to foot, the ride failed");
        TravelRoute::RefuseWalk(lift, lift.snapshot.position, lift.goal);
        check(lift, "190118 top to foot, the direct walk refused");
        TravelRoute::RefuseWalk(lift, lift.snapshot.position, Point{571, 423.7f, -6182.1f, 53.4f});
        check(lift, "190118 top to foot, the walk to its node refused");
        for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
            for (TravelGraphLink const& link : graph.LinksOf(index))
            {
                if (link.type != TravelLinkType::Transport || TravelGraph::IsWaitPointLink(link) ||
                    graph.GetNode(link.to).mapId != graph.GetNode(index).mapId)
                    continue;
                for (TravelGraphLink const& near : graph.LinksOf(index))
                {
                    if (!TravelGraph::IsWaitPointLink(near))
                        continue;
                    TravelRoute::Request pair = base;
                    pair.freeRides = freeRides;
                    pair.snapshot.position = pointOf(near.to);
                    pair.goal = pointOf(link.to);
                    check(pair, "ride " + std::to_string(link.object) + " wait point " +
                                    std::to_string(graph.GetNode(near.to).id) + " to stop " +
                                    std::to_string(graph.GetNode(link.to).id));
                }
            }
        // Across every wait-point link, its far end the goal: also the links that join no stop (their ride is not in
        // the graph); one failure line for all of them
        std::uint32_t rideless = 0;
        std::string firstRideless;
        for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
            for (TravelGraphLink const& link : graph.LinksOf(index))
            {
                if (!TravelGraph::IsWaitPointLink(link))
                    continue;
                TravelRoute::Request across = base;
                across.freeRides = freeRides;
                across.snapshot.position = pointOf(index);
                across.goal = pointOf(link.to);
                TravelRoute::Result const route = TravelRoute::Search(graph, across, TravelRoute::StuckEdges{}, {});
                std::string const leg = ridelessLeg(graph, route);
                if (leg.empty())
                    continue;
                if (!rideless++)
                    firstRideless = std::to_string(graph.GetNode(index).id) + " to " +
                                    std::to_string(graph.GetNode(link.to).id) + ", " + leg;
            }
        ++checks;
        if (rideless)
            failures.push_back("y) across " + std::to_string(rideless) + " wait-point links" +
                               (freeRides ? " (freeRides)" : "") +
                               " the route has a transport leg without a ride, first " + firstRideless);
    }
    // One label per vertex holds while a stop has one wait point
    std::uint32_t manyWaits = 0;
    for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
    {
        std::vector<std::uint32_t> waits;
        for (TravelGraphLink const& link : graph.LinksOf(index))
            if (TravelGraph::IsWaitPointLink(link) && std::find(waits.begin(), waits.end(), link.to) == waits.end())
                waits.push_back(link.to);
        manyWaits += graph.GetNode(index).waitStop && waits.size() > 1 ? 1 : 0;
    }
    ++checks;
    if (manyWaits)
        failures.push_back("y) " + std::to_string(manyWaits) + " stops of the shipped graph have several wait points");

    // A hand-made lift on Northrend: land A - wait point W (top) - stop S (the car's pose, 100 yd down the shaft) =
    // lift = stop T - wait point V - land B, 500 yd on. Its ride failed (its link refused, a replan): a bot that may
    // fly flies from where it stands, not from S over the wait point's link (free under freeRides, and S is nearer B)
    enum : std::uint32_t
    {
        A,
        W,
        S,
        T,
        V,
        B
    };
    constexpr std::uint32_t LIFT = 190118;
    TravelGraph lift;
    {
        TravelGraphBuilder builder;
        builder.AddNode(A, "A", 571, 0.0f, 0.0f, 300.0f);
        builder.AddNode(W, "Wdock", 571, 60.0f, 0.0f, 300.0f);
        builder.AddNode(S, "S", 571, 80.0f, 0.0f, 200.0f);
        builder.AddNode(T, "T", 571, 80.0f, 0.0f, 0.0f);
        builder.AddNode(V, "Vdock", 571, 100.0f, 0.0f, 0.0f);
        builder.AddNode(B, "B", 571, 600.0f, 0.0f, 0.0f);
        for (std::uint32_t stop = 0; stop < 2; ++stop)
            for (std::uint32_t direction = 0; direction < 2; ++direction)
            {
                TravelGraphBuilder::CrossingRow row;
                row.entry = LIFT;
                row.stop = stop;
                row.mapId = 571;
                row.x = 80.0f;
                row.z = stop ? 0.0f : 200.0f;
                row.direction = direction;
                builder.AddCrossing(row);
            }
        auto const link =
            [&builder](std::uint32_t from, std::uint32_t to, std::uint32_t type, std::uint32_t object, float distance)
        {
            for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
            {
                TravelGraphBuilder::LinkRow row;
                row.fromId = a;
                row.toId = b;
                row.type = type;
                row.object = object;
                row.distance = distance;
                row.extraCost = type == 3 && object ? 20.0f : 0.0f;
                builder.AddLink(row);
            }
        };
        link(A, W, 1, 0, 60.0f);
        link(W, S, 3, 0, 100.0f);
        link(S, T, 3, LIFT, 0.1f);
        link(T, V, 3, 0, 20.0f);
        link(V, B, 1, 0, 500.0f);
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(A, W, 0, 571, 0.0f, 0.0f, 300.0f);
        builder.Finish(lift, error);
        lift.Publish(0, 0);
    }
    TravelRoute::Request flyer = base;
    flyer.freeRides = true;
    flyer.snapshot.flyNorthrend = true;
    flyer.snapshot.flySpeed = 20.0f;
    flyer.snapshot.position = {571, 59.0f, 0.0f, 300.0f};
    flyer.goal = {571, 601.0f, 0.0f, 0.0f};
    TravelRoute::Result const ridden = TravelRoute::Search(lift, flyer, TravelRoute::StuckEdges{}, {});
    ++checks;
    if (!ridden.ok || std::none_of(ridden.legs.begin(), ridden.legs.end(),
                                   [](TravelRoute::Leg const& leg) { return leg.object == LIFT; }))
        failures.push_back("y) the hand-made lift is not ridden");
    TravelRoute::RefuseLink(flyer, lift.IndexOfId(S), lift.IndexOfId(T));
    TravelRoute::Result const flown = TravelRoute::Search(lift, flyer, TravelRoute::StuckEdges{}, {});
    std::string const rideless = ridelessLeg(lift, flown);
    ++checks;
    if (!flown.ok || !rideless.empty())
        failures.push_back("y) the hand-made lift, its ride failed: " +
                           (flown.ok ? "a fly edge leaves the stop entered over its wait point's link, " + rideless
                                     : std::string("no route")));
    return checks;
}

// z) An end at a node (NodeEnds) on a hand-made map: a bot within NODE_REACH_YARDS of a node starts there, a goal so
//    close to a node ends there, both at no cost, though a priced walk to another node would be cheaper; an end beyond
//    reach (in 3D), at a refused node or with its walk to the node refused joins its END_NODES nearest as before; the
//    direct walk stays for ends at no node and is no way between two ends at nodes; a bot at a node with no way out
//    is routed from its END_NODES nearest. Each mutant breaks one rule
struct StartIgnoresReach : TravelRoute::NodeEnds
{
    static bool AtNode(TravelRoute::Point const& end, TravelRoute::Point const& node, bool start)
    {
        return !start && NodeEnds::AtNode(end, node, start);
    }
};
struct GoalIgnoresReach : TravelRoute::NodeEnds
{
    static bool AtNode(TravelRoute::Point const& end, TravelRoute::Point const& node, bool start)
    {
        return start && NodeEnds::AtNode(end, node, start);
    }
};
struct PricedEnds : TravelRoute::NodeEnds
{
    static float Seconds(bool /*atNode*/, float walkSeconds) { return walkSeconds; }
};
struct FlatReach : TravelRoute::NodeEnds
{
    static bool AtNode(TravelRoute::Point const& end, TravelRoute::Point const& node, bool /*start*/)
    {
        return std::hypot(end.x - node.x, end.y - node.y) <= TravelRoute::NODE_REACH_YARDS;
    }
};
struct NoRetry : TravelRoute::NodeEnds
{
    static bool Retries() { return false; }
};
struct ReachExclusive : TravelRoute::NodeEnds
{
    static bool AtNode(TravelRoute::Point const& end, TravelRoute::Point const& node, bool /*start*/)
    {
        return TravelRoute::Distance(end, node) < TravelRoute::NODE_REACH_YARDS;
    }
};

enum : std::uint32_t
{
    END_S,  // the start region: S and, farther from the bots, F with the cheaper link
    END_F,
    END_G,  // the goal region: G and, farther from the goals, H with the cheaper link
    END_H,
    END_P,  // two nodes 40 yd apart, joined by a 60 yd link
    END_Q,
    END_V,  // a node 12 yd above the bot, and X 13 yd off on the ground with the cheaper link to Y
    END_X,
    END_Y,
    END_T,  // a node 3 yd from the bot that no link leaves, and N 12 yd off with a link to Z
    END_N,
    END_Z
};

std::string BuildNodeEnds(TravelGraph& graph)
{
    TravelGraphBuilder builder;
    builder.AddNode(END_S, "S", 0, 0.0f, 0.0f, 0.0f);
    builder.AddNode(END_F, "F", 0, 0.0f, 20.0f, 0.0f);
    builder.AddNode(END_G, "G", 0, 500.0f, 0.0f, 0.0f);
    builder.AddNode(END_H, "H", 0, 500.0f, 19.0f, 0.0f);
    builder.AddNode(END_P, "P", 0, 1000.0f, 0.0f, 0.0f);
    builder.AddNode(END_Q, "Q", 0, 1000.0f, 40.0f, 0.0f);
    builder.AddNode(END_V, "V", 0, 2000.0f, 0.0f, 12.0f);
    builder.AddNode(END_X, "X", 0, 2000.0f, 13.0f, 0.0f);
    builder.AddNode(END_Y, "Y", 0, 2500.0f, 0.0f, 0.0f);
    builder.AddNode(END_T, "T", 0, 3000.0f, 0.0f, 0.0f);
    builder.AddNode(END_N, "N", 0, 3000.0f, 15.0f, 0.0f);
    builder.AddNode(END_Z, "Z", 0, 3500.0f, 0.0f, 0.0f);
    auto const link = [&builder](std::uint32_t from, std::uint32_t to, float distance, bool back = true)
    {
        for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
        {
            if (a == to && !back)
                continue;
            TravelGraphBuilder::LinkRow row;
            row.fromId = a;
            row.toId = b;
            row.type = 1;
            row.distance = distance;
            builder.AddLink(row);
        }
    };
    link(END_S, END_G, 1000.0f);
    link(END_F, END_G, 400.0f);  // shorter than the straight walk to G, the bots' other way
    link(END_F, END_H, 300.0f);
    link(END_S, END_H, 2000.0f);
    link(END_P, END_Q, 60.0f);
    link(END_V, END_Y, 1000.0f);
    link(END_X, END_Y, 300.0f);
    link(END_N, END_T, 15.0f, false);
    link(END_N, END_Z, 400.0f);  // shorter than the straight walk to Z
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(END_S, END_G, 0, 0, 0.0f, 0.0f, 0.0f);
    builder.Finish(graph, error);
    graph.Publish(0, 0);
    return error;
}

struct EndCases
{
    std::uint32_t cases{0};
    std::vector<std::string> failed;
};

template <class Ends>
EndCases NodeEndCases(TravelGraph const& graph)
{
    EndCases out;
    auto const expect = [&out](bool ok, std::string const& what)
    {
        ++out.cases;
        if (!ok)
            out.failed.push_back(what);
    };
    constexpr float RUN = 7.0f;  // Snapshot::runSpeed's default
    auto const search = [&graph](TravelRoute::Point const& from, TravelRoute::Point const& to,
                                 std::vector<FailedAttempts::Entry> const& refused = {})
    {
        TravelRoute::Request request;
        request.snapshot.position = from;
        request.goal = to;
        request.refused = refused;
        return TravelRoute::GraphSearch<Ends>(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{},
                                              TravelRoute::FlyClosures{});
    };
    auto const first = [&graph](TravelRoute::Result const& route)
    {
        return route.ok && !route.legs.empty() && !route.legs.front().nodes.empty()
                   ? graph.GetNode(route.legs.front().nodes.front()).id
                   : TravelRoute::NO_LINK;
    };
    auto const last = [&graph](TravelRoute::Result const& route)
    {
        return route.ok && !route.legs.empty() && !route.legs.back().nodes.empty()
                   ? graph.GetNode(route.legs.back().nodes.back()).id
                   : TravelRoute::NO_LINK;
    };
    auto const near = [](float a, float b) { return std::fabs(a - b) < 0.01f; };

    TravelRoute::Point const nearS{0, 0.0f, 8.0f, 0.0f};  // S 8 yd, F 12 yd
    TravelRoute::Point const atG{0, 500.0f, 0.0f, 0.0f};
    TravelRoute::Result const started = search(nearS, atG);
    expect(first(started) == END_S && near(started.totalSeconds, 1000.0f / RUN),
           "start: a bot 8 yd from S starts at S, its route the links' seconds (via F with priced walks is cheaper)");
    expect(started.legs.size() == 1 && started.legs.front().nodes.size() == 2 && started.legs.front().from.y == 8.0f &&
               started.legs.front().to.x == 500.0f,
           "start: one walk leg from the bot's spot through S and G to the goal");
    TravelRoute::Result const boundary = search({0, 0.0f, -10.0f, 0.0f}, atG);
    expect(first(boundary) == END_S && near(boundary.totalSeconds, 1000.0f / RUN),
           "start: a bot exactly NODE_REACH_YARDS from S starts at S");
    TravelRoute::Result const beyond = search({0, 0.0f, -11.0f, 0.0f}, atG);
    expect(first(beyond) == END_F && near(beyond.totalSeconds, (31.0f + 400.0f) / RUN),
           "start: a bot 11 yd from S walks to the cheaper of its END_NODES nearest (F)");
    TravelRoute::Result const above = search({0, 2000.0f, 0.0f, 0.0f}, {0, 2500.0f, 0.0f, 0.0f});
    expect(first(above) == END_X && near(above.totalSeconds, (13.0f + 300.0f) / RUN),
           "start: a node 12 yd overhead is beyond reach (3D): the bot walks to X");

    TravelRoute::Point const atF{0, 0.0f, 20.0f, 0.0f};
    TravelRoute::Result const ended = search(atF, {0, 500.0f, 4.0f, 0.0f});  // G 4 yd, H 15 yd
    expect(last(ended) == END_G && near(ended.totalSeconds, 400.0f / RUN),
           "goal: a goal 4 yd from G ends at G at no cost (via H with a priced walk is cheaper)");
    expect(ended.ok && ended.legs.back().to.y == 4.0f, "goal: the last leg ends at the goal");
    TravelRoute::Result const off = search(atF, {0, 500.0f, 31.0f, 0.0f});  // H 12 yd, G 31 yd
    expect(last(off) == END_H && near(off.totalSeconds, (300.0f + 12.0f) / RUN),
           "goal: a goal 12 yd from H ends by a priced walk from the cheaper of its END_NODES nearest");

    FailedAttempts::Entry place;
    place.key.kind = FailedAttempts::Kind::Place;
    place.key.from = {0, 0.0f, 0.0f, 0.0f};
    place.cause = "no_route";
    TravelRoute::Result const refusedNode = search(nearS, atG, {place});
    expect(first(refusedNode) == END_F && near(refusedNode.totalSeconds, (12.0f + 400.0f) / RUN),
           "a refused node within reach is no end: the bot walks to F");
    FailedAttempts::Entry walk;
    walk.key.kind = FailedAttempts::Kind::Walk;
    walk.key.from = {0, 0.0f, 8.0f, 0.0f};
    walk.key.to = {0, 0.0f, 0.0f, 0.0f};
    walk.cause = "stuck";
    TravelRoute::Result const refusedWalk = search(nearS, atG, {walk});
    expect(first(refusedWalk) == END_F, "a refused walk to the node within reach: the bot walks to F");

    TravelRoute::Result const direct = search({0, 250.0f, 200.0f, 0.0f}, {0, 290.0f, 200.0f, 0.0f});
    expect(direct.ok && direct.legs.size() == 1 && direct.legs.front().nodes.empty() &&
               near(direct.totalSeconds, 40.0f / RUN),
           "ends at no node 40 yd apart: the direct walk");
    TravelRoute::Result const linked = search({0, 1000.0f, 0.0f, 0.0f}, {0, 1000.0f, 40.0f, 0.0f});
    expect(first(linked) == END_P && last(linked) == END_Q && near(linked.totalSeconds, 60.0f / RUN),
           "both ends at nodes 40 yd apart: the 60 yd link, no direct walk");
    TravelRoute::Result const trapped = search({0, 3000.0f, 3.0f, 0.0f}, {0, 3500.0f, 0.0f, 0.0f});
    expect(first(trapped) == END_N && near(trapped.totalSeconds, (12.0f + 400.0f) / RUN),
           "a bot at a node no link leaves: routed from its END_NODES nearest (N)");
    return out;
}

std::uint32_t NodeEndSelftest(std::vector<std::string>& failures)
{
    TravelGraph graph;
    std::string const error = BuildNodeEnds(graph);
    if (!error.empty())
    {
        failures.push_back("z) the hand-made map: " + error);
        return 1;
    }
    EndCases const real = NodeEndCases<TravelRoute::NodeEnds>(graph);
    for (std::string const& what : real.failed)
        failures.push_back("z) " + what);
    std::uint32_t checks = real.cases;
    auto const killed = [&](EndCases const& mutant, std::string const& name)
    {
        ++checks;
        if (mutant.failed.empty())
            failures.push_back("z) mutant " + name + " survived");
    };
    killed(NodeEndCases<StartIgnoresReach>(graph), "start ignores reach");
    killed(NodeEndCases<GoalIgnoresReach>(graph), "goal ignores reach");
    killed(NodeEndCases<PricedEnds>(graph), "end walk priced");
    killed(NodeEndCases<FlatReach>(graph), "reach in 2D");
    killed(NodeEndCases<ReachExclusive>(graph), "reach exclusive");
    killed(NodeEndCases<NoRetry>(graph), "no retry by the END_NODES nearest");
    return checks;
}

// j) An end's nodes are those the mesh joins it to (pathing PA55, NodeEnds::Pick): the follower's refused walks in the
//    bot's record tell which are not; of the JOIN_SCAN nearest, the END_NODES nearest not refused, the END_NODES
//    nearest only when every one is. A hand-made graph: map 0 a bot under a floor whose five nearest nodes stand 36 yd
//    above it (PA53 E: Stormwind, Telredor; G157's form), its joined node J sixth on the ground; map 1 a goal on a hill
//    (Orgrimmar's east hill, measurements/nav/places/orgrimmar-east-hill) with five nodes across the ridge and the
//    hill's own nodes sixth and seventh; map 2 a bot every scanned node of which is refused. Mutants: unjoined first,
//    no fallback, END_NODES + 1
struct UnjoinedFirst : TravelRoute::NodeEnds
{
    static std::vector<std::uint32_t> Pick(std::vector<std::uint32_t> const& scan, std::vector<bool> const&)
    {
        std::size_t const count = std::min(scan.size(), TravelRoute::END_NODES);
        return {scan.begin(), scan.begin() + static_cast<std::ptrdiff_t>(count)};
    }
};
struct NoFallback : TravelRoute::NodeEnds
{
    static std::vector<std::uint32_t> Pick(std::vector<std::uint32_t> const& scan, std::vector<bool> const& refused)
    {
        std::vector<std::uint32_t> joined;
        for (std::size_t i = 0; i < scan.size() && joined.size() < TravelRoute::END_NODES; ++i)
            if (!refused[i])
                joined.push_back(scan[i]);
        return joined;
    }
};
struct SixNodes : TravelRoute::NodeEnds
{
    static std::vector<std::uint32_t> Pick(std::vector<std::uint32_t> const& scan, std::vector<bool> const& refused)
    {
        std::vector<std::uint32_t> joined;
        for (std::size_t i = 0; i < scan.size() && joined.size() < TravelRoute::END_NODES + 1; ++i)
            if (!refused[i])
                joined.push_back(scan[i]);
        return joined.empty() ? scan : joined;
    }
};

// Pathing PA115b: the mesh's word of an end's nodes (EndChoice) not taken, a told walk priced by the straight
// distance, an end at a node within reach straight whatever its walk
struct ChoiceIgnored : TravelRoute::NodeEnds
{
    static bool TakesChoice() { return false; }
};
struct StraightPrice : TravelRoute::NodeEnds
{
    static float WalkYards(float straightYards, float) { return straightYards; }
};
struct ReachStraightOnly : TravelRoute::NodeEnds
{
    static bool WalkWithinReach(float) { return true; }
};
// Pathing PA129: a goal whose floor the mesh joins to no node ends the search (no goal node)
struct EmptyGoalTaken : TravelRoute::NodeEnds
{
    static bool TakesEmptyChoice(bool) { return true; }
};
// Pathing PA160: a start the mesh was not asked of (no node on its map, aboard) taken for a floor that joins nothing
struct UntoldJoinsNone : TravelRoute::NodeEnds
{
    static bool JoinsNone(TravelRoute::EndChoice const& choice) { return choice.nodes.empty(); }
};

enum JoinedEndNode : std::uint32_t
{
    JE_R0 = 1,  // map 0: five nodes on the floor 36 yd above the bot at (0, 0, 0)
    JE_R1,
    JE_R2,
    JE_R3,
    JE_R4,
    JE_J,   // map 0: the bot's joined node, sixth nearest, on its floor
    JE_GN,  // map 0: the goal's node, 3000 yd off
    JE_S,   // map 1: the bot's node, 1000 yd from the goal on the hill at (1000, 0, 0)
    JE_Q0,  // map 1: five nodes across the ridge, 12 to 20 yd from the goal
    JE_Q1,
    JE_Q2,
    JE_Q3,
    JE_Q4,
    JE_K1,  // map 1: the hill's own nodes, 30 and 36 yd from the goal (1998 and 1866 there)
    JE_K2,
    JE_T0,  // map 2: three nodes near the bot at (0, 0, 0) and the goal's node U 500 yd off
    JE_T1,
    JE_T2,
    JE_U
};

std::string BuildJoinedEnds(TravelGraph& graph)
{
    TravelGraphBuilder builder;
    for (std::uint32_t i = 0; i < 5; ++i)
        builder.AddNode(JE_R0 + i, "R" + std::to_string(i), 0, 2.0f * static_cast<float>(i), 0.0f, 36.0f);
    builder.AddNode(JE_J, "J", 0, 0.0f, 40.0f, 0.0f);
    builder.AddNode(JE_GN, "GN", 0, 3000.0f, 0.0f, 0.0f);
    builder.AddNode(JE_S, "S", 1, 0.0f, 0.0f, 0.0f);
    builder.AddNode(JE_Q0, "Q0", 1, 1012.0f, 0.0f, 0.0f);
    builder.AddNode(JE_Q1, "Q1", 1, 1000.0f, 14.0f, 0.0f);
    builder.AddNode(JE_Q2, "Q2", 1, 984.0f, 0.0f, 0.0f);
    builder.AddNode(JE_Q3, "Q3", 1, 1000.0f, -18.0f, 0.0f);
    builder.AddNode(JE_Q4, "Q4", 1, 1014.0f, -14.0f, 0.0f);
    builder.AddNode(JE_K1, "K1", 1, 1000.0f, 30.0f, 0.0f);
    builder.AddNode(JE_K2, "K2", 1, 970.0f, 20.0f, 0.0f);
    builder.AddNode(JE_T0, "T0", 2, 12.0f, 0.0f, 0.0f);
    builder.AddNode(JE_T1, "T1", 2, 0.0f, 14.0f, 0.0f);
    builder.AddNode(JE_T2, "T2", 2, -16.0f, 0.0f, 0.0f);
    builder.AddNode(JE_U, "U", 2, 0.0f, 500.0f, 0.0f);
    auto const link = [&builder](std::uint32_t from, std::uint32_t to, float distance)
    {
        for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = a;
            row.toId = b;
            row.type = 1;
            row.distance = distance;
            builder.AddLink(row);
        }
    };
    for (std::uint32_t i = 0; i < 5; ++i)
    {
        link(JE_R0 + i, JE_GN, 3000.0f);
        link(JE_S, JE_Q0 + i, 900.0f);
    }
    link(JE_J, JE_GN, 600.0f);
    link(JE_S, JE_K1, 950.0f);
    link(JE_S, JE_K2, 960.0f);
    for (std::uint32_t const t : {JE_T0, JE_T1, JE_T2})
        link(t, JE_U, 500.0f);
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(JE_J, JE_GN, 0, 0, 0.0f, 40.0f, 0.0f);  // the builder wants a path point
    builder.Finish(graph, error);
    graph.Publish(0, 0);
    return error;
}

template <class Ends>
EndCases JoinedEndCases(TravelGraph const& graph)
{
    EndCases out;
    auto const expect = [&out](bool ok, std::string const& what)
    {
        ++out.cases;
        if (!ok)
            out.failed.push_back(what);
    };
    auto const nodeAt = [&graph](std::uint32_t id)
    {
        TravelGraphNode const& node = graph.GetNode(graph.IndexOfId(id));
        return TravelRoute::Point{node.mapId, node.x, node.y, node.z};
    };
    auto const refusedWalk = [](TravelRoute::Point const& from, TravelRoute::Point const& to)
    {
        FailedAttempts::Entry walk;
        walk.key.kind = FailedAttempts::Kind::Walk;
        walk.key.from = {from.mapId, from.x, from.y, from.z};
        walk.key.to = {to.mapId, to.x, to.y, to.z};
        walk.cause = "no_join";
        return walk;
    };
    auto const search = [&graph](TravelRoute::Point const& from, TravelRoute::Point const& to,
                                 std::vector<FailedAttempts::Entry> const& refused)
    {
        TravelRoute::Request request;
        request.snapshot.position = from;
        request.goal = to;
        request.refused = refused;
        return TravelRoute::GraphSearch<Ends>(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{},
                                              TravelRoute::FlyClosures{});
    };
    auto const first = [&graph](TravelRoute::Result const& route)
    {
        return route.ok && !route.legs.empty() && !route.legs.front().nodes.empty()
                   ? graph.GetNode(route.legs.front().nodes.front()).id
                   : TravelRoute::NO_LINK;
    };
    auto const last = [&graph](TravelRoute::Result const& route)
    {
        return route.ok && !route.legs.empty() && !route.legs.back().nodes.empty()
                   ? graph.GetNode(route.legs.back().nodes.back()).id
                   : TravelRoute::NO_LINK;
    };

    TravelRoute::Point const under{0, 0.0f, 0.0f, 0.0f};
    TravelRoute::Point const goal0 = nodeAt(JE_GN);
    expect(first(search(under, goal0, {})) == JE_R0,
           "start: nothing refused: the END_NODES nearest only (R0; J sixth stays out though its link is cheaper)");
    std::vector<FailedAttempts::Entry> floor;
    for (std::uint32_t i = 0; i < 5; ++i)
        floor.push_back(refusedWalk(under, nodeAt(JE_R0 + i)));
    expect(first(search(under, goal0, floor)) == JE_J,
           "start: the five nearest on the floor above refused: the joined sixth (J) is the first node");

    TravelRoute::Point const bot1 = nodeAt(JE_S);
    TravelRoute::Point const hill{1, 1000.0f, 0.0f, 0.0f};
    std::vector<FailedAttempts::Entry> ridge;
    for (std::uint32_t i = 0; i < 3; ++i)
        ridge.push_back(refusedWalk(nodeAt(JE_Q0 + i), hill));
    expect(last(search(bot1, hill, ridge)) == JE_Q3,
           "goal: the three nearest across the ridge refused: the last walk from the nearest joined (Q3)");
    for (std::uint32_t i = 3; i < 5; ++i)
        ridge.push_back(refusedWalk(nodeAt(JE_Q0 + i), hill));
    expect(last(search(bot1, hill, ridge)) == JE_K1,
           "goal: the five nearest across the ridge refused: the last walk from the hill's own node (K1)");

    TravelRoute::Point const bot2{2, 0.0f, 0.0f, 0.0f};
    std::vector<FailedAttempts::Entry> all;
    for (std::uint32_t const t : {JE_T0, JE_T1, JE_T2, JE_U})
        all.push_back(refusedWalk(bot2, nodeAt(t)));
    TravelRoute::Result const none = search(bot2, nodeAt(JE_U), all);
    expect(!none.ok && none.failure == TravelRoute::Failure::NoRoute,
           "start: every scanned node refused: the nearest are offered as before and no route is found (no_route)");

    // Pathing PA115b (PA.23 item 4): where the request holds the mesh's word of an end's nodes (EndChoice: one search
    // run outward from the end, nearest first by walked yards) the search takes those nodes and prices their walks by
    // the yards told
    auto const told = [&graph](std::vector<std::pair<std::uint32_t, float>> const& nodes)
    {
        TravelRoute::EndChoice choice;
        choice.known = true;
        for (auto const& [id, yards] : nodes)
            choice.nodes.push_back({graph.IndexOfId(id), yards});
        return choice;
    };
    auto const chosen = [&graph](TravelRoute::Point const& from, TravelRoute::Point const& to,
                                 TravelRoute::EndChoice const& startEnd, TravelRoute::EndChoice const& goalEnd)
    {
        TravelRoute::Request request;
        request.snapshot.position = from;
        request.goal = to;
        request.startEnd = startEnd;
        request.goalEnd = goalEnd;
        return TravelRoute::GraphSearch<Ends>(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{},
                                              TravelRoute::FlyClosures{});
    };
    TravelRoute::EndChoice const untold;
    expect(
        first(chosen(under, goal0, told({{JE_J, 40.0f}}), untold)) == JE_J,
        "start by walk: the node on the bot's floor (J) is the first node though five lie nearer on the floor above");
    TravelRoute::Result const noStart = chosen(under, goal0, told({}), untold);
    expect(!noStart.ok && noStart.failure == TravelRoute::Failure::NoStartNode,
           "start by walk: no scanned node can be walked to: no start node, the nearest are not offered");
    expect(Ends::JoinsNone(told({})) && !Ends::JoinsNone(untold) && !Ends::JoinsNone(told({{JE_J, 40.0f}})),
           "start by walk: a floor joined to none of its scanned nodes joins nothing (PA160: its spot's second refusal "
           "gets the rescue); a start the mesh said nothing of (no node on its map, aboard) and a joined one do not");
    TravelRoute::Result const offFloor = chosen(bot1, hill, untold, told({}));
    expect(offFloor.ok,
           "goal by walk: a goal whose floor joins no scanned node (a place off the bots' floor) keeps the straight "
           "scan; its trip's goal walk ends in the region round it (PA129)");
    expect(last(chosen(bot1, hill, untold, told({{JE_K1, 30.0f}, {JE_K2, 36.0f}}))) == JE_K1,
           "goal by walk: the hill's own nodes, the last walk from the cheaper (K1: 950 + 30 yd)");
    expect(last(chosen(bot1, hill, untold, told({{JE_K2, 36.0f}, {JE_K1, 500.0f}}))) == JE_K2,
           "goal by walk: a node's walk is priced by the yards walked (K1 30 yd straight, 500 walked: K2)");
    TravelRoute::Point const byU{2, 0.0f, 495.0f, 0.0f};
    TravelRoute::Result const atU = chosen(bot2, byU, untold, told({{JE_U, 5.0f}}));
    TravelRoute::Result const underU = chosen(bot2, byU, untold, told({{JE_U, 80.0f}}));
    expect(atU.ok && underU.ok && underU.totalSeconds > atU.totalSeconds + 2.0f,
           "goal by walk: a goal 5 yd from a node whose walk is 80 yd is not at that node (the walk is priced)");
    return out;
}

std::uint32_t JoinedEndSelftest(std::vector<std::string>& failures)
{
    TravelGraph graph;
    std::string const error = BuildJoinedEnds(graph);
    if (!error.empty())
    {
        failures.push_back("j) the hand-made map: " + error);
        return 1;
    }
    EndCases const real = JoinedEndCases<TravelRoute::NodeEnds>(graph);
    for (std::string const& what : real.failed)
        failures.push_back("j) " + what);
    std::uint32_t checks = real.cases;
    auto const killed = [&](EndCases const& mutant, std::string const& name)
    {
        ++checks;
        if (mutant.failed.empty())
            failures.push_back("j) mutant " + name + " survived");
    };
    killed(JoinedEndCases<UnjoinedFirst>(graph), "unjoined first");
    killed(JoinedEndCases<NoFallback>(graph), "no fallback");
    killed(JoinedEndCases<SixNodes>(graph), "END_NODES + 1");
    killed(JoinedEndCases<ChoiceIgnored>(graph), "the mesh's nodes not taken");
    killed(JoinedEndCases<StraightPrice>(graph), "a told walk priced straight");
    killed(JoinedEndCases<ReachStraightOnly>(graph), "at a node within reach straight whatever the walk");
    killed(JoinedEndCases<EmptyGoalTaken>(graph), "a goal joined to no node ends the search");
    killed(JoinedEndCases<UntoldJoinsNone>(graph), "a start the mesh was not asked of joins nothing");
    return checks;
}

// k) `route none` says why (pathing PA56; PA30 section 4): the search's counts at its ends (SearchCounts) on j)'s map,
//    read by the row's alternatives start_nodes, goal_nodes and refused (RefusedCount). Map 2: every walk to a node
//    refused (the record decides: refused 4), the goal's node at a refused place (refused 1), a goal on a map without
//    nodes (the goal side: goal nodes 0), the flying way refused alone (refused 1), a route's counts too. Mutants: the
//    row as before (no counts), the ways and the own spot count nothing, the places only
using RefusedRule = std::uint32_t (*)(TravelRoute::SearchCounts const&);

EndCases NoneCountCases(TravelGraph const& graph, RefusedRule refused)
{
    EndCases out;
    auto const expect = [&out](bool ok, std::string const& what)
    {
        ++out.cases;
        if (!ok)
            out.failed.push_back(what);
    };
    auto const nodeAt = [&graph](std::uint32_t id)
    {
        TravelGraphNode const& node = graph.GetNode(graph.IndexOfId(id));
        return TravelRoute::Point{node.mapId, node.x, node.y, node.z};
    };
    auto const entry = [](FailedAttempts::Kind kind, TravelRoute::Point const& from, TravelRoute::Point const& to)
    {
        FailedAttempts::Entry refusal;
        refusal.key.kind = kind;
        refusal.key.from = {from.mapId, from.x, from.y, from.z};
        refusal.key.to = {to.mapId, to.x, to.y, to.z};
        refusal.cause = kind == FailedAttempts::Kind::Walk ? "no_walk" : "no_route";
        return refusal;
    };
    auto const search = [&graph](TravelRoute::Point const& from, TravelRoute::Point const& to,
                                 std::vector<FailedAttempts::Entry> const& refusals)
    {
        TravelRoute::Request request;
        request.snapshot.position = from;
        request.goal = to;
        request.refused = refusals;
        return TravelRoute::GraphSearch(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{},
                                        TravelRoute::FlyClosures{});
    };
    TravelRoute::Point const bot2{2, 0.0f, 0.0f, 0.0f};
    TravelRoute::Point const goal = nodeAt(JE_U);
    std::vector<FailedAttempts::Entry> walks;
    for (std::uint32_t const t : {JE_T0, JE_T1, JE_T2, JE_U})
        walks.push_back(entry(FailedAttempts::Kind::Walk, bot2, nodeAt(t)));
    TravelRoute::Result const byWalks = search(bot2, goal, walks);
    expect(!byWalks.ok && byWalks.counts.startNodes > 0 && byWalks.counts.goalNodes > 0 &&
               byWalks.counts.refusedWalks == 4 && refused(byWalks.counts) == 4,
           "every walk refused: start and goal nodes left, refused 4 (the record decides)");
    TravelRoute::Result const byPlace = search(bot2, goal, {entry(FailedAttempts::Kind::Place, goal, goal)});
    expect(byPlace.counts.refusedPlaces == 1 && refused(byPlace.counts) == 1,
           "the goal's node at a refused place: refused places 1, refused 1");
    TravelRoute::Result const noGoal = search(bot2, {3, 0.0f, 0.0f, 0.0f}, {});
    expect(!noGoal.ok && noGoal.failure == TravelRoute::Failure::NoGoalNode && noGoal.counts.goalNodes == 0 &&
               noGoal.counts.startNodes > 0 && refused(noGoal.counts) == 0,
           "a goal on a map without nodes: goal nodes 0, start nodes left, refused 0 (the goal side)");
    FailedAttempts::Entry way;
    way.key.kind = FailedAttempts::Kind::Way;
    way.key.way = FailedAttempts::Way::Flying;
    way.cause = "landing";
    TravelRoute::Result const byWay = search(bot2, goal, {way});
    expect(byWay.ok && byWay.counts.flyingRefused && refused(byWay.counts) == 1,
           "the flying way refused alone: refused 1, the counts filled on a route too");
    TravelRoute::Result const clean = search(bot2, goal, {});
    expect(clean.ok && clean.counts.startNodes > 0 && clean.counts.goalNodes > 0 && refused(clean.counts) == 0,
           "nothing refused: start and goal nodes left, refused 0");
    TravelRoute::SearchCounts spot;
    spot.noTakeoffHere = true;
    spot.hearthRefused = true;
    expect(refused(spot) == 2, "no takeoff where the bot stands and the hearth refused: refused 2");
    return out;
}

std::uint32_t NoneCountSelftest(std::vector<std::string>& failures)
{
    TravelGraph graph;
    std::string const error = BuildJoinedEnds(graph);
    if (!error.empty())
    {
        failures.push_back("k) the hand-made map: " + error);
        return 1;
    }
    EndCases const real = NoneCountCases(graph, TravelRoute::RefusedCount);
    for (std::string const& what : real.failed)
        failures.push_back("k) " + what);
    std::uint32_t checks = real.cases;
    auto const killed = [&](EndCases const& mutant, std::string const& name)
    {
        ++checks;
        if (mutant.failed.empty())
            failures.push_back("k) mutant " + name + " survived");
    };
    killed(NoneCountCases(graph, [](TravelRoute::SearchCounts const&) -> std::uint32_t { return 0; }),
           "the row as before (no counts)");
    killed(NoneCountCases(graph, [](TravelRoute::SearchCounts const& c) -> std::uint32_t
                          { return c.refusedWalks + c.refusedPlaces + c.refusedLinks + c.refusedTakeoffs; }),
           "the ways and the own spot count nothing");
    killed(NoneCountCases(graph, [](TravelRoute::SearchCounts const& c) -> std::uint32_t { return c.refusedPlaces; }),
           "the places only");
    return checks;
}

// p) A portal link's gate (PA38c; G145, G148, G333, G334, G337). PortalGate on plain facts: a trigger link without a
//    teleport row, bound to SmartTrigger, on another map, unknown or with its row's target not at the far node stays
//    out; a raid or keyed target is no bot's; the level and the object's sides pass through. Then the search on a
//    hand-made graph (land A - portal P > Q on another map - land B): the level gate (the Blasted Lands pair's 58,
//    cause A, not run live: PA38b's bots stood above it), the side gate and a gate nobody passes
std::uint32_t PortalGateSelftest(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("p) " + what);
    };
    constexpr float EXIT = TravelLegs::PORTAL_EXIT_YARDS;
    TravelPortalFacts trigger;  // a plain teleport trigger on map 571 into map 1 at (100, 0)
    trigger.trigger = true;
    trigger.known = true;
    trigger.triggerMap = 571;
    trigger.hasRow = true;
    trigger.targetMap = 1;
    trigger.targetX = 100.0f;
    auto const use = [&](TravelPortalFacts const& facts, std::uint32_t toMap = 1, float toX = 100.0f)
    { return PortalGate(facts, 571, toMap, toX, 0.0f, EXIT); };
    check(use(trigger).use == TravelPortalUse::Usable && use(trigger).teams == TRAVEL_BOTH_TEAMS,
          "a plain teleport trigger is not usable by both sides");
    TravelPortalFacts noRow = trigger;
    noRow.hasRow = false;
    check(use(noRow).use == TravelPortalUse::NoRow, "B: a trigger without a teleport row stays in");
    TravelPortalFacts smart = trigger;
    smart.scripted = true;
    check(use(smart).use == TravelPortalUse::Scripted, "G337: a SmartTrigger-bound trigger stays in");
    TravelPortalFacts elsewhere = trigger;
    elsewhere.triggerMap = 0;
    check(use(elsewhere).use == TravelPortalUse::OtherMap, "a trigger on another map stays in");
    TravelPortalFacts unknown = trigger;
    unknown.known = false;
    check(use(unknown).use == TravelPortalUse::NoTrigger, "an unknown trigger stays in");
    check(use(trigger, 0).use == TravelPortalUse::WrongArrival, "G334: a row into another map than the far node's");
    TravelPortalFacts oneMap = trigger;
    oneMap.targetMap = 571;
    check(PortalGate(oneMap, 571, 571, 100.0f + EXIT + 1.0f, 0.0f, EXIT).use == TravelPortalUse::WrongArrival,
          "G334: a one-map row beyond PORTAL_EXIT_YARDS of the far node stays in");
    check(PortalGate(oneMap, 571, 571, 100.0f + EXIT - 1.0f, 0.0f, EXIT).use == TravelPortalUse::Usable,
          "a one-map row within PORTAL_EXIT_YARDS of the far node is left out");
    TravelPortalFacts raid = trigger;
    raid.raid = true;
    raid.minLevel = 80;
    check(use(raid).use == TravelPortalUse::Usable && use(raid).teams == TRAVEL_BOTH_TEAMS && use(raid).raid &&
              use(raid).level == 80 && !use(trigger).raid,
          "a raid entrance is not kept for raid groups at its level");
    TravelPortalFacts keyed = trigger;
    keyed.keyed = true;
    check(use(keyed).teams == 0, "a keyed entrance is some bot's");
    TravelPortalFacts orb;  // a static object (an orb or a portal) with a side and a level
    orb.teams = TravelGraph::TAXI_HORDE;
    orb.minLevel = 58;
    TravelPortalGate const orbGate = PortalGate(orb, 530, 0, 0.0f, 0.0f, EXIT);
    check(orbGate.use == TravelPortalUse::Usable && orbGate.teams == TravelGraph::TAXI_HORDE && orbGate.level == 58,
          "a static object's side and level do not pass through");
    TravelPortalFacts neutralOrb;
    check(PortalGate(neutralOrb, 530, 530, 9999.0f, 0.0f, EXIT).use == TravelPortalUse::Usable &&
              PortalGate(neutralOrb, 530, 530, 0.0f, 0.0f, EXIT).teams == TRAVEL_BOTH_TEAMS,
          "a neutral orb (one map, its landing far from any row) is not everybody's");

    enum : std::uint32_t
    {
        A,
        P,
        Q,
        B
    };
    static constexpr std::uint32_t PORTAL = 195142;
    auto const route = [&](std::uint8_t teams, std::uint8_t level, std::uint8_t botTeam, std::uint8_t botLevel,
                           bool raidPortal = false, bool raidGroup = false)
    {
        TravelGraph graph;
        TravelGraphBuilder builder;
        builder.AddNode(A, "A", 1, 0.0f, 0.0f, 0.0f);
        builder.AddNode(P, "P", 1, 100.0f, 0.0f, 0.0f);
        builder.AddNode(Q, "Q", 0, 0.0f, 0.0f, 0.0f);
        builder.AddNode(B, "B", 0, 100.0f, 0.0f, 0.0f);
        for (auto const& [from, to] : {std::pair{A, P}, std::pair{P, A}, std::pair{Q, B}, std::pair{B, Q}})
        {
            TravelGraphBuilder::LinkRow walk;
            walk.fromId = from;
            walk.toId = to;
            walk.type = 1;
            walk.distance = 100.0f;
            builder.AddLink(walk);
        }
        TravelGraphBuilder::LinkRow portal;
        portal.fromId = P;
        portal.toId = Q;
        portal.type = static_cast<std::uint32_t>(TravelLinkType::StaticPortal);
        portal.object = PORTAL;
        portal.distance = 0.1f;
        portal.extraCost = 3.0f;
        portal.useTeams = teams;
        portal.useLevel = level;
        portal.useRaid = raidPortal;
        builder.AddLink(portal);
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(A, P, 0, 1, 0.0f, 0.0f, 0.0f);
        builder.Finish(graph, error);
        graph.Publish(0, 0);
        TravelRoute::Request request;
        request.snapshot.runSpeed = 7.0f;
        request.snapshot.team = botTeam;
        request.snapshot.level = botLevel;
        request.snapshot.raidGroup = raidGroup;
        request.snapshot.position = {1, 1.0f, 0.0f, 0.0f};
        request.goal = {0, 101.0f, 0.0f, 0.0f};
        TravelRoute::Result const result = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
        return result.ok && std::any_of(result.legs.begin(), result.legs.end(),
                                        [](TravelRoute::Leg const& leg) { return leg.object == PORTAL; });
    };
    check(route(TravelGraph::TAXI_HORDE, 58, 1, 58), "a Horde bot at the level gets no route through its portal");
    check(!route(TravelGraph::TAXI_HORDE, 58, 1, 57), "A: a bot below the portal's level is routed through it");
    check(!route(TravelGraph::TAXI_HORDE, 58, 0, 80), "G148: a bot of the other side is routed through the portal");
    check(route(TRAVEL_BOTH_TEAMS, 0, 0, 1), "a portal without a gate is refused");
    check(!route(0, 80, 1, 80), "a keyed portal (no side) is given to a bot");
    check(!route(TRAVEL_BOTH_TEAMS, 50, 0, 60, true, false), "a raid's entrance is given to a bot in no raid group");
    check(route(TRAVEL_BOTH_TEAMS, 50, 0, 60, true, true), "WPE34: a raid group's member finds no way into its raid");
    check(!route(TRAVEL_BOTH_TEAMS, 50, 0, 49, true, true), "a raider below the entrance's level is routed through");

    // The way through a dungeon with two entrances: A > X (in the dungeon) > B is shorter than the road A - B
    auto const through = [&](std::uint32_t middleMap, TravelRoute::Point const& from, TravelRoute::Point const& to)
    {
        enum : std::uint32_t
        {
            NEAR,
            MIDDLE,
            FAR
        };
        TravelGraph graph;
        TravelGraphBuilder builder;
        builder.AddNode(NEAR, "near", 0, 0.0f, 0.0f, 0.0f);
        builder.AddNode(MIDDLE, "middle", middleMap, 0.0f, 0.0f, 0.0f);
        builder.AddNode(FAR, "far", 0, 3000.0f, 0.0f, 0.0f);
        auto const link = [&builder](std::uint32_t a, std::uint32_t b, TravelLinkType type, std::uint32_t object)
        {
            for (auto const& [start, end] : {std::pair{a, b}, std::pair{b, a}})
            {
                TravelGraphBuilder::LinkRow row;
                row.fromId = start;
                row.toId = end;
                row.type = static_cast<std::uint32_t>(type);
                row.object = object;
                row.distance = type == TravelLinkType::Walk ? 3000.0f : 0.1f;
                row.extraCost = type == TravelLinkType::Walk ? 0.0f : 3.0f;
                builder.AddLink(row);
            }
        };
        link(NEAR, MIDDLE, TravelLinkType::StaticPortal, PORTAL);
        link(MIDDLE, FAR, TravelLinkType::StaticPortal, PORTAL + 1);
        link(NEAR, FAR, TravelLinkType::Walk, 0);
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(NEAR, FAR, 0, 0, 1500.0f, 0.0f, 0.0f);
        builder.Finish(graph, error);
        graph.Publish(0, 0);
        TravelRoute::Request request;
        request.snapshot.runSpeed = 7.0f;
        request.snapshot.level = 60;
        request.snapshot.position = from;
        request.goal = to;
        TravelRoute::Result const result = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
        std::size_t const portals =
            static_cast<std::size_t>(std::count_if(result.legs.begin(), result.legs.end(), [](auto const& leg)
                                                   { return leg.type == TravelRoute::LegType::StaticPortal; }));
        return result.ok ? static_cast<int>(portals) : -1;
    };
    constexpr std::uint32_t DUNGEON = 329;
    TravelRoute::Point const near{0, 1.0f, 0.0f, 0.0f};
    TravelRoute::Point const far{0, 3001.0f, 0.0f, 0.0f};
    TravelRoute::Point const inside{DUNGEON, 1.0f, 0.0f, 0.0f};
    check(through(DUNGEON, near, far) == 0, "a route leads through a dungeon with two entrances");
    check(through(530, near, far) == 2, "the way over another map of the open world is refused");
    check(through(DUNGEON, near, inside) == 1, "a dungeon is not reached any more");
    check(through(DUNGEON, inside, far) == 1, "a bot in a dungeon finds no way out");
    return checks;
}

// s) Planner-8 PQ14: a bot shut in. A hand-made chain of 100 nodes, 200 yd apart; the bot stands between C10 and C11,
//    the goal is C99. With the links C8-C9 and C12-C13 refused the search ends after a few nodes, knows when the first
//    of them opens and is a shut-in one; with one link halfway to the goal refused it visits the chain and is not; a
//    link the search closed itself (RefuseLink) tells no time
std::uint32_t ShutInSelftest(std::vector<std::string>& failures)
{
    constexpr std::uint32_t NODES = 100;
    constexpr float STEP = 200.0f;
    constexpr std::uint32_t FIRST_MS = 90000;
    constexpr std::uint32_t LAST_MS = 400000;
    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("s) " + what);
    };
    TravelGraph graph;
    TravelGraphBuilder builder;
    for (std::uint32_t i = 0; i < NODES; ++i)
        builder.AddNode(i, "C" + std::to_string(i), 0, STEP * static_cast<float>(i), 0.0f, 0.0f);
    for (std::uint32_t i = 0; i + 1 < NODES; ++i)
        for (auto const& [from, to] : {std::pair{i, i + 1}, std::pair{i + 1, i}})
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = from;
            row.toId = to;
            row.type = 1;
            row.distance = STEP;
            builder.AddLink(row);
        }
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(0, 1, 0, 0, 0.0f, 0.0f, 0.0f);
    builder.Finish(graph, error);
    graph.Publish(0, 0);
    if (!error.empty() || !graph.IsReady())
    {
        check(false, "the chain builds: " + error);
        return checks;
    }
    auto const refused = [&graph](std::uint32_t from, std::uint32_t to, std::uint32_t opensMs)
    {
        FailedAttempts::Entry entry;
        entry.key.kind = FailedAttempts::Kind::Link;
        entry.key.fromNode = graph.IndexOfId(from);
        entry.key.toNode = graph.IndexOfId(to);
        entry.cause = "way_blocked";
        entry.lastMs = 30000;
        entry.liveMs = opensMs - entry.lastMs;
        return entry;
    };
    TravelRoute::Request request;
    request.snapshot.position = {0, STEP * 10.5f, 0.0f, 0.0f};
    request.goal = {0, STEP * static_cast<float>(NODES - 1), 0.0f, 0.0f};
    request.startEnd.known = true;
    request.startEnd.nodes = {{graph.IndexOfId(10), STEP / 2.0f}, {graph.IndexOfId(11), STEP / 2.0f}};
    auto const search = [&graph](TravelRoute::Request const& asked)
    { return TravelRoute::SearchWithoutRoundabout(graph, asked, TravelRoute::StuckEdges{}, TravelRoute::Params{}); };

    TravelRoute::Result const open = search(request);
    check(open.ok && !open.linkOpensMs && !TravelRoute::ShutIn(open), "nothing refused: a route");

    TravelRoute::Request shut = request;
    shut.refused = {refused(8, 9, LAST_MS), refused(13, 12, FIRST_MS), refused(50, 51, 40000)};
    TravelRoute::Result const inside = search(shut);
    check(!inside.ok && TravelRoute::ShutIn(inside) && inside.linkOpensMs == FIRST_MS,
          "both ways out refused: shut in, until the first of the links it met opens (" +
              std::to_string(inside.expandedNodes) + " nodes)");

    TravelRoute::Request atGoal = request;
    atGoal.refused = {refused(60, 61, FIRST_MS)};
    TravelRoute::Result const far = search(atGoal);
    check(!far.ok && far.linkOpensMs == FIRST_MS && far.expandedNodes > TravelRoute::SHUT_IN_NODES &&
              !TravelRoute::ShutIn(far),
          "the way refused halfway to the goal: the goal's failure (" + std::to_string(far.expandedNodes) + " nodes)");

    TravelRoute::Request closed = request;
    TravelRoute::RefuseLink(closed, graph.IndexOfId(8), graph.IndexOfId(9));
    TravelRoute::RefuseLink(closed, graph.IndexOfId(12), graph.IndexOfId(13));
    TravelRoute::Result const own = search(closed);
    check(!own.ok && !own.linkOpensMs && !TravelRoute::ShutIn(own), "the search's own closures are no refused link");

    // Planner-9 PR4: a noted creature's circle shuts as a refused link does, and tells when it opens: the note's end
    auto const circle = [](float x, std::uint32_t notedMs)
    {
        BlockedWay::Spot spot;
        spot.x = x;
        spot.radius = 20.0f;
        spot.bandYards = 10.0f;
        spot.notedMs = notedMs;
        return spot;
    };
    constexpr std::uint32_t EARLY_MS = 5000;
    constexpr std::uint32_t LATE_MS = 9000;
    TravelRoute::Request walked = request;
    walked.startEnd.nodes = {{graph.IndexOfId(10), STEP / 2.0f},
                             {graph.IndexOfId(11), STEP / 2.0f},
                             {graph.IndexOfId(9), STEP * 1.5f},
                             {graph.IndexOfId(12), STEP * 1.5f}};
    walked.blocked = {circle(STEP * 10.25f, LATE_MS), circle(STEP * 10.75f, EARLY_MS)};
    TravelRoute::Result const noNodes = search(walked);
    check(!noNodes.ok && TravelRoute::ShutIn(noNodes) && noNodes.linkOpensMs == EARLY_MS + BlockedWay::NOTE_MS,
          "four start walks shut by notes alone: shut in, until the earliest note's end (" +
              std::to_string(noNodes.expandedNodes) + " nodes)");

    TravelRoute::Request linked = request;
    linked.blocked = {circle(STEP * 8.5f, LATE_MS), circle(STEP * 12.5f, EARLY_MS)};
    TravelRoute::Result const noLinks = search(linked);
    check(!noLinks.ok && TravelRoute::ShutIn(noLinks) && noLinks.linkOpensMs == EARLY_MS + BlockedWay::NOTE_MS,
          "both links out shut by notes: shut in, until the earliest note's end (" +
              std::to_string(noLinks.expandedNodes) + " nodes)");

    TravelRoute::Request oneWay = walked;
    oneWay.blocked = {circle(STEP * 10.25f, LATE_MS)};
    TravelRoute::Result const out = search(oneWay);
    check(out.ok && !TravelRoute::ShutIn(out), "one way out left open: a route");

    TravelRoute::Request noteAtGoal = request;
    noteAtGoal.blocked = {circle(STEP * 60.5f, EARLY_MS)};
    TravelRoute::Result const farNote = search(noteAtGoal);
    check(!farNote.ok && farNote.linkOpensMs == EARLY_MS + BlockedWay::NOTE_MS &&
              farNote.expandedNodes > TravelRoute::SHUT_IN_NODES && !TravelRoute::ShutIn(farNote),
          "a far goal without a route: the goal's failure (" + std::to_string(farNote.expandedNodes) + " nodes)");
    return checks;
}

// be) Awareness-9 BE5: a note of a blocked way refuses the trip that wrote it, not the next one. A hand-made graph in
//     Northrend: A - M - B in a line, 400 yd apart, a longer way A - D - B (only with `detour`), and the island I, a
//     node without a link, which only a flyer reaches. A creature on A - M was noted with its circle and its link.
//     `askFailed`: whether the trip's failed leg is asked (the mutant: it is not)
std::uint32_t PastNoteChecks(std::vector<std::string>& failures, bool askFailed)
{
    using TravelLegs::FailReason;
    constexpr std::uint32_t MAP = TravelRoute::FLY_MAP_NORTHREND;
    enum : std::uint32_t
    {
        A,
        M,
        B,
        D,
        I
    };
    std::array<TravelRoute::Point, 5> const at{{{MAP, 0.0f, 0.0f, 100.0f},
                                                {MAP, 400.0f, 0.0f, 100.0f},
                                                {MAP, 800.0f, 0.0f, 100.0f},
                                                {MAP, 400.0f, 600.0f, 100.0f},
                                                {MAP, 400.0f, -2000.0f, 100.0f}}};
    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("be) " + what);
    };
    auto const build = [&at](TravelGraph& graph, bool detour)
    {
        TravelGraphBuilder builder;
        for (std::uint32_t node = A; node <= I; ++node)
            builder.AddNode(node, "n" + std::to_string(node), MAP, at[node].x, at[node].y, at[node].z);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> links{{A, M}, {M, B}};
        if (detour)
            links.insert(links.end(), {{A, D}, {D, B}});
        for (auto const& [one, other] : links)
            for (auto const& [from, to] : {std::pair{one, other}, std::pair{other, one}})
            {
                TravelGraphBuilder::LinkRow row;
                row.fromId = from;
                row.toId = to;
                row.type = 1;
                row.distance = TravelRoute::Distance(at[from], at[to]);
                builder.AddLink(row);
            }
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(A, M, 0, MAP, at[A].x, at[A].y, at[A].z);
        builder.Finish(graph, error);
        graph.Publish(0, 0);
        return error;
    };
    TravelGraph line;
    TravelGraph ring;
    std::string const error = build(line, false) + build(ring, true);
    if (!error.empty() || !line.IsReady() || !ring.IsReady())
    {
        check(false, "the graphs build: " + error);
        return checks;
    }
    auto const link = [&line](std::uint32_t from, std::uint32_t to, std::string_view cause)
    {
        FailedAttempts::Entry entry;
        entry.key.kind = FailedAttempts::Kind::Link;
        entry.key.fromNode = line.IndexOfId(from);
        entry.key.toNode = line.IndexOfId(to);
        entry.cause = cause;
        entry.lastMs = RECORD_NOW_MS;
        entry.liveMs = RECORD_BASE_MS;
        return entry;
    };
    BlockedWay::Spot circle;
    circle.mapId = MAP;
    circle.x = 200.0f;
    circle.z = 100.0f;
    circle.radius = 20.0f;
    circle.bandYards = 10.0f;
    circle.notedMs = RECORD_NOW_MS;
    // The bot at A, as the follower asks for its trip
    auto const ask = [&](TravelLegs::Trip const& trip, std::uint32_t goal)
    {
        TravelRoute::Request request{{}, at[goal]};
        request.snapshot.position = at[A];
        request.startEnd.known = true;
        request.startEnd.nodes = {{line.IndexOfId(A), 0.0f}};
        request.goalEnd.known = true;
        request.goalEnd.nodes = {{line.IndexOfId(goal), 0.0f}};
        request.refused = {link(A, M, FailedAttempts::WAY_BLOCKED_WORD)};
        request.blocked = {circle};
        request.pastNotes = TravelLegs::MayPassNotes(askFailed ? trip : TravelLegs::Trip{});
        return request;
    };
    auto const search = [](TravelGraph const& graph, TravelRoute::Request const& request)
    { return TravelRoute::SearchPastNotes(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{}); };
    auto const passes = [&line](TravelRoute::Result const& route, std::uint32_t node)
    {
        return std::any_of(route.legs.begin(), route.legs.end(), [&](TravelRoute::Leg const& leg)
                           { return std::ranges::find(leg.nodes, line.IndexOfId(node)) != leg.nodes.end(); });
    };

    TravelLegs::Trip const fresh;
    TravelRoute::Result const only = search(line, ask(fresh, B));
    check(only.ok && only.pastNotes == 2 && passes(only, M), "a new trip takes the noted way where it is the only one");
    TravelRoute::Request circleOnly = ask(fresh, B);
    circleOnly.refused.clear();
    TravelRoute::Result const pastCircle = search(line, circleOnly);
    check(pastCircle.ok && pastCircle.pastNotes == 1, "and where the creature's place alone shuts it");

    TravelLegs::Trip blocked;
    TravelLegs::AfterFailure(blocked, FailReason::WayBlocked);
    TravelRoute::Result const replan = search(line, ask(blocked, B));
    check(!replan.ok && !replan.pastNotes && replan.linkOpensMs == RECORD_NOW_MS + RECORD_BASE_MS,
          "the trip given up at the creature finds no way past it");
    std::vector<std::uint32_t> const noted = TravelRoute::NotedEnds(line, ask(fresh, B), true);
    check(std::ranges::find(noted, line.IndexOfId(M)) != noted.end() &&
              std::ranges::find(noted, line.IndexOfId(A)) == noted.end() &&
              TravelRoute::NotedEnds(line, ask(blocked, B), true).empty(),
          "the start nodes behind the creature are asked for a new trip alone");
    TravelLegs::Trip stuck;
    TravelLegs::AfterFailure(stuck, FailReason::Stuck);
    check(search(line, ask(stuck, B)).ok, "a trip that failed at something else passes an older note");

    for (TravelLegs::Trip const& trip : {fresh, blocked})
    {
        TravelRoute::Result const round = search(ring, ask(trip, B));
        check(round.ok && !round.pastNotes && passes(round, D) && !passes(round, M), "another way is taken, unmarked");
    }

    TravelRoute::Request noPath = ask(fresh, B);
    noPath.refused.push_back(link(M, B, "no_path"));
    TravelRoute::Result const refused = search(line, noPath);
    check(!refused.ok && !refused.pastNotes, "a link refused for another cause stays refused past the notes");

    TravelRoute::Request flight = ask(fresh, I);
    flight.snapshot.level = 80;
    flight.snapshot.flyNorthrend = true;
    flight.snapshot.flySpeed = 7.0f * 3.8f;
    check(search(line, flight).ok, "a flyer reaches the island");
    for (std::uint32_t const node : {A, M, B})
    {
        FailedAttempts::Entry entry;
        entry.key.kind = FailedAttempts::Kind::Place;
        entry.key.from = {at[node].mapId, at[node].x, at[node].y, at[node].z};
        entry.cause = "takeoff";
        entry.lastMs = RECORD_NOW_MS;
        entry.liveMs = RECORD_BASE_MS;
        flight.refused.push_back(entry);
    }
    check(!search(line, flight).ok, "a refused takeoff stays refused past the notes");

    // The goal's own entry after the search without a route: none from the trip that was given up at the creature
    auto const goalRefused = [&at](TravelLegs::Trip trip)
    {
        FailedAttempts::Record record;
        Failed(record, trip, FailReason::NoRoute, at[B], at[A]);
        return !FailedAttempts::LiveEntries(record, RECORD_NOW_MS).empty();
    };
    check(!goalRefused(blocked), "a blocked trip's search without a route refuses its goal for the next trip");
    check(goalRefused(fresh), "another trip's search without a route does not refuse its goal");
    return checks;
}

std::uint32_t PastNoteSelftest(std::vector<std::string>& failures)
{
    std::uint32_t const checks = PastNoteChecks(failures, true);
    std::vector<std::string> caught;
    PastNoteChecks(caught, false);
    if (caught.empty())
        failures.push_back("be) the mutant that does not ask the failed leg survived");
    return checks + 1;
}

// road) The road's price (PA117j): a walk link between two road nodes counts ROAD_PRICE of its walk seconds in the
//    route's choice. A hand-made graph on one map: a straight off-road chain O (a node every 25 yd, so an end's
//    END_NODES nearest are all its own) and beside it, ROAD_OFFSET yd away, a road chain R (a node every 50 yd) that
//    old links join to O at three places. The long trip's detour onto the road and off it is under 1 / ROAD_PRICE of
//    the straight walk: the road wins; on the short trip the walk onto and off the road outweighs its price: the
//    straight chain wins. A road node's link to an old node is not discounted; the seconds a route and CostsFrom
//    report are the walk's, not the choice's; the heuristic on and off choose the same route
std::uint32_t RoadPriceSelftest(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("road) " + what);
    };
    constexpr std::uint32_t MAP = 0;
    constexpr std::uint32_t OFF_NODES = 81;  // O0 at x 0 to O80 at x 2000, 25 yd apart
    constexpr float OFF_STEP = 25.0f;
    constexpr std::uint32_t ROAD_NODES = 41;  // R0 at x 0 to R40 at x 2000, 50 yd apart
    constexpr float ROAD_STEP = 50.0f;
    constexpr std::uint32_t ROAD_ID = 1000;   // R's ids from here
    constexpr float ROAD_OFFSET = 120.0f;     // beyond DIRECT_YARDS and every end's nearest nodes
    constexpr std::uint32_t SHORT_GOAL = 16;  // O16 at x 400, the middle place R8 joins O
    constexpr float RUN = 7.0f;
    constexpr float ROAD_BOUND_SECONDS = 1800.0f;  // CostsFrom's

    TravelGraph graph;
    TravelGraphBuilder builder;
    for (std::uint32_t i = 0; i < OFF_NODES; ++i)
        builder.AddNode(i, "O" + std::to_string(i), MAP, OFF_STEP * static_cast<float>(i), 0.0f, 0.0f);
    for (std::uint32_t j = 0; j < ROAD_NODES; ++j)
        builder.AddNode(ROAD_ID + j, "R" + std::to_string(j), MAP, ROAD_STEP * static_cast<float>(j), ROAD_OFFSET, 0.0f,
                        -1, "road");
    auto const walk = [&builder](std::uint32_t a, std::uint32_t b, float yards)
    {
        for (auto const& [from, to] : {std::pair{a, b}, std::pair{b, a}})
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = from;
            row.toId = to;
            row.type = 1;
            row.distance = yards;
            builder.AddLink(row);
        }
    };
    for (std::uint32_t i = 0; i + 1 < OFF_NODES; ++i)
        walk(i, i + 1, OFF_STEP);
    for (std::uint32_t j = 0; j + 1 < ROAD_NODES; ++j)
        walk(ROAD_ID + j, ROAD_ID + j + 1, ROAD_STEP);
    for (std::uint32_t const i : {0u, SHORT_GOAL, OFF_NODES - 1})
        walk(i, ROAD_ID + i / 2, ROAD_OFFSET);
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(0, 1, 0, MAP, 0.0f, 0.0f, 0.0f);
    builder.Finish(graph, error);
    graph.Publish(0, 0);
    if (!error.empty() || !graph.IsReady())
    {
        check(false, "the road graph builds: " + error);
        return checks;
    }

    std::uint32_t roadLinks = 0;
    std::uint32_t joins = 0;
    bool priced = true;
    for (std::uint32_t node = 0; node < graph.NodeCount(); ++node)
    {
        for (TravelGraphLink const& link : graph.LinksOf(node))
        {
            bool const road = graph.GetNode(link.from).kind == TravelNodeKind::Road &&
                              graph.GetNode(link.to).kind == TravelNodeKind::Road;
            bool const join = !road && (graph.GetNode(link.from).kind == TravelNodeKind::Road ||
                                        graph.GetNode(link.to).kind == TravelNodeKind::Road);
            float const discount = TravelRoute::RoadDiscount(graph, link, RUN);
            roadLinks += road;
            joins += join;
            priced =
                priced &&
                std::fabs(discount - (road ? (1.0f - TravelRoute::ROAD_PRICE) * link.distance / RUN : 0.0f)) < 0.001f;
        }
    }
    check(roadLinks == 2 * (ROAD_NODES - 1) && joins == 6 && priced,
          "a road link is discounted by its walk's share, a road node's link to an old node and an old link not (" +
              std::to_string(roadLinks) + " road links, " + std::to_string(joins) + " joins)");

    auto const nodesOf = [&graph](TravelRoute::Result const& route)
    {
        std::vector<std::uint32_t> ids;
        for (TravelRoute::Leg const& leg : route.legs)
            for (std::uint32_t const node : leg.nodes)
                if (ids.empty() || ids.back() != graph.GetNode(node).id)
                    ids.push_back(graph.GetNode(node).id);
        return ids;
    };
    auto const onRoad = [](std::vector<std::uint32_t> const& ids)
    {
        return static_cast<std::uint32_t>(
            std::count_if(ids.begin(), ids.end(), [](std::uint32_t id) { return id >= ROAD_ID; }));
    };
    auto const legSeconds = [](TravelRoute::Result const& route)
    {
        float sum = 0.0f;
        for (TravelRoute::Leg const& leg : route.legs)
            sum += leg.seconds;
        return sum;
    };
    TravelRoute::Request request;
    request.snapshot.runSpeed = RUN;
    request.snapshot.swimSpeed = RUN;
    request.snapshot.position = {MAP, 0.0f, 0.0f, 0.0f};
    request.goal = {MAP, OFF_STEP * static_cast<float>(OFF_NODES - 1), 0.0f, 0.0f};
    TravelRoute::Params dijkstra;
    dijkstra.heuristic = false;

    // Long: the straight walk 2000 yd; the road 120 + 2000 + 120 yd, at ROAD_PRICE on its 2000 (1840 < 2000)
    float const longWalk = (2.0f * ROAD_OFFSET + ROAD_STEP * static_cast<float>(ROAD_NODES - 1)) / RUN;
    TravelRoute::Result const longTrip = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
    std::vector<std::uint32_t> const longNodes = nodesOf(longTrip);
    check(longTrip.ok && onRoad(longNodes) == ROAD_NODES,
          "a long trip whose road detour is under 1 / ROAD_PRICE of the straight walk takes the whole road (" +
              std::to_string(onRoad(longNodes)) + " of " + std::to_string(longNodes.size()) + " nodes on it)");
    check(longTrip.ok && std::fabs(longTrip.totalSeconds - longWalk) < 0.05f &&
              std::fabs(legSeconds(longTrip) - longWalk) < 0.05f,
          "the long trip reports its walk's seconds, not the choice's: total " + std::to_string(longTrip.totalSeconds) +
              " s, legs " + std::to_string(legSeconds(longTrip)) + " s, walk " + std::to_string(longWalk) + " s");
    TravelRoute::Result const longReference = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, dijkstra);
    check(longReference.ok && nodesOf(longReference) == longNodes &&
              std::fabs(longReference.totalSeconds - longTrip.totalSeconds) < 0.01f,
          "A* and Dijkstra choose the same road route");
    TravelRoute::NodeCosts const costs =
        TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, {}, ROAD_BOUND_SECONDS);
    float priceAtGoal = -1.0f;
    for (std::uint32_t node = 0; node < costs.seconds.size(); ++node)
        if (graph.GetNode(node).id == OFF_NODES - 1)
            priceAtGoal = costs.seconds[node];
    check(std::fabs(priceAtGoal - longWalk) < 0.05f,
          "CostsFrom prices the long trip's goal node at its walk's seconds: " + std::to_string(priceAtGoal) + " s");

    // Short: the straight walk 400 yd; the road 120 + 400 + 120 yd, at ROAD_PRICE on its 400 (560 > 400)
    request.goal = {MAP, OFF_STEP * static_cast<float>(SHORT_GOAL), 0.0f, 0.0f};
    TravelRoute::Result const shortTrip = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
    std::vector<std::uint32_t> const shortNodes = nodesOf(shortTrip);
    check(shortTrip.ok && onRoad(shortNodes) == 0 &&
              std::fabs(shortTrip.totalSeconds - OFF_STEP * static_cast<float>(SHORT_GOAL) / RUN) < 0.05f,
          "a short trip, where the walk onto and off the road outweighs its price, stays off the road (" +
              std::to_string(onRoad(shortNodes)) + " road nodes, " + std::to_string(shortTrip.totalSeconds) + " s)");
    TravelRoute::Result const shortReference = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, dijkstra);
    check(shortReference.ok && nodesOf(shortReference) == shortNodes, "A* and Dijkstra choose the same short route");
    return checks;
}

// water) The water's price (pathing-supervised PS.13), on one map: S - A, over a river to B, on to G, and off G an
//    islet I that only a swim reaches. A and B are joined by a ford of 100 yd with 30 swum (220 yd at the price of 5,
//    16 s) and by a dry way round, in some cases by a ride too. R1 and R2 are road nodes joined by a link that swims
std::uint32_t WaterPriceSelftest(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("water) " + what);
    };
    enum : std::uint32_t
    {
        S,
        A,
        B,
        G,
        D,
        I,
        R1,
        R2
    };
    constexpr float RUN = 7.0f;
    constexpr float SWIM = 4.72f;
    constexpr float FORD_SECONDS = 70.0f / RUN + 30.0f / SWIM;
    constexpr float ENDS_SECONDS = 200.0f / RUN;  // S - A and B - G
    constexpr std::uint32_t TRIGGER = 2;          // TravelLinkType::Portal
    constexpr std::uint32_t CLICKED = 6;          // TravelLinkType::StaticPortal
    auto const build = [&](TravelGraph& graph, float roundYards, std::uint32_t rideType = 0, float rideSeconds = 0.0f)
    {
        std::array<TravelRoute::Point, 8> const at{{{0, 0.0f, 0.0f, 0.0f},
                                                    {0, 100.0f, 0.0f, 0.0f},
                                                    {0, 200.0f, 0.0f, 0.0f},
                                                    {0, 300.0f, 0.0f, 0.0f},
                                                    {0, 150.0f, 40.0f, 0.0f},
                                                    {0, 500.0f, 0.0f, 0.0f},
                                                    {0, 0.0f, 3000.0f, 0.0f},
                                                    {0, 100.0f, 3000.0f, 0.0f}}};
        TravelGraphBuilder builder;
        for (std::uint32_t node = S; node <= R2; ++node)
            builder.AddNode(node, "n" + std::to_string(node), 0, at[node].x, at[node].y, at[node].z, -1,
                            node >= R1 ? "road" : "");
        auto const link = [&builder](std::uint32_t from, std::uint32_t to, float yards, float swum,
                                     std::uint32_t type = 1, float seconds = 0.0f)
        {
            for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
            {
                TravelGraphBuilder::LinkRow row;
                row.fromId = a;
                row.toId = b;
                row.type = type;
                row.object = type == 1 ? 0 : 1;
                row.distance = yards;
                row.swim = swum;
                row.extraCost = seconds;
                builder.AddLink(row);
            }
        };
        link(S, A, 100.0f, 0.0f);
        link(A, B, 100.0f, 30.0f);
        link(B, G, 100.0f, 0.0f);
        link(A, D, roundYards / 2.0f, 0.0f);
        link(D, B, roundYards / 2.0f, 0.0f);
        link(G, I, 200.0f, 200.0f);
        link(R1, R2, 100.0f, 40.0f);
        if (rideType)
            link(A, B, 0.1f, 0.0f, rideType, rideSeconds);
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(S, A, 0, 0, 0.0f, 0.0f, 0.0f);
        builder.Finish(graph, error);
        graph.Publish(0, 0);
        check(error.empty() && graph.IsReady(), "the river's graph builds: " + error);
    };
    TravelRoute::Request request;
    request.snapshot.runSpeed = RUN;
    request.snapshot.swimSpeed = SWIM;
    request.snapshot.position = {0, 0.0f, 0.0f, 0.0f};
    request.goal = {0, 300.0f, 0.0f, 0.0f};
    TravelRoute::Params const priced;
    TravelRoute::Params dijkstra;
    dijkstra.heuristic = false;
    TravelRoute::Params timed;
    timed.waterPrice = 0.0f;
    // The route's seconds are `between` and the two ends' walks, with the heuristic and without
    auto const takes = [&](TravelGraph const& graph, TravelRoute::Params const& params, float between, bool rides,
                           std::string const& what)
    {
        TravelRoute::Result const route = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, params);
        bool const rode = std::any_of(route.legs.begin(), route.legs.end(), [](TravelRoute::Leg const& leg)
                                      { return leg.type != TravelRoute::LegType::Walk; });
        check(route.ok && std::fabs(route.totalSeconds - (ENDS_SECONDS + between)) < 0.05f && rode == rides,
              what + ": " + std::to_string(route.totalSeconds) + " s, not " + std::to_string(ENDS_SECONDS + between) +
                  (rode ? ", rides" : ", walks"));
    };

    TravelGraph shortRound;
    build(shortRound, 210.0f);
    takes(shortRound, priced, 210.0f / RUN, false, "a dry way of 210 yd is walked before a ford of 220 at the price");
    takes(shortRound, dijkstra, 210.0f / RUN, false, "the same without the heuristic");
    takes(shortRound, timed, FORD_SECONDS, false, "without the price the quicker ford is swum");
    TravelGraph longRound;
    build(longRound, 230.0f);
    takes(longRound, priced, FORD_SECONDS, false, "a ford of 220 yd at the price is swum before 230 dry, at its time");
    takes(longRound, dijkstra, FORD_SECONDS, false, "the same without the heuristic");

    // A ride quicker than the dry way (30 s) and slower than the ford (16 s) is not taken; one quicker than the ford is
    TravelGraph slowRide;
    build(slowRide, 210.0f, CLICKED, 20.0f);
    takes(slowRide, priced, 210.0f / RUN, false, "no ride wins by the water's price alone");
    TravelGraph quickRide;
    build(quickRide, 210.0f, CLICKED, 10.0f);
    takes(quickRide, priced, 10.0f, true, "a ride quicker than the ford is taken");
    TravelGraph trigger;
    build(trigger, 210.0f, TRIGGER, 20.0f);
    takes(trigger, priced, 20.0f, true, "an area trigger is walked through as a dry way");

    // What the trip's log row says of a found route: its yards on foot and the swum ones, a ride's not among them
    auto const walks = [&](TravelGraph const& graph, float yards, float swum, std::string const& what)
    {
        TravelRoute::Result const route = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, priced);
        TravelRoute::FootYards const foot = TravelRoute::FootYardsOf(graph, route.legs);
        check(std::fabs(foot.yards - yards) < 0.01f && std::fabs(foot.swum - swum) < 0.01f,
              what + ": " + std::to_string(foot.yards) + " yd on foot, " + std::to_string(foot.swum) + " swum");
    };
    walks(shortRound, 410.0f, 0.0f, "the dry way round");
    walks(longRound, 300.0f, 30.0f, "over the ford");
    walks(quickRide, 200.0f, 0.0f, "by the ride");
    request.snapshot.position.y = -30.0f;
    walks(longRound, std::hypot(300.0f, 30.0f), 0.0f, "from beside S, straight to the goal's node");
    request.snapshot.position.y = 0.0f;
    check(TravelRoute::FootYardsOf(shortRound, {}).yards == 0.0f, "no route has no yards");

    // The islet: its swim is the only way. Without a goal its choice (S - G and 1000 yd) lies beyond a bound of 150 s,
    // its seconds do not
    TravelRoute::NodeCosts const near =
        TravelRoute::CostsFrom(shortRound, request, TravelRoute::StuckEdges{}, priced, 150.0f);
    TravelRoute::NodeCosts const far =
        TravelRoute::CostsFrom(shortRound, request, TravelRoute::StuckEdges{}, priced, 1800.0f);
    std::uint32_t const islet = shortRound.IndexOfId(I);
    float const toG = ENDS_SECONDS + 210.0f / RUN;
    request.goal = {0, 500.0f, 0.0f, 0.0f};
    takes(shortRound, priced, 210.0f / RUN + 200.0f / SWIM, false, "an islet that only a swim reaches");
    check(std::fabs(far.seconds[shortRound.IndexOfId(G)] - toG) < 0.05f &&
              std::fabs(far.seconds[islet] - (toG + 200.0f / SWIM)) < 0.05f &&
              near.seconds[islet] == TravelRoute::UNREACHED && near.seconds[shortRound.IndexOfId(G)] == far.seconds[G],
          "without a goal: G " + std::to_string(far.seconds[shortRound.IndexOfId(G)]) + " s, the islet " +
              std::to_string(far.seconds[islet]) + " s, within 150 s " + std::to_string(near.seconds[islet]));

    // The two prices of one link: a road's discount leaves its swum yards out; a swim is never cheaper than its time
    for (TravelGraphLink const& link : shortRound.LinksOf(shortRound.IndexOfId(R1)))
    {
        float const discount = TravelRoute::RoadDiscount(shortRound, link, RUN);
        float const surcharge = TravelRoute::WaterSurcharge(link, RUN, SWIM, TravelRoute::WATER_PRICE);
        check(std::fabs(discount - (1.0f - TravelRoute::ROAD_PRICE) * 60.0f / RUN) < 0.001f &&
                  std::fabs(TravelRoute::WalkSeconds(link, RUN, SWIM) - discount + surcharge -
                            (TravelRoute::ROAD_PRICE * 60.0f + TravelRoute::WATER_PRICE * 40.0f) / RUN) < 0.001f &&
                  TravelRoute::WaterSurcharge(link, SWIM * TravelRoute::WATER_PRICE * 2.0f, SWIM,
                                              TravelRoute::WATER_PRICE) == 0.0f,
              "a road that swims: discount " + std::to_string(discount) + " s, surcharge " + std::to_string(surcharge));
    }
    return checks;
}

// Whether a node's seconds without a goal differ from its trip's for the water's price alone (CostsFrom's note): the
// one search to it with every ride has those seconds and takes a ride the quickest route does not
bool RidesForWater(TravelGraph const& graph, TravelRoute::Request const& trip, TravelRoute::Params const& params,
                   float seconds)
{
    auto const search = [&](float waterPrice, TravelRoute::WayTaken& taken)
    {
        TravelRoute::Params with = params;
        with.waterPrice = waterPrice;
        return TravelRoute::GraphSearch(graph, trip, TravelRoute::StuckEdges{}, with, TravelRoute::FlyClosures{}, true,
                                        nullptr, nullptr, &taken);
    };
    TravelRoute::WayTaken priced;
    TravelRoute::WayTaken quickest;
    TravelRoute::Result const route = search(params.waterPrice, priced);
    search(0.0f, quickest);
    return route.ok && std::fabs(route.totalSeconds - seconds) <= 0.001f * seconds &&
           std::any_of(
               priced.rides.begin(), priced.rides.end(), [&quickest](TravelRoute::Ride const& ride)
               { return std::find(quickest.rides.begin(), quickest.rides.end(), ride) == quickest.rides.end(); });
}

// q) The search without a goal (TravelRoute::CostsFrom, questing QS20) held against the trip's search, node by node,
//    on hand-made graphs and on the shipped graph from COSTS_STARTS starts of a logged seed:
//    q1) a bot that does not fly: every node it prices that is no wait stop and lies beyond DIRECT_YARDS of the start
//        and of the bind point has Search's seconds to that node's point (heuristic off); from a start the retry
//        served a trip's goal joins the nodes beside its own too: with its goal joined at the node alone Search has the
//        node's seconds, and with all of them never a dearer choice, though it may take more seconds (water and roads
//        count by their prices); the bounded search is the whole one cut at the bound; the nodes it does not price are
//        counted by cause. Of two nodes at one point a trip ends at the first: Search is held to that node's seconds,
//        and the line prints how far the other's own lie from them
//    q2) a bot that may fly (no flight maps, a purse no fare exhausts) from starts on Outland and Northrend: never
//        below Search from a start the retry did not serve; the two prices' ratio is a reading
//    q3) the time of one CostsFrom beside COSTS_TIMED_TRIPS Search calls, a reading
//    On the shipped graph 30 min price most of the world's nodes: every node of every start is 1.9 million searches,
//    eight minutes on four threads. The argument `full` holds them all; without it a start holds every
//    COSTS_EVERY-th node, each start other ones (PA166b: 128, the run takes under a minute, a start's every 16th
//    node took 4 of its 4.3 minutes). The hand-made graphs are always held whole
constexpr float COSTS_BOUND_SECONDS = 1800.0f;  // the quest route's horizon, 30 min
constexpr std::uint32_t COSTS_SEED = 20261129u;
constexpr std::uint32_t COSTS_STARTS = 100;
constexpr std::uint32_t COSTS_THREADS = 4;
constexpr std::uint32_t COSTS_EVERY = 128;  // PA166b: was 16, which took 4 of the run's 4.3 minutes
constexpr std::uint32_t COSTS_TIMED_TRIPS = 24;

struct CostsTally
{
    std::uint64_t compared{0};    // priced nodes held against Search
    std::uint64_t waitStops{0};   // left out: no trip ends at a stop with a wait point
    std::uint64_t near{0};        // left out: within DIRECT_YARDS of the start or the bind point
    std::uint64_t twins{0};       // compared by the node a trip to their point ends at: another one at that point
    std::uint64_t twinsApart{0};  // of them: priced apart from that node, so not at Search's seconds
    std::string firstApart;
    // Every priced node of a start at another node's point, compared or not: its price less that node's
    std::uint64_t twinNodes{0};
    std::uint64_t twinsOverSecond{0};  // more than a second apart
    std::uint64_t twinsAlone{0};       // priced where the node a trip ends at has no price
    float twinAbove{0.0f};             // the largest gap above the trip's node
    float twinBelow{0.0f};             // and below it
    std::string largestApart;
    std::uint64_t beyond{0};         // not priced: beyond the bound
    std::uint64_t noRoute{0};        // not priced: Search has no route either
    std::uint64_t retryAlone{0};     // not priced: Search's retry at the goal's side reaches the point
    std::uint32_t retriedStarts{0};  // starts CostsFrom's own retry served
    // Logic cost LG18: the whole searches asked for some nodes (NodeCosts::wanted) that ended before the whole one,
    // and the nodes they left unsettled (NOT_SEARCHED)
    std::uint64_t wantedCut{0};
    std::uint64_t unsettled{0};
    std::uint64_t ridesForWater{0};  // priced over a ride that a trip takes no part of (RidesForWater)
    std::uint64_t waterBeyond{0};    // not priced: its seconds are within the bound, its choice with its swims is not
    std::uint64_t waterApart{0};     // of them: the search to the node takes other seconds, so its way is unknown
    std::uint64_t slowForWater{0};   // q2: priced below its trip, which takes no ride for the water alone
    std::uint64_t slowBeside{0};   // q1, from a retried start: its trip ends by a node beside it, for a cheaper choice
    std::uint64_t searchBelow{0};  // from those: nodes Search reaches cheaper
    std::uint64_t searchAbove{0};  // q2, from those: nodes a flyer's Search reaches dearer
    std::string firstAbove;
    std::uint64_t onlySearch{0};   // q2: nodes of the start's map only Search reaches within the bound
    std::vector<float> ratios;     // q2: CostsFrom / Search
    std::vector<float> ownRatios;  // q2: those of the start's map
    // A broken rule: its nodes and the first of them
    std::map<std::string, std::pair<std::uint64_t, std::string>> broken;

    void Break(std::string const& rule, std::string const& what)
    {
        std::pair<std::uint64_t, std::string>& entry = broken[rule];
        if (!entry.first)
            entry.second = what;
        ++entry.first;
    }

    std::uint64_t Broken(std::string const& rule) const
    {
        auto const found = broken.find(rule);
        return found == broken.end() ? 0 : found->second.first;
    }

    void Twin(float own, float trips, std::string const& what)
    {
        ++twinNodes;
        if (trips == TravelRoute::UNREACHED)
        {
            ++twinsAlone;
            return;
        }
        float const gap = own - trips;
        twinsOverSecond += std::fabs(gap) > 1.0f ? 1 : 0;
        if (std::fabs(gap) > std::max(twinAbove, twinBelow))
            largestApart = what;
        twinAbove = std::max(twinAbove, gap);
        twinBelow = std::max(twinBelow, -gap);
    }

    void Add(CostsTally const& other)
    {
        compared += other.compared;
        waitStops += other.waitStops;
        near += other.near;
        twins += other.twins;
        if (!twinsApart)
            firstApart = other.firstApart;
        twinsApart += other.twinsApart;
        twinNodes += other.twinNodes;
        twinsOverSecond += other.twinsOverSecond;
        twinsAlone += other.twinsAlone;
        if (std::max(other.twinAbove, other.twinBelow) > std::max(twinAbove, twinBelow))
            largestApart = other.largestApart;
        twinAbove = std::max(twinAbove, other.twinAbove);
        twinBelow = std::max(twinBelow, other.twinBelow);
        beyond += other.beyond;
        noRoute += other.noRoute;
        retryAlone += other.retryAlone;
        retriedStarts += other.retriedStarts;
        wantedCut += other.wantedCut;
        unsettled += other.unsettled;
        ridesForWater += other.ridesForWater;
        waterBeyond += other.waterBeyond;
        waterApart += other.waterApart;
        slowForWater += other.slowForWater;
        slowBeside += other.slowBeside;
        searchBelow += other.searchBelow;
        if (!searchAbove)
            firstAbove = other.firstAbove;
        searchAbove += other.searchAbove;
        onlySearch += other.onlySearch;
        ratios.insert(ratios.end(), other.ratios.begin(), other.ratios.end());
        ownRatios.insert(ownRatios.end(), other.ownRatios.begin(), other.ownRatios.end());
        for (auto const& [rule, entry] : other.broken)
        {
            std::pair<std::uint64_t, std::string>& mine = broken[rule];
            if (!mine.first)
                mine.second = entry.second;
            mine.first += entry.first;
        }
    }
};

// What the choice counted for a found route: its seconds, its links' swims at the water's price and its roads' dry
// yards at theirs (WaterSurcharge, RoadDiscount)
float ChoiceSeconds(TravelGraph const& graph, TravelRoute::Snapshot const& bot, TravelRoute::Params const& params,
                    TravelRoute::Result const& route)
{
    float const runSpeed = std::max(bot.runSpeed, 1.0f);
    float const swimSpeed = std::max(bot.swimSpeed, 1.0f);
    float choice = route.totalSeconds;
    for (TravelRoute::Leg const& leg : route.legs)
        for (std::size_t i = 1; leg.type == TravelRoute::LegType::Walk && i < leg.nodes.size(); ++i)
            for (TravelGraphLink const& link : graph.LinksOf(leg.nodes[i - 1]))
                if (link.to == leg.nodes[i] && link.type == TravelLinkType::Walk)
                {
                    choice += TravelRoute::WaterSurcharge(link, runSpeed, swimSpeed, params.waterPrice) -
                              TravelRoute::RoadDiscount(graph, link, runSpeed);
                    break;
                }
    return choice;
}

// The node a trip to a node's own point ends at (GraphSearch's goal join with no walk or place refused): the nearest
// that is no wait stop, another node than the asked one where two stand at one point
std::uint32_t TripNodeAt(TravelGraph const& graph, TravelRoute::Point const& point)
{
    for (std::uint32_t const node : graph.NearestNodes(point.mapId, point.x, point.y, point.z, TravelRoute::JOIN_SCAN))
        if (!graph.GetNode(node).waitStop)
            return node;
    return TravelGraph::NO_NODE;
}

std::string CostsLine(std::string const& label, TravelGraphNode const& node, float costs, float search)
{
    return label + ", node " + std::to_string(node.id) + ": CostsFrom " + std::to_string(costs) + " s, Search " +
           std::to_string(search) + " s";
}

// q1) for one start: of its nodes every one, or one of `every` from `phase` on. The request refuses links only
// (TripNodeAt)
void HoldWalker(TravelGraph const& graph, TravelRoute::Request const& request, std::string const& label,
                CostsTally& tally, std::uint32_t every = 1, std::uint32_t phase = 0)
{
    TravelRoute::Params dijkstra;
    dijkstra.heuristic = false;
    TravelRoute::Params quickest = dijkstra;
    quickest.waterPrice = 0.0f;
    TravelRoute::Snapshot const& bot = request.snapshot;
    TravelRoute::NodeCosts const costs =
        TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, dijkstra, COSTS_BOUND_SECONDS);
    TravelRoute::NodeCosts const whole =
        TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, dijkstra, TravelRoute::UNREACHED);
    std::uint32_t const nodeCount = static_cast<std::uint32_t>(graph.NodeCount());
    if (costs.seconds.size() != nodeCount || whole.seconds.size() != nodeCount || costs.retried != whole.retried)
    {
        tally.Break("cut", label + ": the bounded search and the whole one differ in their nodes or their retry");
        return;
    }
    tally.retriedStarts += costs.retried ? 1 : 0;
    // Logic cost LG18: the whole search asked for every third node, and for the last node alone, ends once they are
    // settled: their seconds and the retry are the whole search's, every other node is the same or NOT_SEARCHED
    std::vector<std::uint32_t> thirds;
    for (std::uint32_t node = phase % 3; node < nodeCount; node += 3)
        thirds.push_back(node);
    std::vector<std::uint32_t> const last{nodeCount ? nodeCount - 1 : 0};
    std::array<std::vector<std::uint32_t> const*, 2> const wantedSets{&thirds, &last};
    for (std::vector<std::uint32_t> const* wanted : wantedSets)
    {
        TravelRoute::NodeCosts const cut = TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, dijkstra,
                                                                  TravelRoute::UNREACHED, *wanted);
        if (cut.seconds.size() != nodeCount || cut.retried != whole.retried || cut.expandedNodes > whole.expandedNodes)
        {
            tally.Break("wanted", label + ": asked for " + std::to_string(wanted->size()) +
                                      " nodes, the search differs from the whole one in its nodes, retry or end");
            continue;
        }
        tally.wantedCut += cut.cut ? 1 : 0;
        std::vector<bool> asked(nodeCount, false);
        for (std::uint32_t const node : *wanted)
            asked[node] = true;
        for (std::uint32_t node = 0; node < nodeCount; ++node)
        {
            bool const unsettled = cut.seconds[node] == TravelRoute::NOT_SEARCHED;
            tally.unsettled += unsettled ? 1 : 0;
            if (cut.seconds[node] != whole.seconds[node] && (asked[node] || !unsettled))
                tally.Break("wanted", label + ", node " + std::to_string(graph.GetNode(node).id) + " (" +
                                          (asked[node] ? "asked" : "not asked") +
                                          "): " + std::to_string(cut.seconds[node]) + " s, the whole search " +
                                          std::to_string(whole.seconds[node]) + " s");
        }
    }
    auto const near = [](TravelRoute::Point const& a, TravelRoute::Point const& b)
    { return a.mapId == b.mapId && TravelRoute::Distance(a, b) <= TravelRoute::DIRECT_YARDS; };
    for (std::uint32_t node = 0; node < nodeCount; ++node)
    {
        TravelGraphNode const& at = graph.GetNode(node);
        TravelRoute::Point const point{at.mapId, at.x, at.y, at.z};
        float const priced = costs.seconds[node];
        float const unbound = whole.seconds[node];
        if (priced == TravelRoute::UNREACHED && unbound <= COSTS_BOUND_SECONDS)
        {
            ++tally.waterBeyond;
            // The same search with the node as its goal: its way is the node's where it takes the node's seconds
            TravelRoute::Request toNode = request;
            toNode.goal = point;
            TravelRoute::Result const way = TravelRoute::GraphSearch(graph, toNode, TravelRoute::StuckEdges{}, dijkstra,
                                                                     TravelRoute::FlyClosures{});
            float const choice = ChoiceSeconds(graph, bot, dijkstra, way);
            if (!way.ok || std::fabs(way.totalSeconds - unbound) > 0.01f)
                ++tally.waterApart;
            else if (choice <= COSTS_BOUND_SECONDS)
                tally.Break("water", label + ", node " + std::to_string(at.id) + ": no price, though its choice of " +
                                         std::to_string(choice) + " s lies within the bound");
        }
        else if (priced != (unbound <= COSTS_BOUND_SECONDS ? unbound : TravelRoute::UNREACHED))
            tally.Break("cut", label + ", node " + std::to_string(at.id) + ": " + std::to_string(priced) +
                                   " s within the bound, " + std::to_string(unbound) + " s without one");
        std::uint32_t const joined = at.waitStop ? node : TripNodeAt(graph, point);
        if (joined != node && priced != TravelRoute::UNREACHED && !costs.retried)
            tally.Twin(priced, whole.seconds[joined],
                       label + ", node " + std::to_string(at.id) + " at " + std::to_string(priced) + " s, node " +
                           std::to_string(graph.GetNode(joined).id) + " at " + std::to_string(whole.seconds[joined]) +
                           " s");
        if ((node + phase) % every)
            continue;
        if (at.waitStop)
        {
            ++tally.waitStops;
            continue;
        }
        if (near(point, bot.position) || (bot.hasHearthstone && near(point, bot.hearth)))
        {
            ++tally.near;
            continue;
        }
        if (priced == TravelRoute::UNREACHED && unbound != TravelRoute::UNREACHED)
        {
            ++tally.beyond;
            continue;
        }
        TravelRoute::Request trip = request;
        trip.goal = point;
        TravelRoute::Result const route = TravelRoute::Search(graph, trip, TravelRoute::StuckEdges{}, dijkstra);
        if (priced == TravelRoute::UNREACHED)
        {
            ++(route.ok ? tally.retryAlone : tally.noRoute);
            continue;
        }
        ++tally.compared;
        float const search = route.ok ? route.totalSeconds : TravelRoute::UNREACHED;
        if (costs.retried)
        {
            TravelRoute::Request alone = trip;
            alone.goalEnd = {true, {{node, 0.0f}}};
            TravelRoute::Result const own = TravelRoute::Search(graph, alone, TravelRoute::StuckEdges{}, dijkstra);
            float const ownSeconds = own.ok ? own.totalSeconds : TravelRoute::UNREACHED;
            if (std::fabs(ownSeconds - priced) > 0.01f)
            {
                if (RidesForWater(graph, alone, dijkstra, priced))
                    ++tally.ridesForWater;
                else
                    tally.Break("differs", CostsLine(label + ", joined alone", at, priced, ownSeconds));
            }
            auto const choice = [&](TravelRoute::Request const& asked)
            {
                return ChoiceSeconds(graph, bot, quickest,
                                     TravelRoute::Search(graph, asked, TravelRoute::StuckEdges{}, quickest));
            };
            if (search > priced)
            {
                if (route.ok && choice(trip) <= choice(alone) + 0.01f)
                    ++tally.slowBeside;
                else
                    tally.Break("above", CostsLine(label, at, priced, search));
            }
            else if (search < priced)
                ++tally.searchBelow;
            continue;
        }
        tally.twins += joined != node ? 1 : 0;
        if (priced != whole.seconds[joined] && !tally.twinsApart++)
            tally.firstApart = label + ", node " + std::to_string(at.id) + " at " + std::to_string(priced) +
                               " s stands at node " + std::to_string(graph.GetNode(joined).id) +
                               "'s point, where a trip ends at " + std::to_string(whole.seconds[joined]) + " s";
        if (search != whole.seconds[joined] && RidesForWater(graph, trip, dijkstra, whole.seconds[joined]))
            ++tally.ridesForWater;
        else if (search != whole.seconds[joined])
            tally.Break("differs", CostsLine(label, at, whole.seconds[joined], search));
    }
}

// q2) for one start; the float slack is selftest f)'s between A* and Dijkstra. With the water's price a trip may take
// more seconds than its node has here: it takes no ride for the water alone (TripSearch). What the trip counts without
// the price is then still no more than the node's seconds
void HoldFlyer(TravelGraph const& graph, TravelRoute::Request const& request, std::string const& label,
               CostsTally& tally, float waterPrice, std::uint32_t every = 1, std::uint32_t phase = 0)
{
    TravelRoute::Params production;
    production.waterPrice = waterPrice;
    TravelRoute::Params quickest;
    quickest.waterPrice = 0.0f;
    TravelRoute::NodeCosts const costs =
        TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, production, COSTS_BOUND_SECONDS);
    std::uint32_t const nodeCount = static_cast<std::uint32_t>(graph.NodeCount());
    if (costs.seconds.size() != nodeCount)
    {
        tally.Break("below", label + ": no seconds per node");
        return;
    }
    tally.retriedStarts += costs.retried ? 1 : 0;
    for (std::uint32_t node = 0; node < nodeCount; ++node)
    {
        TravelGraphNode const& at = graph.GetNode(node);
        if ((node + phase) % every)
            continue;
        if (at.waitStop)
        {
            ++tally.waitStops;
            continue;
        }
        TravelRoute::Point const point{at.mapId, at.x, at.y, at.z};
        std::uint32_t const joined = TripNodeAt(graph, point);
        float const priced = costs.seconds[joined];
        if (priced == TravelRoute::UNREACHED && at.mapId != request.snapshot.position.mapId)
            continue;
        TravelRoute::Request trip = request;
        trip.goal = point;
        TravelRoute::Result const route = TravelRoute::Search(graph, trip, TravelRoute::StuckEdges{}, production);
        float const search = route.ok ? route.totalSeconds : TravelRoute::UNREACHED;
        if (priced == TravelRoute::UNREACHED)
        {
            tally.onlySearch += search <= COSTS_BOUND_SECONDS ? 1 : 0;
            continue;
        }
        ++tally.compared;
        tally.twins += joined != node ? 1 : 0;
        if (float const most = priced + 0.001f * priced + 0.05f; most < search)
        {
            if (waterPrice > 0.0f && route.ok &&
                ChoiceSeconds(graph, trip.snapshot, quickest,
                              TravelRoute::Search(graph, trip, TravelRoute::StuckEdges{}, quickest)) <= most)
                ++tally.slowForWater;
            else if (!costs.retried)
                tally.Break("below", CostsLine(label, at, priced, search));
            else if (!tally.searchAbove++)
                tally.firstAbove = CostsLine(label, at, priced, search);
            continue;
        }
        if (search >= 1.0f)
        {
            tally.ratios.push_back(priced / search);
            if (at.mapId == request.snapshot.position.mapId)
                tally.ownRatios.push_back(priced / search);
        }
    }
}

template <class Task>
void InCostsThreads(std::uint32_t count, Task const& task)
{
    std::atomic<std::uint32_t> next{0};
    std::vector<std::thread> threads;
    for (std::uint32_t thread = 0; thread < COSTS_THREADS; ++thread)
        threads.emplace_back(
            [&next, &task, count]
            {
                for (std::uint32_t i = next.fetch_add(1); i < count; i = next.fetch_add(1))
                    task(i);
            });
    for (std::thread& thread : threads)
        thread.join();
}

// w)'s crossing with both wait points: A - W1 = S1 ~ ship ~ S2 = W2 - B, and W3 a second wait point at S1
enum : std::uint32_t
{
    CW_A,
    CW_W1,
    CW_S1,
    CW_S2,
    CW_W2,
    CW_B,
    CW_W3
};

std::string BuildCostsWaits(TravelGraph& graph)
{
    constexpr std::uint32_t SHIP = 20808;
    TravelGraphBuilder builder;
    builder.AddNode(CW_A, "A", 0, 0.0f, 0.0f, 0.0f);
    builder.AddNode(CW_W1, "W1dock", 0, 60.0f, 0.0f, 0.0f);
    builder.AddNode(CW_S1, "S1", 0, 80.0f, 0.0f, 0.0f);
    builder.AddNode(CW_S2, "S2", 1, 0.0f, 0.0f, 0.0f);
    builder.AddNode(CW_W2, "W2dock", 1, 20.0f, 0.0f, 0.0f);
    builder.AddNode(CW_B, "B", 1, 80.0f, 0.0f, 0.0f);
    builder.AddNode(CW_W3, "W3dock", 0, 90.0f, 0.0f, 200.0f);
    for (std::uint32_t stop = 0; stop < 2; ++stop)
        for (std::uint32_t direction = 0; direction < 2; ++direction)
        {
            TravelGraphBuilder::CrossingRow row;
            row.entry = SHIP;
            row.stop = stop;
            row.mapId = stop;
            row.x = stop ? 0.0f : 80.0f;
            row.direction = direction;
            builder.AddCrossing(row);
        }
    auto const link =
        [&builder](std::uint32_t from, std::uint32_t to, std::uint32_t type, std::uint32_t object, float distance)
    {
        for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = a;
            row.toId = b;
            row.type = type;
            row.object = object;
            row.distance = distance;
            row.extraCost = type == 3 && object ? 0.0033f : 0.0f;
            row.periodMs = type == 3 && object ? 240000 : 0;
            row.rideSeconds = type == 3 && object ? 90.0f : 0.0f;
            builder.AddLink(row);
        }
    };
    link(CW_A, CW_W1, 1, 0, 60.0f);
    link(CW_W2, CW_B, 1, 0, 60.0f);
    link(CW_S1, CW_S2, 3, SHIP, 0.1f);
    link(CW_W1, CW_S1, 3, 0, 20.0f);
    link(CW_S1, CW_W3, 3, 0, 30.0f);
    link(CW_S2, CW_W2, 3, 0, 20.0f);
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(CW_A, CW_W1, 0, 0, 0.0f, 0.0f, 0.0f);
    builder.Finish(graph, error);
    graph.Publish(0, 0);
    return error;
}

// x)'s coast and island on Northrend, joined by an air link and a long walk, and z)'s dead node far off them: T that
// no link leaves, N beside it with a link to Z
enum : std::uint32_t
{
    CA_A = 0,
    CA_B = 4,
    CA_I = 5,
    CA_J = 9,
    CA_T,
    CA_N,
    CA_Z
};

std::string BuildCostsAir(TravelGraph& graph)
{
    constexpr std::uint32_t MAP = TravelRoute::FLY_MAP_NORTHREND;
    std::vector<TravelRoute::Point> at;
    for (std::uint32_t node = 0; node <= CA_B; ++node)
        at.push_back({MAP, 100.0f * static_cast<float>(node), 0.0f, 100.0f});
    for (std::uint32_t node = 0; node <= CA_B; ++node)
        at.push_back({MAP, 400.0f + 60.0f * static_cast<float>(node), 700.0f, 300.0f});
    at.push_back({MAP, 3000.0f, 0.0f, 100.0f});
    at.push_back({MAP, 3000.0f, 15.0f, 100.0f});
    at.push_back({MAP, 3500.0f, 0.0f, 100.0f});
    TravelGraphBuilder builder;
    for (std::uint32_t node = CA_A; node <= CA_Z; ++node)
        builder.AddNode(node, "n" + std::to_string(node), MAP, at[node].x, at[node].y, at[node].z);
    auto const link =
        [&builder, &at](std::uint32_t from, std::uint32_t to, std::uint32_t type, float distance, bool back = true)
    {
        for (auto const& [a, b] : {std::pair{from, to}, std::pair{to, from}})
        {
            if (a == to && !back)
                continue;
            TravelGraphBuilder::LinkRow row;
            row.fromId = a;
            row.toId = b;
            row.type = type;
            row.distance = distance > 0.0f ? distance : TravelRoute::Distance(at[a], at[b]);
            builder.AddLink(row);
        }
    };
    for (std::uint32_t node = 0; node < CA_B; ++node)
    {
        link(CA_A + node, CA_A + node + 1, 1, 0.0f);
        link(CA_I + node, CA_I + node + 1, 1, 0.0f);
    }
    link(CA_B, CA_I, 7, 0.0f);
    link(CA_A, CA_J, 1, 6000.0f);
    link(CA_N, CA_T, 1, 15.0f, false);
    link(CA_N, CA_Z, 1, 400.0f);
    std::string error;
    builder.EndLinks(error);
    builder.AddPoint(CA_A, CA_A + 1, 0, MAP, 0.0f, 0.0f, 100.0f);
    builder.Finish(graph, error);
    graph.Publish(0, 0);
    return error;
}

// pb) The stone is no way round deadly ground (PB54, SearchWithoutRoundabout). Map 0: the start S, the goal G 400 yd
//    east over a deadly link of 200 yd, a safe way of 4200 yd round it, a bind point on map 1 with a portal back to G
std::uint32_t RoundaboutSelftest(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("pb) " + what);
        return ok;
    };
    enum : std::uint32_t
    {
        S = 1,
        A,
        B,
        G,
        H,
        H2,
        P,
        W,
        C,
        Q,
        I
    };
    using TravelRoute::LegType;
    using TravelRoute::Point;
    std::vector<Point> const at{{0, 0, 0, 0},     {0, 0, 0, 0},     {0, 100, 0, 0},   {0, 300, 0, 0},
                                {0, 400, 0, 0},   {1, 0, 0, 0},     {1, 0, 60, 0},    {0, 400, 60, 0},
                                {0, 400, -60, 0}, {0, 200, 300, 0}, {0, 3000, 50, 0}, {0, 3000, 0, 0}};
    auto const link = [](TravelGraphBuilder& builder, std::uint32_t from, std::uint32_t to, std::uint32_t type,
                         float distance, float cost = 0.0f)
    {
        TravelGraphBuilder::LinkRow row;
        row.fromId = from;
        row.toId = to;
        row.type = type;
        row.distance = distance;
        row.extraCost = cost;
        builder.AddLink(row);
    };
    auto const walk = [&link](TravelGraphBuilder& builder, std::uint32_t a, std::uint32_t b, float distance)
    {
        link(builder, a, b, 1, distance);
        link(builder, b, a, 1, distance);
    };
    auto const finish = [](TravelGraphBuilder& builder, TravelGraph& graph, std::uint32_t from, std::uint32_t to)
    {
        std::string error;
        builder.EndLinks(error);
        builder.AddPoint(from, to, 0, 0, 0.0f, 0.0f, 0.0f);  // a graph needs a path row
        builder.Finish(graph, error);
        graph.Publish(0, 0);
        return error;
    };
    auto const build = [&](TravelGraph& graph, bool shortWay, bool safeWay)
    {
        TravelGraphBuilder builder;
        for (std::uint32_t node = S; node <= I; ++node)
            builder.AddNode(node, "n" + std::to_string(node), at[node].mapId, at[node].x, at[node].y, at[node].z);
        if (shortWay)
        {
            walk(builder, S, A, 100.0f);
            walk(builder, A, B, 200.0f);
            walk(builder, B, G, 100.0f);
        }
        if (safeWay)
        {
            walk(builder, S, C, 2100.0f);
            walk(builder, C, G, 2100.0f);
        }
        walk(builder, G, P, 60.0f);
        walk(builder, G, W, 60.0f);
        walk(builder, H, H2, 60.0f);
        walk(builder, Q, I, 50.0f);
        link(builder, H, P, 6, 0.0f, 30.0f);
        link(builder, H, Q, 6, 0.0f, 30.0f);
        return finish(builder, graph, G, P);
    };
    TravelGraph deadly;
    TravelGraph both;
    TravelGraph round;
    check(build(deadly, true, false).empty() && build(both, true, true).empty() && build(round, false, true).empty(),
          "the hand-made graphs build");

    DangerRules::Known danger;
    auto const fold =
        [&danger](TravelGraph const& graph, std::vector<std::pair<std::uint32_t, std::uint32_t>> const& on)
    {
        danger.graphLinks = graph.LinkCount();
        danger.links.assign(danger.graphLinks * DangerRules::SIDE_COUNT, DangerRules::LinkDanger{});
        for (auto const& [a, b] : on)
            for (auto const& [one, other] : {std::pair{a, b}, std::pair{b, a}})
                for (TravelGraphLink const& edge : graph.LinksOf(graph.IndexOfId(one)))
                    if (edge.to == graph.IndexOfId(other))
                        danger.links[graph.IndexOfLink(edge) * DangerRules::SIDE_COUNT] = {30, 30, 200};
    };
    DangerRules::Known const* const published = DangerRules::Published();
    DangerRules::Store::published.store(&danger, std::memory_order_release);

    TravelRoute::Request trip;
    trip.snapshot.position = at[S];
    trip.snapshot.level = 10;
    trip.snapshot.hasHearthstone = true;
    trip.snapshot.hearth = at[H];
    trip.goal = at[G];
    auto const ask = [](TravelGraph const& graph, TravelRoute::Request const& request)
    { return TravelRoute::SearchWithoutRoundabout(graph, request, TravelRoute::StuckEdges{}, {}); };
    auto const has = [](TravelRoute::Result const& route, LegType type)
    {
        return std::any_of(route.legs.begin(), route.legs.end(),
                           [type](TravelRoute::Leg const& leg) { return leg.type == type; });
    };
    auto const words = [](TravelRoute::Result const& route)
    {
        std::string text = std::to_string(route.totalSeconds) + " s:";
        for (TravelRoute::Leg const& leg : route.legs)
            text += std::string(" ") + TravelRoute::LegTypeWord(leg.type);
        return text;
    };
    auto const stoneStays = [&](TravelRoute::Result const& route, LegType first, std::string const& label)
    {
        check(route.ok && route.roundabout == 0.0f && !route.legs.empty() && route.legs.front().type == first,
              label + ": " + words(route));
    };

    fold(deadly, {{A, B}});
    TravelRoute::Result const straight = ask(deadly, trip);
    check(straight.ok && !has(straight, LegType::Hearth) && straight.totalSeconds > DangerRules::DEADLY_LINK_SECONDS &&
              straight.roundabout > 0.0f && straight.roundabout < 600.0f,
          "no safe way: not the deadly way: " + words(straight));
    TravelRoute::Request teleporter = trip;
    teleporter.snapshot.hasHearthstone = false;
    teleporter.snapshot.teleports = {{18960, at[H], 40.0f, 0}};
    TravelRoute::Result const cast = ask(deadly, teleporter);
    check(cast.ok && !has(cast, LegType::Teleport) && cast.roundabout > 0.0f, "a class teleport: " + words(cast));
    TravelRoute::Request veteran = trip;
    veteran.snapshot.level = 60;
    TravelRoute::Result const walked = ask(deadly, veteran);
    check(walked.ok && !has(walked, LegType::Hearth) && walked.totalSeconds < 100.0f && walked.roundabout == 0.0f,
          "a level the link is not deadly to: " + words(walked));
    TravelRoute::Request island = trip;
    island.goal = at[I];
    stoneStays(ask(deadly, island), LegType::Hearth, "a goal the stone is quicker to without the danger term too");
    TravelRoute::Request abroad = trip;
    abroad.goal = at[H2];
    stoneStays(ask(deadly, abroad), LegType::Hearth, "a goal on another continent");
    TravelRoute::Request near = trip;
    near.snapshot.hearth = at[W];
    stoneStays(ask(deadly, near), LegType::Hearth, "a stone home and a walk without ship or portal");

    fold(both, {{A, B}});
    TravelRoute::Result const around = ask(both, trip);
    check(around.ok && !has(around, LegType::Hearth) && std::fabs(around.totalSeconds - 600.0f) < 1.0f &&
              around.roundabout > 0.0f,
          "a safe way of 600 s: " + words(around));
    fold(round, {});
    stoneStays(ask(round, trip), LegType::Hearth, "no danger and the stone is quicker");

    // Over generated graphs: where the answer is changed, the way without the danger term needs no stone
    std::mt19937 random(54u);
    std::uniform_real_distribution<float> spread(0.0f, 1200.0f);
    constexpr std::uint32_t NODES = 12;
    std::uint32_t changed = 0;
    std::uint32_t broken = 0;
    for (std::uint32_t round_ = 0; round_ < 200; ++round_)
    {
        std::vector<Point> points{{}};
        TravelGraphBuilder builder;
        for (std::uint32_t node = 1; node <= NODES; ++node)
        {
            points.push_back({node == NODES ? 1u : 0u, spread(random), spread(random), 0.0f});
            builder.AddNode(node, "r" + std::to_string(node), points.back().mapId, points.back().x, points.back().y,
                            0.0f);
        }
        std::vector<std::pair<std::uint32_t, std::uint32_t>> links;
        for (std::uint32_t node = 2; node < NODES; ++node)
            links.emplace_back(node, 1 + random() % (node - 1));
        for (auto const& [a, b] : links)
            walk(builder, a, b, TravelRoute::Distance(points[a], points[b]));
        link(builder, NODES, 2 + random() % (NODES - 2), 6, 0.0f, 30.0f);
        TravelGraph graph;
        finish(builder, graph, 2, 1);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> on;
        for (auto const& pair : links)
            if (random() % 3 == 0)
                on.push_back(pair);
        fold(graph, on);
        TravelRoute::Request request = trip;
        request.snapshot.position = points[1];
        request.snapshot.hearth = points[NODES];
        request.goal = points[2 + random() % (NODES - 2)];
        TravelRoute::Result const answer = ask(graph, request);
        if (answer.roundabout == 0.0f)
            continue;
        ++changed;
        DangerRules::Unpriced const unpriced;
        TravelRoute::Result const plain = TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
        broken += has(plain, LegType::Hearth) || has(answer, LegType::Hearth) ? 1 : 0;
    }
    check(changed > 0 && !broken,
          "generated graphs: " + std::to_string(changed) + " changed, " + std::to_string(broken) + " with a stone");
    DangerRules::Store::published.store(published, std::memory_order_release);
    return checks;
}

std::uint32_t CostsSelftest(TravelGraph const& graph, bool everyNode, std::vector<std::string>& failures,
                            std::vector<std::string>& notes)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("q) " + what);
        return ok;
    };
    // One check per rule, its line the rule's first broken node
    auto const kept = [&check](CostsTally const& tally, std::string const& name, std::vector<std::string> const& rules)
    {
        for (std::string const& rule : rules)
        {
            auto const found = tally.broken.find(rule);
            check(found == tally.broken.end(),
                  name + " " + rule + ": " +
                      (found == tally.broken.end()
                           ? std::string()
                           : std::to_string(found->second.first) + " nodes, first " + found->second.second));
        }
    };
    std::vector<std::string> const walkerRules{"cut", "differs", "above", "wanted", "water"};
    auto const costsOf = [](TravelGraph const& on, TravelRoute::Request const& request, float bound)
    { return TravelRoute::CostsFrom(on, request, TravelRoute::StuckEdges{}, {}, bound); };
    auto const price = [&costsOf](TravelGraph const& on, TravelRoute::Request const& request, std::uint32_t id)
    { return costsOf(on, request, COSTS_BOUND_SECONDS).seconds[on.IndexOfId(id)]; };
    auto const from = [](std::uint32_t mapId, float x, float y, float z)
    {
        TravelRoute::Request request;
        request.snapshot.position = {mapId, x, y, z};
        request.snapshot.level = 10;
        return request;
    };

    TravelGraph ends;
    TravelGraph joins;
    TravelGraph waits;
    TravelGraph air;
    std::string const error =
        BuildNodeEnds(ends) + BuildJoinedEnds(joins) + BuildCostsWaits(waits) + BuildCostsAir(air);
    if (!check(error.empty(), "the hand-made graphs: " + error))
        return checks;

    // The hand-made graphs, q1: starts at a node and off the graph
    CostsTally made;
    TravelRoute::Request const atS = from(0, 0.0f, 0.0f, 0.0f);
    HoldWalker(ends, atS, "z's S", made);
    HoldWalker(ends, from(0, 250.0f, 30.0f, 0.0f), "z's graph, off it", made);
    for (std::uint32_t mapId = 0; mapId < 3; ++mapId)
        HoldWalker(joins, from(mapId, 0.0f, 0.0f, 0.0f), "j's map " + std::to_string(mapId), made);
    HoldWalker(air, from(TravelRoute::FLY_MAP_NORTHREND, 2.0f, 0.0f, 100.0f), "x's coast on foot", made);
    check(made.compared > 20 && made.retriedStarts == 0 && made.noRoute > 0,
          "the hand-made graphs compare " + std::to_string(made.compared) + " nodes, " +
              std::to_string(made.retriedStarts) + " starts retried");

    // The dead start T: the retry serves it, whatever the bound, and Search is below where its goal joins a node
    // beside the goal's (V by X)
    TravelRoute::Request const atT = from(0, 3000.0f, 3.0f, 0.0f);
    CostsTally dead;
    HoldWalker(ends, atT, "z's T", dead);
    kept(dead, "q1) the dead start T (logic cost LG18):", {"wanted"});
    check(dead.retriedStarts == 1 && dead.compared > 0 && dead.searchBelow > 0,
          "the dead start T: " + std::to_string(dead.retriedStarts) + " retried, " + std::to_string(dead.compared) +
              " nodes compared, Search below at " + std::to_string(dead.searchBelow));
    TravelRoute::NodeCosts const shortT = costsOf(ends, atT, 30.0f);
    check(shortT.retried && shortT.seconds[ends.IndexOfId(END_N)] < 30.0f &&
              shortT.seconds[ends.IndexOfId(END_Z)] == TravelRoute::UNREACHED &&
              std::fabs(price(ends, atT, END_Z) - 412.0f / 7.0f) < 0.01f,
          "from T: N within 30 s, Z beyond them and 412 yd off by N: " + std::to_string(price(ends, atT, END_Z)));
    made.Add(dead);
    // A hearthstone bound at S leads off T: no retry, also where the bound ends the search before the bind point
    TravelRoute::Request homeS = atT;
    homeS.snapshot.hasHearthstone = true;
    homeS.snapshot.hearth = {0, 0.0f, 0.0f, 0.0f};
    HoldWalker(ends, homeS, "z's T with a hearthstone", made);
    TravelRoute::NodeCosts const stone = costsOf(ends, homeS, COSTS_BOUND_SECONDS);
    TravelRoute::NodeCosts const shortStone = costsOf(ends, homeS, 100.0f);
    float const hearthSeconds = TravelRoute::HEARTH_CAST_SECONDS + TravelRoute::HEARTH_WORTH_SECONDS;
    check(!stone.retried && !shortStone.retried &&
              std::fabs(stone.seconds[ends.IndexOfId(END_G)] - (hearthSeconds + 420.0f / 7.0f)) < 0.01f &&
              shortStone.seconds[ends.IndexOfId(END_N)] == TravelRoute::UNREACHED,
          "the hearthstone off T: G at " + std::to_string(stone.seconds[ends.IndexOfId(END_G)]) + " s, retried " +
              std::to_string(stone.retried) + "/" + std::to_string(shortStone.retried));

    // A refused link
    TravelRoute::Request refusing = atS;
    TravelRoute::RefuseLink(refusing, ends.IndexOfId(END_F), ends.IndexOfId(END_G));
    HoldWalker(ends, refusing, "z's S, F-G refused", made);
    check(price(ends, refusing, END_F) > price(ends, atS, END_F), "the refused link F-G changes no price");

    // The danger term's two cases (awareness, DangerRules::TermOf): a deadly link S-G and a passable one S-H
    DangerRules::Known danger;
    danger.graphLinks = ends.LinkCount();
    danger.links.assign(danger.graphLinks * DangerRules::SIDE_COUNT, DangerRules::LinkDanger{});
    auto const plant = [&](std::uint32_t a, std::uint32_t b, DangerRules::LinkDanger const& value)
    {
        for (auto const& [one, other] : {std::pair{a, b}, std::pair{b, a}})
            for (TravelGraphLink const& link : ends.LinksOf(ends.IndexOfId(one)))
                if (link.to == ends.IndexOfId(other))
                    danger.links[ends.IndexOfLink(link) * DangerRules::SIDE_COUNT + atS.snapshot.team] = value;
    };
    plant(END_S, END_G, {60, 60, 1000});
    plant(END_S, END_H, {0, 60, 2000});
    float const safeG = price(ends, atS, END_G);
    float const safeH = price(ends, atS, END_H);
    DangerRules::Known const* const published = DangerRules::Published();
    DangerRules::Store::published.store(&danger, std::memory_order_release);
    HoldWalker(ends, atS, "z's S with danger", made);
    float const dangerG = price(ends, atS, END_G);
    float const dangerH = price(ends, atS, END_H);
    DangerRules::Store::published.store(published, std::memory_order_release);
    check(std::fabs(dangerH - 2000.0f / 7.0f) < 0.01f && dangerH > safeH &&
              std::fabs(dangerG - (dangerH + 700.0f / 7.0f)) < 0.01f && dangerG > safeG,
          "danger: H " + std::to_string(safeH) + " -> " + std::to_string(dangerH) + " s, G " + std::to_string(safeG) +
              " -> " + std::to_string(dangerG) + " s (around the deadly link)");

    // A crossing: the stops are priced and left out, the far shore is priced with transports alone
    TravelRoute::Request const ashore = from(0, 1.0f, 0.0f, 0.0f);
    TravelRoute::Request sailor = ashore;
    sailor.snapshot.allowTransport = true;
    CostsTally crossing;
    HoldWalker(waits, sailor, "w's A", crossing);
    HoldWalker(waits, ashore, "w's A without transports", made);
    check(crossing.waitStops == 2 && price(waits, sailor, CW_B) < COSTS_BOUND_SECONDS &&
              price(waits, sailor, CW_S2) < price(waits, sailor, CW_B) &&
              price(waits, ashore, CW_B) == TravelRoute::UNREACHED,
          "the crossing: B at " + std::to_string(price(waits, sailor, CW_B)) + " s, " +
              std::to_string(crossing.waitStops) + " wait stops");
    made.Add(crossing);
    kept(made, "q1) hand-made graphs:", walkerRules);

    // q2 on x's graph: the flyer flies where CostsFrom walks and takes the air link
    TravelRoute::Request flyer = from(TravelRoute::FLY_MAP_NORTHREND, 2.0f, 0.0f, 100.0f);
    flyer.snapshot.level = 80;
    flyer.snapshot.flyNorthrend = true;
    flyer.snapshot.flySpeed = 7.0f * 3.8f;
    CostsTally madeFlown;
    HoldFlyer(air, flyer, "x's coast", madeFlown, 0.0f);
    check(madeFlown.compared > 5 && !madeFlown.ratios.empty() &&
              *std::max_element(madeFlown.ratios.begin(), madeFlown.ratios.end()) > 1.0f && madeFlown.onlySearch == 3,
          "x's coast flown: " + std::to_string(madeFlown.compared) + " nodes compared, only Search reaches " +
              std::to_string(madeFlown.onlySearch));
    // The exception to "never below": from the dead start T a mounted bot with a slow flyer. Its trip to Z flies off T
    // on the first try (500 yd at 17.5 yd/s and the overhead) and is kept; the retry's walk by N takes 415 yd at 14
    TravelRoute::Request pocket = flyer;
    pocket.snapshot.position = {TravelRoute::FLY_MAP_NORTHREND, 3000.0f, 0.0f, 100.0f};
    HoldFlyer(air, pocket, "x's T", madeFlown, 0.0f);
    pocket.snapshot.runSpeed = 14.0f;
    pocket.snapshot.flySpeed = 7.0f * 2.5f;
    CostsTally slow;
    HoldFlyer(air, pocket, "x's T, a slow flyer", slow, 0.0f);
    check(slow.retriedStarts == 1 && slow.searchAbove == 1 && slow.broken.empty(),
          "a slow flyer at the dead start T: " + std::to_string(slow.retriedStarts) + " retried, Search above at " +
              std::to_string(slow.searchAbove) + " (" + slow.firstAbove + ")");
    kept(madeFlown, "q2) hand-made graph:", {"below"});

    // The shipped graph: the starts of the seed. Half stand off their node; every fourth has a tight purse where only
    // the purse decides (thrift 0), every fifth refuses its node's first link, every third has a hearthstone
    std::vector<TravelRoute::Request> starts;
    std::vector<std::string> labels;
    std::vector<TravelRoute::Request> flyers;
    std::vector<std::string> flyerLabels;
    std::mt19937 random(COSTS_SEED);
    std::uint32_t const nodeCount = static_cast<std::uint32_t>(graph.NodeCount());
    std::uniform_int_distribution<std::uint32_t> anyNode(0, nodeCount - 1);
    for (std::uint32_t i = 0; i < COSTS_STARTS; ++i)
    {
        std::uint32_t const node = anyNode(random);
        TravelGraphNode const& a = graph.GetNode(node);
        TravelGraphNode const& home = graph.GetNode(anyNode(random));
        TravelRoute::Request request;
        TravelRoute::Snapshot& bot = request.snapshot;
        bool const off = i % 2 != 0;
        bot.position = {a.mapId, a.x + (off ? 25.0f : 0.0f), a.y + (off ? 15.0f : 0.0f), a.z};
        bot.team = static_cast<std::uint8_t>((i / 2) % 2);
        bot.level = static_cast<std::uint8_t>(10 + (i * 7) % 71);
        bot.knownTaxi.fill(0xFFFFFFFFu);
        bot.allowTransport = true;
        bot.money = 1000000;
        if (i % 4 == 3)
        {
            bot.money = std::array<std::uint32_t, 3>{300, 1000, 3000}[(i / 4) % 3];
            bot.thrift = 0;
        }
        if (i % 3 == 0)
        {
            bot.hasHearthstone = true;
            bot.hearth = {home.mapId, home.x, home.y, home.z};
            bot.hearthCooldownMs = i % 2 ? 2 * 60 * 1000 : 0;
        }
        if (i % 5 == 4 && !graph.LinksOf(node).empty())
            TravelRoute::RefuseLink(request, graph.LinksOf(node).front().from, graph.LinksOf(node).front().to);
        starts.push_back(request);
        labels.push_back("seed " + std::to_string(COSTS_SEED) + " start " + std::to_string(i) + " (node " +
                         std::to_string(a.id) + (off ? ", off it" : "") + ")");
    }
    // q2's starts: the seed's next nodes on Outland and Northrend, in turn
    std::array<std::vector<std::uint32_t>, 2> flyNodes;
    for (std::uint32_t node = 0; node < nodeCount; ++node)
        if (graph.GetNode(node).mapId == TravelRoute::FLY_MAP_OUTLAND)
            flyNodes[0].push_back(node);
        else if (graph.GetNode(node).mapId == TravelRoute::FLY_MAP_NORTHREND)
            flyNodes[1].push_back(node);
    // What the exception to "never below" needs: a start at a node no link leaves
    std::size_t deadFlyNodes = 0;
    for (std::vector<std::uint32_t> const& onMap : flyNodes)
        for (std::uint32_t const node : onMap)
            deadFlyNodes += graph.LinksOf(node).empty() ? 1 : 0;
    if (!check(!flyNodes[0].empty() && !flyNodes[1].empty(), "the graph has no nodes on Outland or Northrend"))
        return checks;
    for (std::uint32_t i = 0; i < COSTS_STARTS; ++i)
    {
        std::vector<std::uint32_t> const& onMap = flyNodes[i % 2];
        TravelGraphNode const& a = graph.GetNode(onMap[anyNode(random) % onMap.size()]);
        TravelRoute::Request request;
        TravelRoute::Snapshot& bot = request.snapshot;
        bool const off = (i / 2) % 2 != 0;
        bot.position = {a.mapId, a.x + (off ? 25.0f : 0.0f), a.y + (off ? 15.0f : 0.0f), a.z};
        bot.team = static_cast<std::uint8_t>((i / 4) % 2);
        bot.level = static_cast<std::uint8_t>(70 + i % 11);
        bot.knownTaxi.fill(0xFFFFFFFFu);
        bot.allowTransport = true;
        bot.money = 100000000;
        bot.runSpeed = i % 3 ? 14.0f : 7.0f;
        bot.flyOutland = true;
        bot.flyNorthrend = true;
        bot.flySpeed = 7.0f * (i % 4 < 2 ? 3.8f : 2.5f);
        flyers.push_back(request);
        flyerLabels.push_back("seed " + std::to_string(COSTS_SEED) + " flyer " + std::to_string(i) + " (node " +
                              std::to_string(a.id) + (off ? ", off it" : "") + ")");
    }

    // q3, before the threads start: one CostsFrom beside the trips to COSTS_TIMED_TRIPS of the nodes it priced, as
    // the planner searches (A*)
    using Clock = std::chrono::steady_clock;
    auto const micros = [](Clock::time_point since)
    { return std::chrono::duration<double, std::micro>(Clock::now() - since).count(); };
    TravelRoute::Params const production;
    double costsMicros = 0.0;
    double tripsMicros = 0.0;
    std::uint64_t pricedNodes = 0;
    std::uint64_t expanded = 0;
    std::uint32_t tripsRouted = 0;
    std::uint32_t tripsAsked = 0;
    for (TravelRoute::Request const& request : starts)
    {
        Clock::time_point const started = Clock::now();
        TravelRoute::NodeCosts const costs =
            TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, production, COSTS_BOUND_SECONDS);
        costsMicros += micros(started);
        expanded += costs.expandedNodes;
        std::vector<std::uint32_t> priced;
        for (std::uint32_t node = 0; node < nodeCount; ++node)
            if (costs.seconds[node] != TravelRoute::UNREACHED)
                priced.push_back(node);
        pricedNodes += priced.size();
        if (priced.empty())
            continue;
        std::vector<TravelRoute::Request> trips(COSTS_TIMED_TRIPS, request);
        for (TravelRoute::Request& trip : trips)
        {
            TravelGraphNode const& to = graph.GetNode(priced[random() % priced.size()]);
            trip.goal = {to.mapId, to.x, to.y, to.z};
        }
        Clock::time_point const asked = Clock::now();
        for (TravelRoute::Request const& trip : trips)
            tripsRouted += TravelRoute::Search(graph, trip, TravelRoute::StuckEdges{}, production).ok ? 1 : 0;
        tripsMicros += micros(asked);
        tripsAsked += COSTS_TIMED_TRIPS;
    }
    auto const mean = [](double sum) { return std::to_string(std::llround(sum / COSTS_STARTS)); };
    notes.push_back("q3) per start (mean of " + std::to_string(COSTS_STARTS) + "): one CostsFrom at 30 min " +
                    mean(costsMicros) + " us (" + mean(static_cast<double>(pricedNodes)) + " nodes priced, " +
                    mean(static_cast<double>(expanded)) + " expanded), " + std::to_string(COSTS_TIMED_TRIPS) +
                    " Search calls " + mean(tripsMicros) + " us (A*, goals drawn by the seed from the priced nodes; " +
                    std::to_string(tripsRouted) + " of " + std::to_string(tripsAsked) + " routed)");

    // q1 and q2 on the shipped graph. A tight purse must shape prices, or the fare case shows nothing
    std::vector<CostsTally> walked(COSTS_STARTS);
    std::vector<CostsTally> flown(COSTS_STARTS);
    std::vector<CostsTally> flownPriced(COSTS_STARTS);
    std::vector<std::uint32_t> fareShaped(COSTS_STARTS, 0);
    std::uint32_t const every = everyNode ? 1 : COSTS_EVERY;
    std::string const share =
        everyNode ? "every node of a start" : "every " + std::to_string(COSTS_EVERY) + "th node of a start";
    Clock::time_point const held = Clock::now();
    InCostsThreads(
        2 * COSTS_STARTS,
        [&](std::uint32_t task)
        {
            std::uint32_t const i = task / 2;
            if (task % 2)
            {
                HoldFlyer(graph, flyers[i], flyerLabels[i], flown[i], 0.0f, every, i);
                HoldFlyer(graph, flyers[i], flyerLabels[i], flownPriced[i], TravelRoute::WATER_PRICE, every, i);
                return;
            }
            HoldWalker(graph, starts[i], labels[i], walked[i], every, i);
            if (starts[i].snapshot.thrift)
                return;
            TravelRoute::Request rich = starts[i];
            rich.snapshot.money = 1000000;
            std::vector<float> const tight = TravelRoute::CostsFrom(graph, starts[i], TravelRoute::StuckEdges{},
                                                                    TravelRoute::Params{}, COSTS_BOUND_SECONDS)
                                                 .seconds;
            std::vector<float> const full = TravelRoute::CostsFrom(graph, rich, TravelRoute::StuckEdges{},
                                                                   TravelRoute::Params{}, COSTS_BOUND_SECONDS)
                                                .seconds;
            for (std::size_t node = 0; node < tight.size(); ++node)
                fareShaped[i] += full[node] < tight[node] ? 1 : 0;
        });
    double const heldSeconds = micros(held) / 1000000.0;
    CostsTally walkers;
    CostsTally fliers;
    CostsTally fliersPriced;
    std::uint64_t shaped = 0;
    for (std::uint32_t i = 0; i < COSTS_STARTS; ++i)
    {
        walkers.Add(walked[i]);
        fliers.Add(flown[i]);
        fliersPriced.Add(flownPriced[i]);
        shaped += fareShaped[i];
    }
    kept(walkers, "q1) shipped graph:", walkerRules);
    kept(fliers, "q2) shipped graph:", {"below"});
    kept(fliersPriced, "q2) shipped graph, the water's price:", {"below"});
    check(walkers.compared > 1000 && shaped > 0, "q1) shipped graph: " + std::to_string(walkers.compared) +
                                                     " nodes compared, a tight purse shaped " + std::to_string(shaped) +
                                                     " prices");
    kept(fliers, "q2) shipped graph (logic cost LG18):", {"wanted"});
    notes.push_back("q1) logic cost LG18: " + std::to_string(walkers.wantedCut) + " of the searches asked for some " +
                    "nodes ended before the whole one, " + std::to_string(walkers.unsettled) +
                    " nodes left unsettled; asked nodes off the whole search's seconds: " +
                    std::to_string(walkers.Broken("wanted")) + ", flyers " + std::to_string(fliers.Broken("wanted")));
    check(walkers.wantedCut > 0 && walkers.unsettled > 0,
          "q1) shipped graph (logic cost LG18): " + std::to_string(walkers.wantedCut) +
              " searches asked for some nodes ended before the whole one, leaving " +
              std::to_string(walkers.unsettled) + " nodes unsettled");
    check(fliers.compared > 1000 && !fliers.ratios.empty(),
          "q2) shipped graph: " + std::to_string(fliers.compared) + " nodes compared");
    notes.push_back(
        "q1) seed " + std::to_string(COSTS_SEED) + ", " + std::to_string(COSTS_STARTS) + " starts, bound 30 min, " +
        share + ": " + std::to_string(walkers.compared) + " priced nodes held against Search (heuristic off), " +
        std::to_string(walkers.Broken("differs")) + " differ; " + std::to_string(walkers.retriedStarts) +
        " starts served by the retry (Search below at " + std::to_string(walkers.searchBelow) + " nodes, above at " +
        std::to_string(walkers.slowBeside) + " for a cheaper choice and at " + std::to_string(walkers.Broken("above")) +
        " without); left out " + std::to_string(walkers.waitStops) + " wait stops and " + std::to_string(walkers.near) +
        " within 100 yd of the start or the bind point; not priced: " + std::to_string(walkers.beyond) +
        " beyond the bound, " + std::to_string(walkers.waterBeyond) + " beyond it for their swims alone (" +
        std::to_string(walkers.waterApart) + " of them at no trip's seconds), " +
        std::to_string(walkers.ridesForWater) + " priced over a ride their trip does not take, " +
        std::to_string(walkers.noRoute) + " no route, " + std::to_string(walkers.retryAlone) +
        " by Search's retry alone; " + std::to_string(walkers.twins) + " compared by a node at the same point (" +
        std::to_string(walkers.twinsApart) + " of them priced apart from it" +
        (walkers.twinsApart ? ", first " + walkers.firstApart : std::string()) + "); of every node of a start " +
        std::to_string(walkers.twinNodes) + " priced ones stand at another node's point: at most " +
        std::to_string(walkers.twinAbove) + " s above and " + std::to_string(walkers.twinBelow) +
        " s below the node a trip ends at, " + std::to_string(walkers.twinsOverSecond) + " over a second apart, " +
        std::to_string(walkers.twinsAlone) + " where that node has no price" +
        (walkers.largestApart.empty() ? std::string() : " (largest: " + walkers.largestApart + ")") +
        "; tight purses shaped " + std::to_string(shaped) + " prices");
    auto const ratios = [](std::vector<float>& of)
    {
        std::sort(of.begin(), of.end());
        std::ostringstream text;
        text.precision(2);
        text << std::fixed << "median " << (of.empty() ? 0.0f : of[of.size() / 2]) << ", largest "
             << (of.empty() ? 0.0f : of.back());
        return text.str();
    };
    notes.push_back(
        "q2) seed " + std::to_string(COSTS_SEED) + ", " + std::to_string(COSTS_STARTS) +
        " flyers on maps 530 and 571, no flight maps, bound 30 min, " + share + ": " + std::to_string(fliers.compared) +
        " priced nodes held against Search (A*), CostsFrom below at " + std::to_string(fliers.Broken("below")) +
        "; CostsFrom / Search " + ratios(fliers.ratios) + ", on the start's map " + ratios(fliers.ownRatios) + "; " +
        std::to_string(fliers.onlySearch) +
        " nodes of the start's map only Search reaches within the bound; with the water's price " +
        std::to_string(fliersPriced.compared) + " held, " + std::to_string(fliersPriced.slowForWater) +
        " below their trips, which take no ride for the water alone; " + std::to_string(fliers.retriedStarts) +
        " starts served by the retry (Search above at " + std::to_string(fliers.searchAbove) + " nodes" +
        (fliers.searchAbove ? ", first " + fliers.firstAbove : std::string()) + "); " + std::to_string(deadFlyNodes) +
        " of the two maps' " + std::to_string(flyNodes[0].size() + flyNodes[1].size()) + " nodes have no link out");
    // Logic cost LG19: a search's working memory is its thread's own (TravelRoute::SearchMemory). The same searches on
    // COSTS_THREADS threads at once, each thread all of them from another first one (thread 0 with its generation just
    // before the wrap), give what they give on this thread one after another: the costs node for node (bounded, and
    // wide asked for some nodes) and the trips leg for leg
    {
        struct Asked
        {
            TravelRoute::Request request;
            float bound{0.0f};
            bool trip{false};
            std::vector<std::uint32_t> wanted;
        };
        struct Found
        {
            std::vector<float> seconds;
            std::uint32_t expanded{0};
            bool retried{false};
            bool cut{false};
            TravelRoute::Failure failure{TravelRoute::Failure::None};
            bool ok{false};
            float total{0.0f};
            std::vector<std::vector<std::uint32_t>> legs;
            bool operator==(Found const&) const = default;
        };
        // The starts: the first ten of each kind and up to six the retry serves; a wide search asked for every fifth
        // node its start's bounded search priced (all of them reachable, so it ends at them)
        std::vector<Asked> asked;
        std::uint32_t retriedPicked = 0;
        for (std::uint32_t i = 0; i < COSTS_STARTS; ++i)
            for (TravelRoute::Request const* start : {&starts[i], &flyers[i]})
            {
                TravelRoute::NodeCosts const bounded = TravelRoute::CostsFrom(
                    graph, *start, TravelRoute::StuckEdges{}, TravelRoute::Params{}, COSTS_BOUND_SECONDS);
                if (i >= 10 && (!bounded.retried || retriedPicked >= 6))
                    continue;
                retriedPicked += bounded.retried ? 1 : 0;
                Asked wide{*start, TravelRoute::UNREACHED, false, {}};
                for (std::uint32_t node = 0; node < bounded.seconds.size(); ++node)
                    if (bounded.seconds[node] != TravelRoute::UNREACHED && node % 5 == 0)
                        wide.wanted.push_back(node);
                asked.push_back({*start, COSTS_BOUND_SECONDS, false, {}});
                asked.push_back(std::move(wide));
                TravelRoute::Request trip = *start;
                TravelGraphNode const& to =
                    graph.GetNode((i * 7919u + 13u) % static_cast<std::uint32_t>(graph.NodeCount()));
                trip.goal = {to.mapId, to.x, to.y, to.z};
                asked.push_back({trip, 0.0f, true, {}});
            }
        // The retry (a search inside the search): up to four starts at a node with no link out, no hearthstone, no
        // teleport; a bounded search and a trip from each
        std::uint32_t deadStarts = 0;
        for (std::uint32_t node = 0; node < graph.NodeCount() && deadStarts < 4; ++node)
        {
            TravelGraphNode const& at = graph.GetNode(node);
            if (at.waitStop || !graph.LinksOf(node).empty())
                continue;
            TravelRoute::Request dead = starts.front();
            dead.snapshot.position = {at.mapId, at.x, at.y, at.z};
            dead.snapshot.hasHearthstone = false;
            dead.snapshot.teleports.clear();
            dead.startEnd = TravelRoute::EndChoice{};
            asked.push_back({dead, COSTS_BOUND_SECONDS, false, {}});
            TravelGraphNode const& to =
                graph.GetNode((node * 7919u + 13u) % static_cast<std::uint32_t>(graph.NodeCount()));
            dead.goal = {to.mapId, to.x, to.y, to.z};
            asked.push_back({dead, 0.0f, true, {}});
            ++deadStarts;
        }
        auto const run = [&graph](Asked const& one)
        {
            Found found;
            TravelRoute::Params const params;
            if (one.trip)
            {
                TravelRoute::Result const route =
                    TravelRoute::Search(graph, one.request, TravelRoute::StuckEdges{}, params);
                found.ok = route.ok;
                found.failure = route.failure;
                found.total = route.totalSeconds;
                found.expanded = route.expandedNodes;
                for (TravelRoute::Leg const& leg : route.legs)
                    found.legs.push_back(leg.nodes);
                return found;
            }
            TravelRoute::NodeCosts const costs =
                TravelRoute::CostsFrom(graph, one.request, TravelRoute::StuckEdges{}, params, one.bound, one.wanted);
            found.seconds = costs.seconds;
            found.expanded = costs.expandedNodes;
            found.retried = costs.retried;
            found.cut = costs.cut;
            found.failure = costs.failure;
            return found;
        };
        std::vector<Found> reference;
        std::uint32_t retried = 0;
        std::uint32_t cut = 0;
        std::uint32_t routed = 0;
        for (Asked const& one : asked)
        {
            reference.push_back(run(one));
            retried += reference.back().retried ? 1 : 0;
            cut += reference.back().cut ? 1 : 0;
            routed += reference.back().ok ? 1 : 0;
        }
        std::vector<std::uint32_t> differ(COSTS_THREADS, 0);
        std::vector<std::uint32_t> levels(COSTS_THREADS, 0);
        std::vector<std::uint32_t> generations(COSTS_THREADS, 0);
        std::vector<std::thread> threads;
        for (std::uint32_t thread = 0; thread < COSTS_THREADS; ++thread)
            threads.emplace_back(
                [&, thread]
                {
                    TravelRoute::SearchMemory::Levels& own = TravelRoute::SearchMemory::ThreadLevels();
                    if (!thread)
                    {
                        run(asked.front());
                        own.spaces.front()->generation = std::numeric_limits<std::uint32_t>::max() - 2;
                    }
                    for (std::size_t k = 0; k < asked.size(); ++k)
                    {
                        std::size_t const n = (k + thread * asked.size() / COSTS_THREADS) % asked.size();
                        differ[thread] += run(asked[n]) == reference[n] ? 0 : 1;
                    }
                    levels[thread] = static_cast<std::uint32_t>(own.spaces.size()) + (own.depth ? 1000u : 0u);
                    generations[thread] = own.spaces.empty() ? 0 : own.spaces.front()->generation;
                });
        for (std::thread& thread : threads)
            thread.join();
        std::uint32_t differs = 0;
        std::string perThread;
        for (std::uint32_t thread = 0; thread < COSTS_THREADS; ++thread)
        {
            differs += differ[thread];
            perThread += (thread ? ", " : "") + std::to_string(differ[thread]) + " (levels " +
                         std::to_string(levels[thread]) + ")";
        }
        bool const wrapped = generations[0] < 2 * asked.size();
        notes.push_back(
            "q) logic cost LG19: " + std::to_string(asked.size()) + " searches on " + std::to_string(COSTS_THREADS) +
            " threads at once against one thread (" + std::to_string(retried) + " retried, " + std::to_string(cut) +
            " ended at their wanted nodes, " + std::to_string(routed) + " trips routed): differing per thread " +
            perThread + "; thread 0's generation wrapped: " + (wrapped ? "yes" : "no"));
        check(differs == 0 && retried > 0 && cut > 0 && wrapped && levels[0] >= 2 && levels[0] < 1000,
              "q) logic cost LG19: the searches on " + std::to_string(COSTS_THREADS) +
                  " threads at once give what one thread gives: differing per thread " + perThread + ", " +
                  std::to_string(retried) + " retried, " + std::to_string(cut) + " cut, wrapped " +
                  (wrapped ? "yes" : "no"));
    }
    notes.push_back("q) the shipped graph's comparisons took " + std::to_string(std::llround(heldSeconds)) + " s on " +
                    std::to_string(COSTS_THREADS) + " threads");
    return checks;
}
}  // namespace

int main(int argc, char** argv)
{
    std::filesystem::path const root = argc > 1 ? argv[1] : ".";
    std::filesystem::path const dbcDir = argc > 2 ? argv[2] : "C:/Games/AzerothCore/Server/data/dbc";
    std::filesystem::path const graphDir = argc > 3 ? argv[3] : "";
    bool const everyNode = argc > 4 && std::string(argv[4]) == "full";

    TravelGraph graph;
    TravelGraphSql::LoadInfo info;
    std::string error;
    if (!TravelGraphSql::Load(root, dbcDir, graph, info, error, graphDir))
    {
        std::cout << "route-rules-selftest: build failed: " << error << "\n";
        return 2;
    }
    TravelGraphStats const& stats = graph.Stats();
    std::cout << "graph: " << stats.nodes << " nodes, " << stats.links << " links, " << stats.taxiPaths
              << " taxi paths (" << stats.flightsWithoutTaxi << " flight links without one), parsed in " << info.loadMs
              << " ms\n";

    std::vector<std::string> failures;
    std::vector<std::string> notes;
    auto const started = std::chrono::steady_clock::now();
    // Each part's time (PA166b), printed in the line after the notes
    std::string parts;
    auto partStart = started;
    auto const timed = [&parts, &partStart](char const* name, std::uint32_t count)
    {
        auto const now = std::chrono::steady_clock::now();
        parts += std::string(parts.empty() ? "" : ", ") + name + " " +
                 std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - partStart).count()) + " ms";
        partStart = now;
        return count;
    };
    std::uint32_t checks = timed("route", TravelRoute::Selftest(graph, failures, notes));
    checks += timed("service", TravelRoute::ServiceSelftest(graph, failures, notes));
    checks += timed("places", TravelPlaces::Selftest(graph, failures, notes));
    checks += timed("stuck", StuckReplanSelftest(graph, failures, notes));
    checks += timed("nowalk", NoWalkReplanSelftest(graph, root, failures, notes));
    checks += timed("waitpoint", WaitPointSelftest(failures));
    checks += timed("air", AirSelftest(failures));
    checks += timed("freeride", FreeRideSelftest(failures));
    checks += timed("ghost", GhostRouteSelftest(failures));
    checks += timed("flooded", FloodedWaySelftest(failures));
    checks += timed("rideends", RideEndsSelftest(graph, failures, notes));
    checks += timed("waitlink", WaitLinkWalkSelftest(graph, failures));
    checks += timed("nodeend", NodeEndSelftest(failures));
    checks += timed("joined", JoinedEndSelftest(failures));
    checks += timed("none", NoneCountSelftest(failures));
    checks += timed("portal", PortalGateSelftest(failures));
    checks += timed("shutin", ShutInSelftest(failures));
    checks += timed("pastnote", PastNoteSelftest(failures));
    checks += timed("road", RoadPriceSelftest(failures));
    checks += timed("water", WaterPriceSelftest(failures));
    checks += timed("roundabout", RoundaboutSelftest(failures));
    checks += timed("costs", CostsSelftest(graph, everyNode, failures, notes));
    auto const selftestMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    // The route checks again on the graph with tier 1's closed places (PB49): `playerbots route selftest` runs on the
    // server's own locks, so it has to pass at every tier. Its count stands apart from the first run's
    TravelGraph locked;
    std::vector<std::string> lockedFailures;
    std::vector<std::string> lockedNotes;
    std::uint32_t lockedChecks = 0;
    if (!TravelGraphSql::Load(root, dbcDir, locked, info, error, graphDir, TravelGraphSql::TierOne(),
                              TravelGraphSql::TestZone))
    {
        std::cout << "route-rules-selftest: build with tier 1 failed: " << error << "\n";
        return 2;
    }
    lockedChecks += TravelRoute::Selftest(locked, lockedFailures, lockedNotes);
    lockedChecks += TravelRoute::ServiceSelftest(locked, lockedFailures, lockedNotes);
    lockedChecks += TravelPlaces::Selftest(locked, lockedFailures, lockedNotes);
    timed("tier1", 0);
    for (std::string const& note : lockedNotes)
        if (note.find("closed at this tier") != std::string::npos)
            std::cout << "  tier 1: " << note << "\n";
    for (std::string const& failure : lockedFailures)
        std::cout << "FAIL: tier 1: " << failure << "\n";
    std::cout << "tier 1: " << (lockedChecks - lockedFailures.size()) << "/" << lockedChecks << " passed\n";

    std::cout << "parts: " << parts << "\n";
    for (std::string const& note : notes)
        std::cout << "  " << note << "\n";
    for (std::string const& failure : failures)
        std::cout << "FAIL: " << failure << "\n";
    std::cout << "route-rules-selftest: " << (checks - failures.size()) << "/" << checks << " passed (checks in "
              << selftestMs << " ms)\n";
    return failures.empty() && lockedFailures.empty() ? 0 : 1;
}
