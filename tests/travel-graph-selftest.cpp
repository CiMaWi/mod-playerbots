/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the travel graph (src/Mgr/Travel/TravelGraph.h) on the shipped data: parses the INSERT rows of
// data/sql/playerbots/base/playerbots_travelnode*.sql and of the updates under data/sql/playerbots/updates/ (or of a
// graph directory's files alone) into the same TravelGraphBuilder the server's loader feeds, then runs
// TravelGraph::Selftest (the counts, the per-node link ranges, the nearest-node grid and three routes) - the checks
// `playerbots route selftest` runs on the loaded graph. Then the same files again with tier 1's closed places
// (ContentLocks.h, global progression GP8): no link into, out of or inside one, every other link kept, and no route
// for a level-60 bot from the Blasted Lands or Stormwind Harbor to a closed continent.
// Usage: travel-graph-selftest [module root] [graph dir] (defaults: the current directory, the shipped graph)
#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "ContentLocks.h"
#include "RouteRules.h"
#include "TravelGraph.h"
#include "TravelGraphSelftest.h"
#include "TravelGraphSql.h"

namespace
{
// The route search from one node to another, as a bot with transports allowed (the graph's own positions)
TravelRoute::Result RouteBetween(TravelGraph const& graph, std::uint32_t from, std::uint32_t to)
{
    TravelGraphNode const& a = graph.GetNode(from);
    TravelGraphNode const& b = graph.GetNode(to);
    TravelRoute::Request request;
    request.snapshot.position = {a.mapId, a.x, a.y, a.z};
    request.snapshot.level = 80;
    request.snapshot.allowTransport = true;
    request.goal = {b.mapId, b.x, b.y, b.z};
    return TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
}

TravelGraphBuilder::LinkRow Walk(std::uint32_t fromId, std::uint32_t toId, std::uint32_t type = 1)
{
    TravelGraphBuilder::LinkRow row;
    row.fromId = fromId;
    row.toId = toId;
    row.type = type;
    row.distance = 70.0f;
    return row;
}

// The builder's rules on a hand-made graph: bad links skipped, orphan points counted, the path length summed per map,
// out-of-order points and a duplicate node id refused; wait points and static portals
std::uint32_t BuilderChecks(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, char const* what)
    {
        ++checks;
        if (!ok)
            failures.push_back(std::string("builder: ") + what);
    };

    std::string error;
    TravelGraphBuilder builder;
    builder.AddNode(20, "c", 0, 140.0f, 0.0f, 0.0f);
    builder.AddNode(10, "a", 0, 0.0f, 0.0f, 0.0f);
    builder.AddNode(15, "b", 0, 70.0f, 0.0f, 0.0f);
    builder.AddLink(Walk(10, 15));
    builder.AddLink(Walk(15, 20));
    builder.AddLink(Walk(10, 10));     // to itself
    builder.AddLink(Walk(10, 99));     // unknown node
    builder.AddLink(Walk(15, 10, 8));  // unknown type
    builder.AddLink(Walk(15, 10, 5));  // unknown type
    builder.LeaveOut(20, 10);          // a row the loader left out
    check(builder.EndLinks(error), "a small graph ends its links");
    builder.AddPoint(10, 15, 0, 0, 0.0f, 0.0f, 0.0f);
    builder.AddPoint(10, 15, 1, 0, 3.0f, 4.0f, 0.0f);    // 5 yd
    builder.AddPoint(10, 15, 2, 1, 50.0f, 0.0f, 0.0f);   // another map: no length
    builder.AddPoint(10, 15, 3, 1, 50.0f, 0.0f, 2.0f);   // 2 yd
    builder.AddPoint(20, 10, 0, 0, 140.0f, 0.0f, 0.0f);  // the left-out row's points go with it
    builder.AddPoint(20, 10, 1, 0, 0.0f, 0.0f, 0.0f);
    builder.AddPoint(30, 40, 0, 0, 0.0f, 0.0f, 0.0f);  // no such link
    TravelGraph graph;
    check(builder.Finish(graph, error), "a small graph finishes");
    graph.Publish(0, 0);
    TravelGraphStats const& stats = graph.Stats();
    check(stats.links == 2 && stats.skippedLinks == 4 && stats.orphanPoints == 1, "bad links skipped, orphans counted");
    check(graph.IndexOfId(10) == 0 && graph.IndexOfId(20) == 2 && graph.IndexOfId(11) == TravelGraph::NO_NODE,
          "nodes ordered by id");
    TravelGraphLink const& link = graph.LinksOf(0)[0];
    check(link.pathCount == 4 && std::fabs(link.pathLength - 7.0f) < 0.001f, "path length summed on one map");
    TravelRoute::Result const route = RouteBetween(graph, 0, 2);
    check(route.ok && std::fabs(route.totalSeconds - 20.0f) < 0.5f, "a two-link route");
    TravelRoute::Result const back = RouteBetween(graph, 2, 0);
    check(!back.ok || (back.legs.size() == 1 && back.legs[0].type == TravelRoute::LegType::Walk),
          "no route against the links (only the straight walk off the graph)");

    TravelGraphBuilder disordered;
    disordered.AddNode(1, "a", 0, 0.0f, 0.0f, 0.0f);
    disordered.AddNode(2, "b", 0, 0.0f, 0.0f, 0.0f);
    disordered.AddLink(Walk(1, 2));
    disordered.AddLink(Walk(2, 1));
    disordered.EndLinks(error);
    disordered.AddPoint(1, 2, 0, 0, 0.0f, 0.0f, 0.0f);
    disordered.AddPoint(2, 1, 0, 0, 0.0f, 0.0f, 0.0f);
    disordered.AddPoint(1, 2, 1, 0, 0.0f, 0.0f, 0.0f);  // the link's points come in two groups
    TravelGraph refused;
    check(!disordered.Finish(refused, error), "points out of order refused");

    TravelGraphBuilder twice;
    twice.AddNode(1, "a", 0, 0.0f, 0.0f, 0.0f);
    twice.AddNode(1, "b", 0, 0.0f, 0.0f, 0.0f);
    twice.AddLink(Walk(1, 1));
    check(!twice.EndLinks(error), "a node id twice refused");

