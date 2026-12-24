/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERROUTECOSTHARNESS_H
#define _PLAYERBOT_PLANNERROUTECOSTHARNESS_H

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "GoalModelHarness.h"
#include "PlannerRouteCost.h"
#include "TravelGraph.h"

// Offline proof of the planner's route cost (planning WN1a, PlannerRouteCost.h) on the next-zone world's camps
// (GoalModelHarness.h NextZones) with a fixture graph where the line and the route disagree: Redridge's hub lies
// across water, reached only by a ship from a dock at home; no road reaches Westfall's first hub; a flight runs from
// home to Stonetalon's second hub. Each case prices a camp's hub by the cost and compares it with the route's search.
// tests/goal-model-selftest.cpp runs it
namespace Planner
{
namespace RouteCostHarness
{
using namespace Goals;
using GoalHarness::Add;
using GoalHarness::Check;
using GoalHarness::NEXT_ZONE_CAMPS;

constexpr std::uint32_t SHIP = 20808;  // the fixture's vessel entry
constexpr std::uint32_t SHIP_PERIOD_MS = 600000;
constexpr float SHIP_RIDE_SECONDS = 120.0f;
constexpr std::uint32_t HOME_TAXI = 1;  // taxi node ids of the fixture's flight
constexpr std::uint32_t S2_TAXI = 2;
constexpr std::uint32_t TAXI_PATH = 5;
constexpr std::uint32_t FARE = 100;  // copper
constexpr float CLUSTER_YARDS = 15.0f;
constexpr float SIDE_YARDS = 40.0f;           // a dock and a flight master stand this far off their camp's centre
constexpr std::uint32_t NODES_PER_CAMP = 10;  // node id: camp x 10 + 1 centre, 2-5 around it, 6 dock, 7 flight master
constexpr std::uint32_t CENTRE = 1;
constexpr std::uint32_t DOCK = 6;
constexpr std::uint32_t FLIGHT_MASTER = 7;
constexpr float MINUTES_EPSILON = 0.001f;
constexpr std::uint8_t OUTLEVELLED = 16;

inline float CampX(std::size_t camp) { return GoalHarness::BOT_X + NEXT_ZONE_CAMPS[camp].east; }

inline std::uint32_t NodeId(std::size_t camp, std::uint32_t slot)
{
    return static_cast<std::uint32_t>(camp) * NODES_PER_CAMP + slot;
}

// The road: every camp on the bot's map a cluster of five nodes, the clusters joined west to east, except Westfall's
// first (no link at all) and Redridge's (its dock's ship to the home dock only); Darkshore has no node
inline bool BuildGraph(TravelGraph& graph, std::string& error)
{
    using GoalHarness::BOT_Y;
    using GoalHarness::EASTERN;
    TravelGraphBuilder builder;
    auto const link =
        [&builder](std::uint32_t a, std::uint32_t b, float yards, std::uint32_t type, std::uint32_t object)
    {
        for (auto const& [from, to] : {std::pair{a, b}, std::pair{b, a}})
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = from;
            row.toId = to;
            row.type = type;
            row.object = object;
            row.distance = yards;
            row.periodMs = type == 3 ? SHIP_PERIOD_MS : 0;
            row.rideSeconds = type == 3 ? SHIP_RIDE_SECONDS : 0.0f;
            builder.AddLink(row);
        }
    };
    float const side = SIDE_YARDS * std::sqrt(2.0f);
    std::size_t previous = std::size(NEXT_ZONE_CAMPS);
    for (std::size_t camp = 0; camp < std::size(NEXT_ZONE_CAMPS); ++camp)
    {
        if (NEXT_ZONE_CAMPS[camp].map != EASTERN)
            continue;
        float const x = CampX(camp);
        std::string const name = NEXT_ZONE_CAMPS[camp].name;
        builder.AddNode(NodeId(camp, CENTRE), name, EASTERN, x, BOT_Y, 0.0f);
        std::uint32_t slot = CENTRE;
        for (auto const& [dx, dy] : {std::pair{CLUSTER_YARDS, 0.0f}, std::pair{-CLUSTER_YARDS, 0.0f},
                                     std::pair{0.0f, CLUSTER_YARDS}, std::pair{0.0f, -CLUSTER_YARDS}})
        {
            builder.AddNode(NodeId(camp, ++slot), name, EASTERN, x + dx, BOT_Y + dy, 0.0f);
            link(NodeId(camp, CENTRE), NodeId(camp, slot), CLUSTER_YARDS, 1, 0);
        }
        if (camp == GoalHarness::W1_CAMP || camp == GoalHarness::R_CAMP)
            continue;
        if (previous < std::size(NEXT_ZONE_CAMPS))
            link(NodeId(previous, CENTRE), NodeId(camp, CENTRE), x - CampX(previous), 1, 0);
        previous = camp;
    }
    // The ship: a dock south-west of home and one of Redridge, with their crossing rows (no crossing, no ride)
    for (std::size_t const camp : {GoalHarness::HOME_CAMP, GoalHarness::R_CAMP})
    {
        float const x = CampX(camp) - SIDE_YARDS;
        builder.AddNode(NodeId(camp, DOCK), "dock", EASTERN, x, BOT_Y - SIDE_YARDS, 0.0f);
        link(NodeId(camp, CENTRE), NodeId(camp, DOCK), side, 1, 0);
        for (std::uint32_t direction = 0; direction < 2; ++direction)
        {
            TravelGraphBuilder::CrossingRow row;
            row.entry = SHIP;
            row.stop = camp == GoalHarness::HOME_CAMP ? 0 : 1;
            row.mapId = EASTERN;
            row.x = x;
            row.y = BOT_Y - SIDE_YARDS;
            row.direction = direction;
            builder.AddCrossing(row);
        }
    }
    link(NodeId(GoalHarness::HOME_CAMP, DOCK), NodeId(GoalHarness::R_CAMP, DOCK),
         CampX(GoalHarness::R_CAMP) - CampX(GoalHarness::HOME_CAMP), 3, SHIP);
    // The flight: flight masters north-east of home and of Stonetalon's second camp, one way out
    for (std::size_t const camp : {GoalHarness::HOME_CAMP, GoalHarness::S2_CAMP})
    {
        builder.AddNode(NodeId(camp, FLIGHT_MASTER), "flight master", EASTERN, CampX(camp) + SIDE_YARDS,
                        BOT_Y + SIDE_YARDS, 0.0f);
        link(NodeId(camp, CENTRE), NodeId(camp, FLIGHT_MASTER), side, 1, 0);
    }
    builder.AddTaxiNode(HOME_TAXI, true, false);
    builder.AddTaxiNode(S2_TAXI, true, false);
    builder.AddTaxiPath(TAXI_PATH, HOME_TAXI, S2_TAXI, FARE);
    TravelGraphBuilder::LinkRow flight;
    flight.fromId = NodeId(GoalHarness::HOME_CAMP, FLIGHT_MASTER);
    flight.toId = NodeId(GoalHarness::S2_CAMP, FLIGHT_MASTER);
    flight.type = 4;
    flight.object = TAXI_PATH;
    builder.AddLink(flight);
    if (!builder.EndLinks(error))
        return false;
    std::uint32_t nr = 0;
    for (std::size_t const camp : {GoalHarness::HOME_CAMP, GoalHarness::S2_CAMP})
        builder.AddPoint(flight.fromId, flight.toId, nr++, EASTERN, CampX(camp) + SIDE_YARDS, BOT_Y + SIDE_YARDS, 0.0f);
    if (!builder.Finish(graph, error))
        return false;
    graph.Publish(0, 0);
    return true;
}

// The route view a trip of the bot would send (PlannerService FillSnapshot): its place, purse and speed, transports
// as asked, and the flight's far end known or not
inline TravelRoute::Snapshot RouteOf(Snapshot const& bot, bool knowsFlight, bool transport)
{
    TravelRoute::Snapshot route;
    route.position = RoutePoint(bot.position);
    route.team = bot.team;
    route.level = bot.level;
    route.money = bot.money;
    route.runSpeed = bot.runSpeed;
    route.allowTransport = transport;
    if (knowsFlight)
        route.LearnTaxiNode(S2_TAXI);
    return route;
}

inline Place HubPlace(GoalHarness::NextZoneWorld const& world, std::size_t camp)
{
    Hub const& hub = world.indexes.hubs[world.hubs[camp]];
    return {hub.mapId, hub.x, hub.y, hub.z};
}

inline bool HasLeg(TravelRoute::Result const& route, TravelRoute::LegType type)
{
    return std::any_of(route.legs.begin(), route.legs.end(),
                       [type](TravelRoute::Leg const& leg) { return leg.type == type; });
}

inline bool SameMinutes(float minutes, float seconds)
{
    return std::abs(minutes - seconds / SECONDS_PER_MINUTE) <= MINUTES_EPSILON;
}

// The way to a place as a fresh route cost prices it, in minutes; negative: no route
inline float PricedMinutes(TravelGraph const& graph, Snapshot bot, Place const& to, bool knowsFlight, bool transport)
{
    bot.route = RouteOf(bot, knowsFlight, transport);
    RouteCost cost(graph, bot.route, RouteCostInputs{});
    float const seconds = cost.Seconds(bot.position, to);
    return seconds < 0.0f ? seconds : seconds / SECONDS_PER_MINUTE;
}

inline TravelRoute::Result RouteTo(TravelGraph const& graph, Snapshot const& bot, Place const& to, bool knowsFlight,
                                   bool transport)
{
    TravelRoute::Request const request(RouteOf(bot, knowsFlight, transport), RoutePoint(to));
    return TravelRoute::Search(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{});
}

// The three fixture cases and the memo and cap
inline void Cases(std::vector<Check>& checks, GoalHarness::NextZoneWorld const& world, TravelGraph const& graph)
{
    Snapshot const bot = GoalHarness::Bot(OUTLEVELLED, GoalHarness::FLUSH);

    // a) Across water: the ship's route is the price, not the line; without transports there is no route
    Place const redridgePlace = HubPlace(world, GoalHarness::R_CAMP);
    TravelRoute::Result const crossing = RouteTo(graph, bot, redridgePlace, false, true);
    float const byShip = PricedMinutes(graph, bot, redridgePlace, false, true);
    float const ashore = PricedMinutes(graph, bot, redridgePlace, false, false);
    float const lineMinutes = WorldTravel::WalkMinutes(
        std::hypot(redridgePlace.x - bot.position.x, redridgePlace.y - bot.position.y), bot.runSpeed);
    Add(checks, "route cost a: a camp across water is priced by its ship, not by the line; ashore it has no route",
        crossing.ok && HasLeg(crossing, TravelRoute::LegType::Transport) && byShip > 0.0f &&
            SameMinutes(byShip, crossing.totalSeconds) && byShip > lineMinutes && ashore < 0.0f,
        "Redridge " + std::to_string(byShip) + " min, line " + std::to_string(lineMinutes) +
            " min; without transports " + std::to_string(ashore));

    // b) A nearer camp without a way there has no route; a farther one of its zone has one
    RouteCost roads(graph, RouteOf(bot, false, true), RouteCostInputs{});
    float const toW1 = roads.Seconds(bot.position, HubPlace(world, GoalHarness::W1_CAMP));
    float const toW2 = roads.Seconds(bot.position, HubPlace(world, GoalHarness::W2_CAMP));
    Add(checks, "route cost b: a nearer camp with no road has no route, a farther one of its zone has one",
        toW1 < 0.0f && toW2 > 0.0f && roads.Counts().noRoute >= 1,
        "W1 " + std::to_string(toW1) + " s, W2 " + std::to_string(toW2) + " s");

    // c) A flight the bot knows against one it does not
    Place const stonetalonPlace = HubPlace(world, GoalHarness::S2_CAMP);
    TravelRoute::Result const flight = RouteTo(graph, bot, stonetalonPlace, true, true);
    TravelRoute::Result const road = RouteTo(graph, bot, stonetalonPlace, false, true);
    float const known = PricedMinutes(graph, bot, stonetalonPlace, true, true);
    float const unknown = PricedMinutes(graph, bot, stonetalonPlace, false, true);
    Add(checks, "route cost c: a known flight shortens the way, an unknown one is walked",
        known > 0.0f && unknown > 0.0f && flight.ok && road.ok && HasLeg(flight, TravelRoute::LegType::Flight) &&
            !HasLeg(road, TravelRoute::LegType::Flight) && SameMinutes(known, flight.totalSeconds) &&
            SameMinutes(unknown, road.totalSeconds) && known < unknown,
        "Stonetalon known " + std::to_string(known) + " min, unknown " + std::to_string(unknown) + " min");

    // d) The memo and the cap: a way asked twice is searched once; past the cap a way is left out, never by yards
    RouteCost cost(graph, RouteOf(bot, false, true), RouteCostInputs{}, 1);
    Place const westfall = HubPlace(world, GoalHarness::W2_CAMP);
    float const first = cost.Seconds(bot.position, westfall);
    float const again = cost.Seconds(bot.position, westfall);
    float const capped = cost.Seconds(bot.position, stonetalonPlace);
    float const cappedAgain = cost.Seconds(bot.position, stonetalonPlace);
    RouteCostCounts const counts = cost.Counts();
    Add(checks, "route cost d: an answer is kept for the job, a place past the cap is left out",
        first > 0.0f && again == first && capped < 0.0f && cappedAgain < 0.0f && counts.asked == 4 &&
            counts.searches == 1 && counts.capped == 1 && counts.noRoute == 0,
        "asked " + std::to_string(counts.asked) + ", searches " + std::to_string(counts.searches) + ", capped " +
            std::to_string(counts.capped));

    // e) No graph yet: no hook, the callers' straight yards as before
    TravelGraph unready;
    Add(checks, "route cost e: before the graph is ready the hook is empty",
        !RouteCost::Hook(std::make_shared<RouteCost>(unready, RouteOf(bot, false, true), RouteCostInputs{})), "");

    // f) PX8d: a way only the stuck marks close is unsure, a place without any way stays without one
    auto const stuck = std::make_shared<TravelRoute::StuckEdges>();
    for (std::uint32_t index = 0; index < graph.LinkCount(); ++index)
    {
        TravelGraphLink const& link = graph.GetLink(index);
        if (graph.GetName(link.from) == "dock" || graph.GetName(link.to) == "dock")
            stuck->flags[TravelRoute::EdgeKey(link.from, link.to)] = TravelRoute::STUCK_SKIP_FLAGS;
    }
    RouteCostInputs marked;
    marked.stuck = stuck;
    RouteCost closed(graph, RouteOf(bot, false, true), marked);
    float const unsure = closed.Seconds(bot.position, redridgePlace);
    float const roadless = closed.Seconds(bot.position, HubPlace(world, GoalHarness::W1_CAMP));
    Place inside = bot.position;
    inside.map = 36;  // an instance
    float const fromInside = closed.Seconds(inside, redridgePlace);
    Add(checks, "route cost f: only the stuck marks close the way: unsure; no road: no route; from an instance: unsure",
        !stuck->flags.empty() && unsure == TRAVEL_UNSURE && roadless == TRAVEL_NO_ROUTE &&
            fromInside == TRAVEL_UNSURE && closed.Counts().noRoute == 3,
        "marked " + std::to_string(unsure) + ", roadless " + std::to_string(roadless) + ", instance " +
            std::to_string(fromInside));
}

inline std::vector<Check> RouteCostChecks()
{
    std::vector<Check> checks;
    GoalHarness::NextZoneWorld const world = GoalHarness::NextZones();
    TravelGraph graph;
    std::string error;
    bool const built = BuildGraph(graph, error);
    Add(checks, "route cost: the fixture graph builds", built, error);
    if (!built)
        return checks;
    Cases(checks, world, graph);
    return checks;
}
}  // namespace RouteCostHarness
}  // namespace Planner

#endif