    // Land 1 - wait point 2 - stop 3 = ride = stop 4 - wait point 5 - land 6, a walk 1 - 3 onto the stop, a static
    // portal 1 - 6 and a dangling wait-point link 6 - 7 (7 has no ride). Node id 0 is a node like any other
    TravelGraphBuilder waits;
    // Places for the route search, which prices a walk off the links by its yards: the far land (4, 5) lies 20000 yd
    // east, the portal's landing (6, 7) 50000 yd north, so only the crossing and the portal reach them quickly
    for (std::uint32_t id = 0; id <= 7; ++id)
    {
        float const x = 100.0f * static_cast<float>(id) + (id == 4 || id == 5 ? 20000.0f : 0.0f);
        float const y = id >= 6 ? 50000.0f : 0.0f;
        waits.AddNode(id, "n", 0, x, y, 0.0f);
    }
    auto const row = [](std::uint32_t from, std::uint32_t to, std::uint32_t type, std::uint32_t object)
    {
        TravelGraphBuilder::LinkRow made = Walk(from, to, type);
        made.object = object;
        made.distance = type == 1 || !object ? 30.0f : 0.1f;
        made.extraCost = type == 6 ? 3.0f : 0.0f;          // a static portal's seconds
        made.periodMs = type == 3 && object ? 240000 : 0;  // a ship's period (the loader reads the core's)
        return made;
    };
    for (auto const& [from, to] : {std::pair{0u, 1u}, std::pair{1u, 2u}, std::pair{1u, 3u}, std::pair{5u, 6u}})
        waits.AddLink(row(from, to, 1, 0));
    waits.AddLink(row(2, 3, 3, 0));
    waits.AddLink(row(3, 4, 3, 164871));
    waits.AddLink(row(4, 5, 3, 0));
    waits.AddLink(row(6, 7, 3, 0));
    waits.AddLink(row(1, 6, 6, 193604));
    // The ride's stored crossings (WT70c: no crossing, no ride): boarding at stop 3, leaving at stop 4
    for (std::uint32_t stop = 0; stop < 2; ++stop)
    {
        TravelGraphBuilder::CrossingRow crossing;
        crossing.entry = 164871;
        crossing.stop = stop;
        crossing.x = stop ? 20400.0f : 300.0f;
        crossing.direction = stop;
        waits.AddCrossing(crossing);
    }
    check(waits.EndLinks(error), "a graph with wait points ends its links");
    waits.AddPoint(0, 1, 0, 0, 0.0f, 0.0f, 0.0f);
    TravelGraph waited;
    check(waits.Finish(waited, error), "a graph with wait points finishes");
    waited.Publish(0, 0);
    TravelGraphStats const& waitStats = waited.Stats();
    check(waitStats.links == 9 && !waitStats.skippedLinks && waitStats.linksByType[6] == 1 &&
              waitStats.waitPointLinks == 3 && waitStats.waitStops == 2,
          "static portals and wait-point links load, the two stops are marked");
    check(waited.GetNode(waited.IndexOfId(3)).waitStop && waited.GetNode(waited.IndexOfId(4)).waitStop &&
              !waited.GetNode(waited.IndexOfId(2)).waitStop && !waited.GetNode(waited.IndexOfId(7)).waitStop,
          "a stop is a wait-point link's end with a ride");
    auto const passedIds = [&waited](TravelRoute::Result const& route)
    {
        std::vector<std::uint32_t> passed;
        for (TravelRoute::Leg const& leg : route.legs)
            for (std::uint32_t const node : leg.nodes)
                if (passed.empty() || passed.back() != waited.GetNode(node).id)
                    passed.push_back(waited.GetNode(node).id);
        return passed;
    };
    TravelRoute::Result const crossing = RouteBetween(waited, waited.IndexOfId(0), waited.IndexOfId(5));
    check(crossing.ok && passedIds(crossing) == std::vector<std::uint32_t>{0, 1, 2, 3, 4, 5},
          "the route crosses through both wait points, not by the walk onto the stop");
    TravelRoute::Result const portal = RouteBetween(waited, waited.IndexOfId(0), waited.IndexOfId(6));
    check(portal.ok && passedIds(portal) == std::vector<std::uint32_t>{0, 1, 6},
          "the route takes the static portal (WT55d)");
    auto const arrivals = waited.ArrivalsOnto(0);
    check(arrivals.size() == 2 && arrivals[0].node == waited.IndexOfId(4) && arrivals[1].node == waited.IndexOfId(6) &&
              arrivals[1].fixedSeconds == 3.0f,
          "the ride and the static portal arrive (its seconds fixed): no arrival by a wait-point link on one map");
    return checks;
}

// WT70c, harness case 2: a player's jump over a crossing. The spline's height (a straight line plus the parabola of
// the amplitude) is the ballistic z = vt - gt^2/2 for a rise of 0, +1.0 and -5 yd; a rise above the apex and a gap
// past the run's reach are no player's jump
std::uint32_t JumpChecks(std::vector<std::string>& failures)
{
    using namespace TravelCrossing;
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("jump: " + what);
    };

    for (float const rise : {0.0f, 1.0f, -5.0f})
    {
        Jump jump;
        bool ok = JumpOf(rise, jump);
        float worst = 0.0f;
        for (std::uint32_t step = 0; ok && step <= 20; ++step)
        {
            float const t = jump.seconds * static_cast<float>(step) / 20.0f;
            float const ballistic = JUMP_SPEED * t - JUMP_GRAVITY * t * t / 2.0f;
            worst = std::max(worst, std::fabs(JumpHeight(jump, rise, t) - ballistic));
        }
        check(ok && worst < 0.001f && std::fabs(JumpHeight(jump, rise, jump.seconds) - rise) < 0.001f &&
                  std::fabs(jump.amplitude - JUMP_GRAVITY * jump.seconds * jump.seconds / 8.0f) < 0.0001f,
              "a rise of " + std::to_string(rise) + " yd flies as z = vt - gt^2/2 (off by " + std::to_string(worst) +
                  " yd)");
    }
    Jump level;
    Jump up;
    Jump down;
    Jump drop;
    Jump over;
    check(JumpOf(0.0f, level) && std::fabs(level.seconds - 0.825f) < 0.005f &&
              std::fabs(JumpHeight(level, 0.0f, level.seconds / 2.0f) - JumpApex()) < 0.001f &&
              std::fabs(JumpApex() - 1.642f) < 0.005f,
          "a level jump lasts 0.83 s and peaks at the apex, 1.64 yd");
    check(JumpOf(1.0f, up) && std::fabs(up.seconds - 0.671f) < 0.005f && JumpOf(-5.0f, down) &&
              std::fabs(down.seconds - 1.243f) < 0.005f && JumpOf(-10.0f, drop) &&
              std::fabs(drop.seconds - 1.511f) < 0.005f,
          "a jump up 1 yd lasts 0.67 s, down 5 yd 1.24 s, down 10 yd 1.51 s");
    check(!JumpOf(1.7f, over) && JumpOf(1.64f, over), "a rise of 1.7 yd is above the apex, 1.64 yd is not");
    check(IsPlayerJump(0.0f, 5.7f) && !IsPlayerJump(0.0f, 5.9f) && IsPlayerJump(1.64f, 2.9f) &&
              !IsPlayerJump(1.64f, 3.3f) && !IsPlayerJump(1.7f, 0.5f) && IsPlayerJump(-5.0f, 8.0f),
          "the run carries a level jump 5.8 yd, one to the apex 2.9 yd, a drop further");
    Row row;
    row.rise = 2.0f;
    check(RiseOf(row, Direction::Board) == 2.0f && RiseOf(row, Direction::Leave) == -2.0f &&
              EventAmount(3, Direction::Leave, 2) == 312 && EventAmount(0, Direction::Board, 1) == 1,
          "a row's rise is the deck's above the dock: leaving jumps down it; an event's amount names the row");
    return checks;
}

// WT70c, harness case 16: the loader's rules on a hand-made graph. The stop records and their rows (a jump no player
// makes and a fourth row are not loaded and counted); a ride link meets its two stops; a link without a stop, without
// a boarding or a leaving row, and one whose two ends are stops of different cars are left out and counted; the route
// carries the two records
std::uint32_t CrossingChecks(std::vector<std::string>& failures)
{
    using namespace TravelCrossing;
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, char const* what)
    {
        ++checks;
        if (!ok)
            failures.push_back(std::string("crossings: ") + what);
    };

    constexpr std::uint32_t SHIP = 100;        // boards at node 1, leaves at node 2; no way back
    constexpr std::uint32_t NO_LEAVING = 200;  // boards at node 3, no leaving row at node 4
    constexpr std::uint32_t LIFT = 300;        // cars 7 and 8 at different ends; cars 9 and 10 both between 7 and 8
    constexpr std::uint32_t UNKNOWN = 400;     // no crossing at all
    constexpr std::uint32_t FAR_OFF = 500;     // a stop 3.5 yd from its node
    TravelGraphBuilder builder;
    // Nodes 20000 yd apart on a line (a ride beats the walk), node 9 the wait point of node 7
    for (std::uint32_t id = 1; id <= 8; ++id)
        builder.AddNode(id, "n", 0, 20000.0f * static_cast<float>(id), 0.0f, 0.0f);
    builder.AddNode(9, "wait", 0, 20000.0f * 7.0f - 30.0f, 0.0f, 0.0f);
    auto const ride = [&builder](std::uint32_t from, std::uint32_t to, std::uint32_t object)
    {
        TravelGraphBuilder::LinkRow row = Walk(from, to, 3);
        row.object = object;
        row.distance = object ? 0.1f : 30.0f;
        row.periodMs = object ? 240000 : 0;
        builder.AddLink(row);
    };
    // A crossing row of a stop at node `node`, `off` yards beside it
    auto const crossing = [&builder](std::uint32_t entry, std::uint32_t guid, std::uint32_t stop, std::uint32_t node,
                                     float off, Direction direction, std::uint32_t seq, Kind kind = Kind::Walk,
                                     float gap = 1.0f, float rise = 0.0f)
    {
        TravelGraphBuilder::CrossingRow row;
        row.entry = entry;
        row.guid = guid;
        row.stop = stop;
        row.x = 20000.0f * static_cast<float>(node);
        row.y = off;
        row.o = 1.0f;
        row.direction = static_cast<std::uint32_t>(direction);
        row.seq = seq;
        row.kind = static_cast<std::uint32_t>(kind);
        row.dock = {row.x, off + 5.0f, static_cast<float>(seq)};
        row.deck = {1.0f, 2.0f, 3.0f};
        row.gap = gap;
        row.rise = rise;
        builder.AddCrossing(row);
    };

    // The lift first and the ship's rows against their seq order: the builder sorts by the table's key
    for (std::uint32_t const car : {10u, 9u})
        for (std::uint32_t stop = 0; stop < 2; ++stop)
            for (Direction const direction : {Direction::Board, Direction::Leave})
                crossing(LIFT, car, stop, 7 + stop, car == 9 ? 2.0f : 0.5f, direction, 0);
    crossing(LIFT, 7, 0, 5, 0.0f, Direction::Board, 0);
    crossing(LIFT, 7, 1, 1, 9000.0f, Direction::Leave, 0);
    crossing(LIFT, 8, 0, 6, 0.0f, Direction::Leave, 0);
    crossing(LIFT, 8, 1, 2, 9000.0f, Direction::Board, 0);
    // The ship's from-stop, 2 yd beside node 1. Boarding: seq 0 a jump up 1.7 yd (refused), seq 1 a level jump of
    // 6 yd (refused), seq 2 a jump up 1 yd, seq 3 a walk, seq 4 a jump down, seq 5 a walk (the fourth kept: over 3).
    // Leaving: a jump whose deck lies 1.7 yd above the dock (a drop: kept) and one 1.7 yd below it (refused)
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Board, 5);
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Board, 4, Kind::Jump, 2.0f, -3.0f);
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Board, 3);
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Board, 2, Kind::Jump, 2.0f, 1.0f);
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Board, 1, Kind::Jump, 6.0f, 0.0f);
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Board, 0, Kind::Jump, 1.0f, 1.7f);
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Leave, 0, Kind::Jump, 1.0f, 1.7f);
    crossing(SHIP, 0, 0, 1, 2.0f, Direction::Leave, 1, Kind::Jump, 1.0f, -1.7f);
    crossing(SHIP, 0, 1, 2, 0.0f, Direction::Leave, 0);
    crossing(NO_LEAVING, 0, 0, 3, 0.0f, Direction::Board, 0);
    crossing(NO_LEAVING, 0, 1, 4, 0.0f, Direction::Board, 0);
    crossing(FAR_OFF, 0, 0, 1, 3.5f, Direction::Board, 0);
    crossing(FAR_OFF, 0, 1, 2, 0.0f, Direction::Leave, 0);

    ride(1, 2, SHIP);        // kept
    ride(2, 1, SHIP);        // no boarding row at node 2's stop
    ride(3, 4, NO_LEAVING);  // no leaving row at node 4's stop
    ride(5, 6, LIFT);        // car 7 stands at node 5, car 8 at node 6: no pair of one car
    ride(7, 8, LIFT);        // kept: cars 9 and 10 both stop at 7 and 8, car 10 nearer
    ride(1, 3, UNKNOWN);     // no stop record of the entry
    ride(1, 2, FAR_OFF);     // the from-stop lies 3.5 yd from node 1
    ride(9, 7, 0);           // the wait point of node 7
    builder.AddLink(Walk(8, 1));
    std::string error;
    check(builder.EndLinks(error), "a graph with crossings ends its links");
    builder.AddPoint(8, 1, 0, 0, 0.0f, 0.0f, 0.0f);
    TravelGraph graph;
    check(builder.Finish(graph, error), "a graph with crossings finishes");
    graph.Publish(0, 0);

    TravelCrossingStats const& stats = graph.Stats().crossings;
    Index const& index = graph.Crossings();
    check(stats.rows == 21 && stats.stops == 14 && stats.vessels == 7 && stats.noPlayerJump == 3 &&
              stats.overThree == 1 && !stats.otherDisplay && index.Size() == 14,
          "the rows not loaded are counted: three jumps no player makes, one row over 3");
    check(stats.ridesKept == 2 && stats.ridesLeftOut == 5 && stats.ridesWithoutWait == 1 &&
              graph.Stats().linksByType[3] == 3 && !graph.Stats().skippedLinks,
          "two rides kept (one without a wait node), five left out and not counted as skipped links");
    check(CrossingLoadLine(stats) ==
              "crossings: 21 rows at 14 stops of 7 vessels (0 other display, 3 no player jump, "
              "1 over 3); rides: 2 kept, 5 left out for no crossing, 1 without a wait node",
          "the load line");

    std::span<Stop const> const ship = index.StopsOf(SHIP, 0);
    bool shipRows = ship.size() == 2 && ship[0].stop == 0 && ship[0].boardCount == 3 && ship[0].leaveCount == 1 &&
                    ship[1].boardCount == 0 && ship[1].leaveCount == 1 && !ship[0].hasWindow;
    if (shipRows)
    {
        std::span<Row const> const board = ship[0].Rows(Direction::Board);
        shipRows = board.size() == 3 && board[0].seq == 2 && board[0].kind == Kind::Jump && board[1].seq == 3 &&
                   board[1].kind == Kind::Walk && board[2].seq == 4 && board[2].dock.z == 4.0f &&
                   board[2].deck.z == 3.0f && ship[0].Rows(Direction::Leave)[0].seq == 0 && ship[0].o == 1.0f;
    }
    check(shipRows, "a stop keeps up to 3 rows per direction in seq order, a refused jump takes no place");
    check(index.StopsOf(LIFT).size() == 8 && index.StopsOf(LIFT, 9).size() == 2 && index.StopsOf(LIFT, 11).empty() &&
              index.StopsOf(UNKNOWN).empty() && !index.At(NO_STOP) && !index.At(14) && index.At(0) &&
              index.At(0)->entry == SHIP && index.IndexOf(*index.At(5)) == 5,
          "the index finds an entry's stops, one car's stops and a record by its index");
    Stop const* const stoodAt = index.StopAt(LIFT, 10, [](Stop const& stop) { return stop.stop == 1; });
    check(stoodAt && stoodAt->guid == 10 && stoodAt->stop == 1 &&
              !index.StopAt(LIFT, 10, [](Stop const&) { return false; }),
          "the stop a car stands at, by the caller's pose test");

    TravelGraphLink const* shipRide = nullptr;
    TravelGraphLink const* liftRide = nullptr;
    for (TravelGraphLink const& link : graph.LinksOf(graph.IndexOfId(1)))
        if (link.object == SHIP)
            shipRide = &link;
    for (TravelGraphLink const& link : graph.LinksOf(graph.IndexOfId(7)))
        if (link.object == LIFT)
            liftRide = &link;
    Stop const* const shipFrom = shipRide ? index.At(shipRide->crossFrom) : nullptr;
    Stop const* const shipTo = shipRide ? index.At(shipRide->crossTo) : nullptr;
    check(shipFrom && shipTo && shipFrom->entry == SHIP && shipFrom->stop == 0 && shipTo->entry == SHIP &&
              shipTo->stop == 1,
          "a ride link meets its two stops (the from-stop 2 yd beside its node)");
    Stop const* const liftFrom = liftRide ? index.At(liftRide->crossFrom) : nullptr;
    Stop const* const liftTo = liftRide ? index.At(liftRide->crossTo) : nullptr;
    check(liftFrom && liftTo && liftFrom->guid == 10 && liftTo->guid == 10 && liftFrom->stop == 0 && liftTo->stop == 1,
          "among several cars the pair with the smallest sum");
    bool walksClean = true;
    for (std::uint32_t node = 0; node < graph.NodeCount(); ++node)
        for (TravelGraphLink const& link : graph.LinksOf(node))
            if (!(link.type == TravelLinkType::Transport && link.object))
                walksClean = walksClean && link.crossFrom == NO_STOP && link.crossTo == NO_STOP;
    check(walksClean, "a link that is no ride carries no stop record");

    auto const leftOut = [&graph](std::uint32_t entry, std::uint32_t fromId, TravelRideGap gap, std::uint32_t guid)
    {
        for (TravelRideLeftOut const& out : graph.RidesLeftOut())
            if (out.entry == entry && out.fromId == fromId)
                return out.gap == gap && out.guid == guid;
        return false;
    };
    check(graph.RidesLeftOut().size() == 5 && leftOut(SHIP, 2, TravelRideGap::BoardRow, 0) &&
              leftOut(NO_LEAVING, 3, TravelRideGap::LeaveRow, 0),
          "a link without a boarding row or without a leaving row is left out");
    check(leftOut(LIFT, 5, TravelRideGap::ToStop, 7), "a link whose two ends are stops of different cars is left out");
    check(leftOut(UNKNOWN, 1, TravelRideGap::FromStop, 0) && leftOut(FAR_OFF, 1, TravelRideGap::FromStop, 0),
          "a link without a stop record within 3 yd of its from node is left out");
    check(RideLeftOutLine(graph.RidesLeftOut()[0]) ==
              "ride left out: entry 100 guid 0 nodes 2 -> 1 (no boarding row at the from-stop)",
          "a ride left out has its line");

    TravelRoute::Result const route = RouteBetween(graph, graph.IndexOfId(1), graph.IndexOfId(2));
    TravelRoute::Leg const* rideLeg = nullptr;
    for (TravelRoute::Leg const& leg : route.legs)
        if (leg.type == TravelRoute::LegType::Transport)
            rideLeg = &leg;
    check(route.ok && rideLeg && shipRide && rideLeg->object == SHIP && rideLeg->crossFrom == shipRide->crossFrom &&
              rideLeg->crossTo == shipRide->crossTo && rideLeg->crossFrom != NO_STOP,
          "the route's transport leg carries the ride's two stop records");
    TravelRoute::Leg const walk;
    check(walk.crossFrom == NO_STOP && walk.crossTo == NO_STOP, "a leg without a ride carries none");
    return checks;
}

// GP8: a tier's closed places. A synthetic zone stands in for the engine's area lookup, which the server's loader asks
// on the world thread (the real zones are proven live by global progression GP11): on map 530 the Isle of Quel'Danas
// east of x 11500, the blood elf and draenei lands south of y -4000, Outland elsewhere. Every other map: no zone
constexpr std::uint32_t OUTLAND_MAP = 530;
constexpr std::uint32_t NORTHREND_MAP = 571;
constexpr std::uint32_t HELLFIRE = 3483;
constexpr std::uint32_t ISLE = 4080;
constexpr std::uint32_t EVERSONG = 3430;
constexpr std::uint32_t AZUREMYST = 3524;

std::uint32_t TestZone(TravelGraphNode const& node)
{
    if (node.mapId != OUTLAND_MAP)
        return 0;
    if (node.x > 11500.0f)
        return ISLE;
    if (node.y < -4000.0f)
        return node.x > 0.0f ? EVERSONG : AZUREMYST;
    return HELLFIRE;
}

// Tier 1 as global progression closes it (GP2): Northrend, the four later raids of the old world, every dungeon and
// raid of the two later expansions (the module takes them from the map store), Outland's zones and the Isle, and the
// four ships and zeppelins to Northrend. Its quests and loot do not touch the graph
ContentLocks::LockSet TierOne()
{
    ContentLocks::LockSet set;
    set.tier = 1;
    set.maps = {NORTHREND_MAP, 469, 309, 509, 531, 269, 532, 534, 540, 542, 543, 544, 545, 546, 547, 548, 550, 552,
                553,           554, 555, 556, 557, 558, 560, 564, 565, 568, 580, 585, 533, 574, 575, 576, 578, 595,
                599,           600, 601, 602, 603, 604, 608, 615, 616, 619, 624, 631, 632, 649, 650, 658, 668, 724};
    for (std::uint32_t const zone : {HELLFIRE, 3518u, 3519u, 3520u, 3521u, 3522u, 3523u, 3703u, 3917u, ISLE})
        set.CloseZone(OUTLAND_MAP, zone);
    set.transports = {181688, 181689, 186238, 190536};
    return set;
}

// The route search for a level-60 Alliance bot from one place to another (positions; no flight is known offline)
TravelRoute::Result RouteAt60(TravelGraph const& graph, std::uint32_t from, std::uint32_t to)
{
    TravelGraphNode const& a = graph.GetNode(from);
    TravelGraphNode const& b = graph.GetNode(to);
    TravelRoute::Request request;
    request.snapshot.position = {a.mapId, a.x, a.y, a.z};
    request.snapshot.team = 0;
    request.snapshot.level = 60;
    request.snapshot.money = 2000000000u;
    request.snapshot.allowTransport = true;
    request.goal = {b.mapId, b.x, b.y, b.z};
    return TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, {});
}

// The builder's lock rules on a hand-made graph: an empty set changes nothing; a closed node keeps no link, a portal
// over a closed trigger goes, and the points of a closed link go with it (no orphans)
std::uint32_t LockBuilderChecks(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, char const* what)
    {
        ++checks;
        if (!ok)
            failures.push_back(std::string("locks: ") + what);
    };
    auto const build = [](ContentLocks::LockSet const& locks, TravelGraph& graph)
    {
        std::string error;
        TravelGraphBuilder builder;
        builder.SetLocks(locks, [](TravelGraphNode const& node) { return node.x > 100.0f ? HELLFIRE : EVERSONG; });
        builder.AddNode(1, "open", OUTLAND_MAP, 0.0f, 0.0f, 0.0f);
        builder.AddNode(2, "open too", OUTLAND_MAP, 70.0f, 0.0f, 0.0f);
        builder.AddNode(3, "closed zone", OUTLAND_MAP, 140.0f, 0.0f, 0.0f);
        builder.AddNode(4, "closed map", NORTHREND_MAP, 0.0f, 0.0f, 0.0f);
        builder.AddLink(Walk(1, 2));
        builder.AddLink(Walk(2, 1));
        builder.AddLink(Walk(2, 3));
        builder.AddLink(Walk(3, 2));
        TravelGraphBuilder::LinkRow portal = Walk(1, 4, static_cast<std::uint32_t>(TravelLinkType::Portal));
        portal.object = 7;
        builder.AddLink(portal);
        TravelGraphBuilder::LinkRow closedTrigger = Walk(2, 1, static_cast<std::uint32_t>(TravelLinkType::Portal));
        closedTrigger.object = 8;
        builder.AddLink(closedTrigger);
        bool ok = builder.EndLinks(error);
        builder.AddPoint(1, 2, 0, OUTLAND_MAP, 0.0f, 0.0f, 0.0f);
        builder.AddPoint(1, 2, 1, OUTLAND_MAP, 70.0f, 0.0f, 0.0f);
        builder.AddPoint(2, 3, 0, OUTLAND_MAP, 70.0f, 0.0f, 0.0f);
        builder.AddPoint(2, 3, 1, OUTLAND_MAP, 140.0f, 0.0f, 0.0f);
        ok = builder.Finish(graph, error) && ok;
        graph.Publish(0, 0);
        return ok;
    };

    TravelGraph open;
    check(build({}, open), "a small graph without locks builds");
    check(open.Stats().links == 6 && !open.Stats().lockedLinks && !open.Stats().lockedNodes &&
              !open.Stats().orphanPoints && open.Stats().points == 4,
          "an empty set keeps every link and point");

    ContentLocks::LockSet locks;
    locks.maps.insert(NORTHREND_MAP);
    locks.CloseZone(OUTLAND_MAP, HELLFIRE);
    locks.triggers.insert(8);
    TravelGraph closed;
    check(build(locks, closed), "a small graph with locks builds");
    TravelGraphStats const& stats = closed.Stats();
    check(stats.links == 2 && stats.lockedLinks == 4 && stats.lockedNodes == 2,
          "a closed zone, a closed map and a closed trigger leave two links of six");
    check(!stats.orphanPoints && stats.points == 2, "the points of a closed link go with it");
    check(closed.LinksOf(closed.IndexOfId(3)).empty() && closed.LinksOf(closed.IndexOfId(4)).empty() &&
              closed.NodeCount() == 4,
          "the closed nodes stay, without links");
    return checks;
}

// GP41: tier 2's closed area, the land behind the Gate of Ahn'Qiraj (a box of Kalimdor south of the gate, as the
// module fills it). A node in the box keeps no link; the wall's node just north of the gate and one west of the box
// (y 700, where spawns stand) keep theirs. The empty set keeps every link
ContentLocks::LockSet TierTwo()
{
    ContentLocks::LockSet set;
    set.tier = 2;
    set.areas.push_back({1, -9800.0f, -8130.0f, 1000.0f, 2600.0f});
    set.spells = {28596, 29356};
    return set;
}

std::uint32_t AreaBuilderChecks(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, char const* what)
    {
        ++checks;
        if (!ok)
            failures.push_back(std::string("area locks: ") + what);
    };
    auto const build = [](ContentLocks::LockSet const& locks, TravelGraph& graph)
    {
        std::string error;
        TravelGraphBuilder builder;
        builder.SetLocks(locks, {});
        std::array<std::array<float, 2>, 5> const at = {
            {{}, {-8500.0f, 1525.0f}, {-8106.0f, 1619.0f}, {-8500.0f, 700.0f}, {-8130.0f, 1525.0f}}};
        builder.AddNode(1, "behind the gate", 1, at[1][0], at[1][1], 0.0f);
        builder.AddNode(2, "the wall", 1, at[2][0], at[2][1], 0.0f);
        builder.AddNode(3, "west of the box", 1, at[3][0], at[3][1], 0.0f);
        builder.AddNode(4, "the gate itself", 1, at[4][0], at[4][1], 0.0f);
        builder.AddLink(Walk(1, 2));
        builder.AddLink(Walk(2, 1));
        builder.AddLink(Walk(2, 3));
        builder.AddLink(Walk(3, 2));
        builder.AddLink(Walk(3, 1));
        builder.AddLink(Walk(2, 4));
        bool ok = builder.EndLinks(error);
        std::pair<std::uint32_t, std::uint32_t> const links[] = {{1, 2}, {2, 1}, {2, 3}, {2, 4}, {3, 1}, {3, 2}};
        for (auto const& [from, to] : links)
        {
            builder.AddPoint(from, to, 0, 1, at[from][0], at[from][1], 0.0f);
            builder.AddPoint(from, to, 1, 1, at[to][0], at[to][1], 0.0f);
        }
        ok = builder.Finish(graph, error) && ok;
        graph.Publish(0, 0);
        return ok;
    };

    TravelGraph open;
    check(build({}, open), "a small graph without locks builds");
    check(open.Stats().links == 6 && !open.Stats().lockedLinks && !open.Stats().lockedNodes,
          "an empty set keeps every link");

    ContentLocks::LockSet const tier = TierTwo();
    check(!tier.Empty() && tier.InClosedArea(1, -8500.0f, 1525.0f) && !tier.InClosedArea(1, -8130.0f, 1525.0f) &&
              !tier.InClosedArea(1, -8500.0f, 700.0f) && !tier.InClosedArea(0, -8500.0f, 1525.0f),
          "the box holds the land behind the gate, not the gate, the land west of it or another map");
    TravelGraph closed;
    check(build(tier, closed), "a small graph with the closed area builds");
    TravelGraphStats const& stats = closed.Stats();
    check(stats.links == 3 && stats.lockedLinks == 3 && stats.lockedNodes == 1,
          "the node behind the gate loses its three links; the other three stay");
    check(closed.LinksOf(closed.IndexOfId(1)).empty() && !closed.LinksOf(closed.IndexOfId(2)).empty() &&
              !closed.LinksOf(closed.IndexOfId(3)).empty(),
          "behind the gate no link; the wall and the land west of the box keep theirs");
    return checks;
}

// Tier 1 on the shipped graph, against the graph without locks (open)
std::uint32_t LockChecks(std::filesystem::path const& root, std::filesystem::path const& graphDir,
                         TravelGraph const& open, std::vector<std::string>& failures, std::vector<std::string>& notes)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back("tier 1: " + what);
        return ok;
    };

    ContentLocks::LockSet const tier = TierOne();
    auto const nodeOpen = [&tier](TravelGraphNode const& node)
    { return tier.Open(node.mapId, tier.HasClosedZones(node.mapId) ? TestZone(node) : 0); };

    // The test zone against the nodes' own names on map 530
    char const* const closedWords[] = {"Hellfire",    "Nagrand",     "Terokkar",  "Shadowmoon",  "Zangarmarsh",
                                       "Blades Edge", "Netherstorm", "Shattrath", "Isle of Quel"};
    char const* const openWords[] = {"Eversong", "Ghostlands", "Silvermoon", "Azuremyst", "Bloodmyst"};
    std::uint32_t named = 0;
    std::uint32_t misnamed = 0;
    std::string firstMisnamed;
    for (std::uint32_t index = 0; index < open.NodeCount(); ++index)
    {
        TravelGraphNode const& node = open.GetNode(index);
        if (node.mapId != OUTLAND_MAP)
            continue;
        std::string_view const name = open.GetName(index);
        if (name.find(" Portal to ") != std::string_view::npos)
            continue;  // a portal's far end bears the name of the place it comes from
        for (char const* word : closedWords)
            if (name.rfind(word, 0) == 0)
            {
                ++named;
                misnamed += nodeOpen(node) ? 1 : 0;
                if (nodeOpen(node) && firstMisnamed.empty())
                    firstMisnamed = std::string(name) + " " + std::to_string(node.x) + " " + std::to_string(node.y);
            }
        for (char const* word : openWords)
            if (name.rfind(word, 0) == 0)
            {
                ++named;
                misnamed += nodeOpen(node) ? 0 : 1;
                if (!nodeOpen(node) && firstMisnamed.empty())
                    firstMisnamed = std::string(name) + " " + std::to_string(node.x) + " " + std::to_string(node.y);
            }
    }
    check(named > 100 && !misnamed, "the test zone agrees with " + std::to_string(named) + " named nodes on map 530 (" +
                                        std::to_string(misnamed) + " disagree, first: " + firstMisnamed + ")");

    TravelGraph graph;
    TravelGraphSql::LoadInfo info;
    std::string error;
    if (!check(TravelGraphSql::Load(root, {}, graph, info, error, graphDir, tier, TestZone),
               "the graph builds: " + error))
        return checks;
    TravelGraphStats const& stats = graph.Stats();
    TravelGraphStats const& before = open.Stats();
    check(!before.lockedLinks && !before.lockedNodes, "the graph without locks closes nothing");
    check(stats.nodes == before.nodes && stats.lockedNodes > 0 && stats.lockedLinks > 0 &&
              stats.orphanPoints == before.orphanPoints && stats.skippedLinks == before.skippedLinks,
          "every node stays; the points of the closed links go with them (" + std::to_string(stats.lockedNodes) +
              " nodes closed, " + std::to_string(stats.lockedLinks) + " links left out)");

    // No link into, out of or inside a closed place, none over a closed vessel or trigger
    using Key = std::tuple<std::uint32_t, std::uint32_t, std::uint8_t, std::uint32_t>;
    auto const keyOf = [](TravelGraph const& g, TravelGraphLink const& link)
    { return Key{g.GetNode(link.from).id, g.GetNode(link.to).id, static_cast<std::uint8_t>(link.type), link.object}; };
    auto const linkOpen = [&tier, &nodeOpen](TravelGraph const& g, TravelGraphLink const& link)
    {
        if (link.type == TravelLinkType::Transport && link.object && !tier.TransportOpen(link.object))
            return false;
        if (link.type == TravelLinkType::Portal && !tier.TriggerOpen(link.object))
            return false;
        return nodeOpen(g.GetNode(link.from)) && nodeOpen(g.GetNode(link.to));
    };
    std::set<Key> kept;
    std::uint32_t closedKept = 0;
    for (std::uint32_t node = 0; node < graph.NodeCount(); ++node)
        for (TravelGraphLink const& link : graph.LinksOf(node))
        {
            kept.insert(keyOf(graph, link));
            closedKept += linkOpen(graph, link) ? 0 : 1;
        }
    check(!closedKept, std::to_string(closedKept) + " links touch a closed place");

    // Every other link stays, the blood elf and draenei lands' among them, and the ways between them and the old world
    std::uint32_t openLinks = 0;
    std::uint32_t lost = 0;
    std::uint32_t landsLinks = 0;
    std::uint32_t landsLost = 0;
    std::uint32_t oldWorldWays = 0;
    std::uint32_t dropped = 0;
    std::uint32_t intoOutland = 0;
    std::uint32_t closedRides = 0;
    for (std::uint32_t node = 0; node < open.NodeCount(); ++node)
        for (TravelGraphLink const& link : open.LinksOf(node))
        {
            TravelGraphNode const& from = open.GetNode(link.from);
            TravelGraphNode const& to = open.GetNode(link.to);
            if (!linkOpen(open, link))
            {
                ++dropped;
                intoOutland += from.mapId != OUTLAND_MAP && to.mapId == OUTLAND_MAP && !nodeOpen(to) ? 1 : 0;
                closedRides += link.type == TravelLinkType::Transport && !tier.TransportOpen(link.object) ? 1 : 0;
                continue;
            }
            bool const has = kept.count(keyOf(open, link)) != 0;
            ++openLinks;
            lost += has ? 0 : 1;
            if (from.mapId == OUTLAND_MAP || to.mapId == OUTLAND_MAP)
            {
                ++landsLinks;
                landsLost += has ? 0 : 1;
                oldWorldWays += has && from.mapId != to.mapId ? 1 : 0;
            }
        }
    check(!lost && openLinks == stats.links, std::to_string(lost) + " of " + std::to_string(openLinks) +
                                                 " open links lost (" + std::to_string(stats.links) + " kept)");
    check(landsLinks > 100 && !landsLost, "the blood elf and draenei lands keep their " + std::to_string(landsLinks) +
                                              " links (" + std::to_string(landsLost) + " lost)");
    check(oldWorldWays > 0, "a way between the blood elf or draenei lands and another map stays");
    check(dropped + stats.links == before.links && dropped <= stats.lockedLinks && intoOutland > 0 && closedRides > 0,
          "the ways into Outland (" + std::to_string(intoOutland) + ") and the rides to Northrend (" +
              std::to_string(closedRides) + ") are among the " + std::to_string(dropped) + " links left out (" +
              std::to_string(stats.lockedLinks) + " link rows)");

    // A level-60 bot in the Blasted Lands and in Stormwind Harbor: routes to Outland and Northrend without locks, none
    // with tier 1; open goals still have one, and no leg of it passes a closed place
    struct Place
    {
        char const* name;
        std::uint32_t mapId;
        float x;
        float y;
    };
    Place const blasted = {"Nethergarde Keep flightMaster", 0, -11110.0f, -3437.0f};
    Place const harbor = {"Stormwind Harbor", 0, -8364.0f, 1228.0f};
    Place const hellfire = {"Honor Hold flightMaster", OUTLAND_MAP, -666.0f, 2715.0f};
    Place const northrend = {"Valiance Keep flightMaster", NORTHREND_MAP, 2273.0f, 5172.0f};
    Place const stormwind = {"Stormwind City innkeeper", 0, -8867.8f, 673.7f};
    Place const darnassus = {"Darnassus", 1, 9947.0f, 2482.0f};
    auto const find = [](TravelGraph const& g, Place const& place)
    { return g.FindNear(place.name, place.mapId, place.x, place.y); };
    struct Case
    {
        Place from;
        Place to;
        bool closed;
    };
    Case const cases[] = {{blasted, hellfire, true}, {blasted, northrend, true},  {harbor, hellfire, true},
                          {harbor, northrend, true}, {blasted, stormwind, false}, {darnassus, stormwind, false}};
    for (Case const& route : cases)
    {
        std::string const label = std::string(route.from.name) + " -> " + route.to.name;
        std::uint32_t const from = find(graph, route.from);
        std::uint32_t const to = find(graph, route.to);
        if (!check(from != TravelGraph::NO_NODE && to != TravelGraph::NO_NODE && find(open, route.from) == from &&
                       find(open, route.to) == to,
                   label + ": places not found"))
            continue;
        TravelRoute::Result const without = RouteAt60(open, from, to);
        TravelRoute::Result const with = RouteAt60(graph, from, to);
        check(without.ok, label + ": no route without locks");
        if (route.closed)
        {
            check(!with.ok, label + ": a route with tier 1");
            continue;
        }
        bool clean = with.ok;
        for (TravelRoute::Leg const& leg : with.legs)
            for (std::uint32_t const node : leg.nodes)
                clean = clean && nodeOpen(graph.GetNode(node));
        check(clean, label + ": no clean route with tier 1");
        notes.push_back("tier 1: " + label + ": " + std::to_string(static_cast<int>(with.totalSeconds)) + " s (" +
                        std::to_string(static_cast<int>(without.totalSeconds)) + " s without locks)");
    }
    return checks;
}

// The node kind and the graph round (pathing PA117b): the builder maps the column's words, an unknown word and a
// missing column load as `old`; the SQL reader takes the ninth value and the round row of a graph build's node file
// (and not as a node row), and a file without either loads every node as `old` with no round
std::uint32_t KindChecks(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, char const* what)
    {
        ++checks;
        if (!ok)
            failures.push_back(std::string("kinds: ") + what);
    };

    std::string error;
    TravelGraphBuilder builder;
    builder.AddNode(1, "Target trainer 3", 0, 0.0f, 0.0f, 0.0f, 1, "npc");
    builder.AddNode(2, "Quest a", 0, 70.0f, 0.0f, 0.0f, -1, "quest");
    builder.AddNode(3, "Scaffold Cars", 0, 140.0f, 0.0f, 0.0f, 1, "lift");
    builder.AddNode(4, "n", 0, 210.0f, 0.0f, 0.0f, 0, "nonsense");
    builder.AddNode(5, "n", 0, 280.0f, 0.0f, 0.0f);
    builder.SetRound("merged-test");
    builder.AddLink(Walk(1, 2));
    check(builder.EndLinks(error), "a graph with kinds ends its links");
    builder.AddPoint(1, 2, 0, 0, 0.0f, 0.0f, 0.0f);
    TravelGraph graph;
    check(builder.Finish(graph, error), "a graph with kinds finishes");
    graph.Publish(0, 0);
    TravelGraphStats const& stats = graph.Stats();
    auto const kindOf = [&graph](std::uint32_t id) { return graph.GetNode(graph.IndexOfId(id)).kind; };
    check(kindOf(1) == TravelNodeKind::Npc && kindOf(2) == TravelNodeKind::Quest && kindOf(3) == TravelNodeKind::Lift,
          "the column's words name their kinds");
    check(kindOf(4) == TravelNodeKind::Old && kindOf(5) == TravelNodeKind::Old && stats.unknownNodeKinds == 1,
          "an unknown word and a missing column load as old; the unknown word is counted");
    check(stats.nodesByKind[0] == 2 && stats.nodesByKind[1] == 1 && stats.nodesByKind[3] == 1 &&
              stats.nodesByKind[8] == 1,
          "nodes counted by kind");
    check(graph.GetNode(graph.IndexOfId(1)).outdoor == 1 && graph.GetNode(graph.IndexOfId(4)).outdoor == 0,
          "the outdoor flag stays beside the kind");
    check(NodeKindsLine(stats, graph.RoundName()) ==
              "travel graph kinds: old 2, quest 1, hub 0, npc 1, natural 0, road 0, flight 0, transport 0, lift 1; "
              "round merged-test",
          "the kinds line and the round");
    check(NodeKindsLine(stats, "").find("; round -") != std::string::npos, "no round reads as -");
    for (std::size_t index = 0; index < TRAVEL_NODE_KINDS; ++index)
    {
        TravelNodeKind kind = TravelNodeKind::Lift;
        check(ParseTravelNodeKind(TRAVEL_NODE_KIND_WORDS[index], kind) && static_cast<std::size_t>(kind) == index,
              "every word parses to its own kind");
    }

    // Two graph directories of three files: a graph build's node file with the kind and the round row, and one with
    // neither (the landed builds)
    std::filesystem::path const dir =
        std::filesystem::temp_directory_path() /
        ("travel-graph-kinds-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto const write = [](std::filesystem::path const& file, std::string const& text)
    {
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    };
    std::string const links =
        "DELETE FROM `playerbots_travelnode_link`;\n"
        "INSERT INTO `playerbots_travelnode_link` (`node_id`, `to_node_id`, `type`, `object`, "
        "`distance`, `swim_distance`, `extra_cost`, `calculated`) VALUES\n"
        "(1,2,1,0,70,0,0,1),\n(2,1,1,0,70,0,0,1);\n";
    std::string const points =
        "DELETE FROM `playerbots_travelnode_path`;\n"
        "INSERT INTO `playerbots_travelnode_path` (`node_id`, `to_node_id`, `nr`, `map_id`, "
        "`x`, `y`, `z`) VALUES\n(1,2,0,0,0,0,0),\n(2,1,0,0,70,0,0);\n";
    for (bool const kinded : {true, false})
    {
        std::filesystem::path const graphDir = dir / (kinded ? "kinded" : "plain");
        std::string nodes =
            "DELETE FROM `playerbots_travelnode`;\nINSERT INTO `playerbots_travelnode` (`id`, `name`, "
            "`map_id`, `x`, `y`, `z`, `linked`, `outdoor`";
        nodes += kinded ? ", `kind`) VALUES\n(1,'Target vendor 7',0,0,0,0,1,1,'npc'),\n"
                          "(2,'Quest b',0,70,0,0,1,NULL,'quest');\n"
                          "DELETE FROM `playerbots_travelnode_round`;\n"
                          "INSERT INTO `playerbots_travelnode_round` (`name`) VALUES ('merged-sql');\n"
                        : ") VALUES\n(1,'Target vendor 7',0,0,0,0,1,1),\n(2,'Quest b',0,70,0,0,1,NULL);\n";
        write(graphDir / "2026_01_01_00_playerbots_travelnode_t.sql", nodes);
        write(graphDir / "2026_01_01_01_playerbots_travelnode_link_t.sql", links);
        write(graphDir / "2026_01_01_02_playerbots_travelnode_path_t.sql", points);
        TravelGraph read;
        TravelGraphSql::LoadInfo info;
        bool const loaded = TravelGraphSql::Load(".", {}, read, info, error, graphDir);
        check(loaded && info.rows[0] == 2, kinded ? "a kinded node file loads two nodes (the round row is none)"
                                                  : "a node file without the kind loads two nodes");
        if (!loaded)
            continue;
        TravelNodeKind const first = read.GetNode(read.IndexOfId(1)).kind;
        TravelNodeKind const second = read.GetNode(read.IndexOfId(2)).kind;
        if (kinded)
            check(first == TravelNodeKind::Npc && second == TravelNodeKind::Quest && read.RoundName() == "merged-sql" &&
                      !read.Stats().unknownNodeKinds,
                  "the SQL reader takes the ninth value as the kind and the round row as the round");
        else
            check(first == TravelNodeKind::Old && second == TravelNodeKind::Old && read.RoundName().empty() &&
                      read.Stats().nodesByKind[0] == 2,
                  "without the column every node is old and the round is empty");
    }
    std::error_code ignored;
    std::filesystem::remove_all(dir, ignored);
    return checks;
}

// The process's set: filled before the first read, never after
std::uint32_t ProcessChecks(std::vector<std::string>& failures)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, char const* what)
    {
        ++checks;
        if (!ok)
            failures.push_back(std::string("process locks: ") + what);
    };
    check(!ContentLocks::WasRead() && ContentLocks::Fill(TierOne()), "the fill before any read is taken");
    check(ContentLocks::Current().tier == 1 && ContentLocks::WasRead(), "a read marks the set");
    check(!ContentLocks::Fill({}) && ContentLocks::Current().tier == 1, "a fill after the first read changes nothing");
    check(!ContentLocks::Open(OUTLAND_MAP, HELLFIRE) && !ContentLocks::Open(OUTLAND_MAP, ISLE) &&
              ContentLocks::Open(OUTLAND_MAP, EVERSONG) && ContentLocks::Open(OUTLAND_MAP, 0) &&
              !ContentLocks::Open(NORTHREND_MAP, 0) && ContentLocks::Open(0, 0),
          "Open answers by map and zone; an unknown zone of an open map is open");
    return checks;
}
}  // namespace

int main(int argc, char** argv)
{
    std::filesystem::path const root = argc > 1 ? argv[1] : ".";
    std::filesystem::path const graphDir = argc > 2 ? argv[2] : "";
    TravelGraph graph;
    TravelGraphSql::LoadInfo info;
    std::string error;
    if (!TravelGraphSql::Load(root, {}, graph, info, error, graphDir))
    {
        std::cout << "travel-graph-selftest: build failed: " << error << "\n";
        return error.rfind("no shipped graph", 0) == 0 ? 2 : 1;
    }
    std::size_t const* rows = info.rows;
    std::uint32_t const loadMs = info.loadMs;

    TravelGraphStats const& stats = graph.Stats();
    std::cout << "rows read: " << rows[0] << " nodes, " << rows[1] << " links, " << rows[2] << " points\n";
    std::cout << "graph: " << stats.nodes << " nodes, " << stats.links << " links, " << stats.points << " points, "
              << static_cast<double>(stats.memoryBytes) / (1024.0 * 1024.0) << " MB, parsed in " << loadMs << " ms\n";
    std::cout << NodeKindsLine(stats, graph.RoundName()) << "\n";

    // The loader's lines (the server logs the same text; offline: no display check, no stop windows)
    std::cout << CrossingLoadLine(stats.crossings) << " (" << info.crossingRows << " table rows read)\n";
    for (TravelRideLeftOut const& ride : graph.RidesLeftOut())
        std::cout << "  " << RideLeftOutLine(ride) << "\n";

    std::vector<std::string> failures;
    std::vector<std::string> notes;
    auto const routeStart = std::chrono::steady_clock::now();
    std::uint32_t const checks = graph.Selftest(failures, notes) + BuilderChecks(failures) + JumpChecks(failures) +
                                 CrossingChecks(failures) + LockBuilderChecks(failures) + AreaBuilderChecks(failures) +
                                 LockChecks(root, graphDir, graph, failures, notes) + KindChecks(failures) +
                                 ProcessChecks(failures);
    auto const selftestMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - routeStart).count();
    for (std::string const& note : notes)
        std::cout << "  " << note << "\n";
    for (std::string const& failure : failures)
        std::cout << "FAIL: " << failure << "\n";
    std::cout << "travel-graph-selftest: " << (checks - failures.size()) << "/" << checks << " passed (checks in "
              << selftestMs << " ms)\n";
    return failures.empty() ? 0 : 1;
}
