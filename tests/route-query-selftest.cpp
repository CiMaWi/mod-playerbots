/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of `playerbots route query` (src/Mgr/Travel/RouteQuery.h): the argument parsing and, on the
// shipped travel graph, the legs from Orgrimmar's zeppelin tower to the Tirisfal tower's wait point (The
// Thundercaller, entry 164871; with static portals a trip to Undercity's inn takes the Shattrath portal, and the tower
// has no walk down, navigation N1 and NV26). Given
// a graph directory (a graph with wait points, the navigation plan's), also five crossings by their vessels, each one
// transport leg through both wait points, and three trips through static portals (WT55d). The crossings start at the
// vessel's tower or harbour where a city's portals would beat the vessel from its inn.
// Usage: route-query-selftest [module root] [dbc dir] [graph dir] (defaults: the current directory,
// C:/Games/AzerothCore/Server/data/dbc, the shipped graph)
#include <algorithm>
#include <cmath>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "RouteQuery.h"
#include "TravelGraphSql.h"

int main(int argc, char** argv)
{
    std::filesystem::path const root = argc > 1 ? argv[1] : ".";
    std::filesystem::path const dbcDir = argc > 2 ? argv[2] : "C:/Games/AzerothCore/Server/data/dbc";
    std::filesystem::path const graphDir = argc > 3 ? argv[3] : "";
    int failures = 0;
    int checks = 0;
    auto const check = [&](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
        {
            ++failures;
            std::cout << "FAIL: " << what << "\n";
        }
    };

    RouteQuery::Parsed parsed;
    std::string error;
    check(RouteQuery::Parse("orgrimmar undercity", parsed, error) && parsed.team == 1 && parsed.level == 80 &&
              !parsed.sideGiven,
          "default side/level");
    check(RouteQuery::Parse("stormwind  darnassus alliance 60", parsed, error) && parsed.team == 0 &&
              parsed.level == 60 && parsed.sideGiven,
          "side and level");
    check(RouteQuery::Parse("1,2,3,0 orgrimmar horde", parsed, error) && parsed.from.mapId == 0 && parsed.team == 1,
          "literal position");
    check(!RouteQuery::Parse("orgrimmar", parsed, error), "one argument refused");
    check(!RouteQuery::Parse("orgrimmar nowhere", parsed, error) && error.find("nowhere") != std::string::npos,
          "unknown place named");
    check(!RouteQuery::Parse("orgrimmar undercity 99", parsed, error), "level above 80 refused");

    // A start asked under water whose floor joins no node is asked again from the surface (pathing PF19)
    check(TravelRoute::SwimUpYards(true, true, true, -20.0f, 0.0f) == 20.0f, "swim up: asked from the surface");
    check(!TravelRoute::SwimUpYards(false, true, true, -20.0f, 0.0f), "swim up: not for a goal");
    check(!TravelRoute::SwimUpYards(true, false, true, -20.0f, 0.0f), "swim up: not where a node was reached");
    check(!TravelRoute::SwimUpYards(true, true, false, -20.0f, 0.0f), "swim up: not out of water");
    check(!TravelRoute::SwimUpYards(true, true, true, 0.0f, 0.0f), "swim up: not at the surface");
    check(!TravelRoute::SwimUpYards(true, true, true, -20.0f, -100000.0f), "swim up: not without a surface");

    TravelGraph graph;
    TravelGraphSql::LoadInfo info;
    if (!TravelGraphSql::Load(root, dbcDir, graph, info, error, graphDir))
    {
        std::cout << "route-query-selftest: graph build failed: " << error << "\n";
        return 2;
    }
    RouteQuery::Parse("1331.11,-4649.45,53.63,1 2064,290,97,0", parsed, error);
    std::vector<std::string> const lines = RouteQuery::Run(graph, parsed);
    bool thundercaller = false;
    for (std::string const& line : lines)
    {
        std::cout << "  " << line << "\n";
        thundercaller = thundercaller || line.find("The Thundercaller") != std::string::npos;
    }
    check(thundercaller, "orgrimmar -> tirisfal tower uses The Thundercaller");
    check(lines.size() >= 3 && lines.back().find("legs") != std::string::npos, "totals line");

    // No transport leg starts or ends at a stop with a wait point: the bot boards from the wait point (lifts too)
    auto const boardsFromWaitPoints = [&graph](TravelRoute::Result const& route)
    {
        return std::none_of(route.legs.begin(), route.legs.end(),
                            [&graph](TravelRoute::Leg const& leg)
                            {
                                return leg.type == TravelRoute::LegType::Transport &&
                                       (leg.nodes.empty() || graph.GetNode(leg.nodes.front()).waitStop ||
                                        graph.GetNode(leg.nodes.back()).waitStop);
                            });
    };
    check(boardsFromWaitPoints(TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, {})),
          "orgrimmar -> tirisfal tower boards no transport at a stop with a wait point");

    // The wait points' text names an end only where the leg has a wait point there (WT55b)
    TravelRoute::Leg half;
    half.type = TravelRoute::LegType::Transport;
    half.nodes = {0, 1, 2};
    half.rideAt = 1;
    half.waitFrom = true;
    check(RouteQuery::WaitPointText(graph, half) == ", wait points '" + std::string(graph.GetName(0)) + "' -> none",
          "wait points text: the near end only");
    half.nodes = {0, 1};
    half.rideAt = 0;
    half.waitFrom = false;
    check(RouteQuery::WaitPointText(graph, half).empty(), "wait points text: none for a leg from stop to stop");
    half.nodes = {0, 1, 2};
    check(RouteQuery::WaitPointText(graph, half).empty(), "wait points text: three nodes alone name no wait point");

    // fly (WT61, WT61b): Skettis' rise in Terokkar Forest (graph node 2420, the navigation plan's island 530:island9 of
    // 27 nodes) is reached from Shattrath by air only; a bot that may fly gets a fly leg, listed unflown without flight
    // maps, one that may not no route
    {
        char const* const args = "-1832.0,5298.3,-12.3,530 -3720.35,3789.91,302.888,530 horde";
        check(RouteQuery::Parse(std::string(args) + " fly", parsed, error) && parsed.fly &&
                  RouteQuery::Parse(std::string(args) + " 80 fly", parsed, error) && parsed.fly && parsed.level == 80,
              "fly parsed after the side and the level");
        std::vector<std::string> const flying = RouteQuery::Run(graph, parsed);
        for (std::string const& line : flying)
            std::cout << "  " << line << "\n";
        TravelRoute::Result const flown = TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, {});
        auto const fly = std::find_if(flown.legs.begin(), flown.legs.end(), [](TravelRoute::Leg const& leg)
                                      { return leg.type == TravelRoute::LegType::Fly; });
        check(flown.ok && fly != flown.legs.end() && fly->flightPoints.empty() && flown.flightSearches == 0,
              "fly: Skettis by an unflown fly leg");
        check(std::any_of(flying.begin(), flying.end(),
                          [](std::string const& line) { return line.find(", unflown") != std::string::npos; }),
              "fly: the query prints the unflown fly leg");
        TravelRoute::Params dijkstra;
        dijkstra.heuristic = false;
        TravelRoute::Result const plain = TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, dijkstra);
        check(plain.ok && std::fabs(plain.totalSeconds - flown.totalSeconds) < 0.01f,
              "fly: A* and Dijkstra plan the same seconds");
        RouteQuery::Parse(args, parsed, error);
        std::vector<std::string> const walking = RouteQuery::Run(graph, parsed);
        check(!parsed.fly && !walking.empty() && walking.back() == "ROUTE query: Failure: no route",
              "without fly Skettis has no route");
    }

    // druid (PA117g): a druid at the Auberdine flight master to a goal in Moonglade 28 yd from where its teleport
    // lands. The console reads the landing from the core (ClassTeleports); here it is lab8's spell_target_position.
    // With the word the route starts with the teleport leg; without it the made-up bot takes no teleport
    {
        char const* const args = "6343.2,561.651,16.1047,1 8020,-2678.74,524.53,1 alliance";
        check(RouteQuery::Parse(std::string(args) + " 20 fly druid", parsed, error) && parsed.classId == 11 &&
                  parsed.fly && parsed.level == 20 && parsed.teleports.empty(),
              "druid parsed as the sixth word, no teleport filled by Parse");
        check(!RouteQuery::Parse(std::string(args) + " 20 fly druid druid", parsed, error), "seven words refused");
        check(RouteQuery::Parse(std::string(args) + " druid", parsed, error) && parsed.classId == 11, "druid parsed");
        parsed.teleports.push_back({18960, {1, 7991.88f, -2679.84f, 512.1f}, 10.0f, 0});
        std::vector<std::string> const lines = RouteQuery::Run(graph, parsed);
        for (std::string const& line : lines)
            std::cout << "  " << line << "\n";
        TravelRoute::Result const route = TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, {});
        check(route.ok && !route.legs.empty() && route.legs.front().type == TravelRoute::LegType::Teleport &&
                  route.legs.front().object == 18960,
              "druid: the route starts with the teleport");
        check(lines.size() >= 2 && lines.front().find(", druid with 1 class teleport(s)") != std::string::npos &&
                  lines[1].find("teleport") != std::string::npos && lines[1].find(", spell 18960") != std::string::npos,
              "druid: the query prints the class and the teleport leg with its spell");
        RouteQuery::Parse(args, parsed, error);
        TravelRoute::Result const plain = TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, {});
        check(parsed.classId == 0 && std::none_of(plain.legs.begin(), plain.legs.end(), [](TravelRoute::Leg const& leg)
                                                  { return leg.type == TravelRoute::LegType::Teleport; }),
              "druid: no teleport leg without the class word");
        for (std::string const& line : RouteQuery::Run(graph, parsed))
            std::cout << "  " << line << "\n";
    }

    if (!graphDir.empty())
    {
        // Five crossings by their vessels (innkeepers' and Warsong Hold's positions), each one transport leg that runs
        // wait point, stop, stop, wait point
        struct Crossing
        {
            char const* args;
            std::uint32_t vessel;
            char const* name;
        };
        Crossing const crossings[] = {
            {"1331.11,-4649.45,53.63,1 2064,290,97,0 horde", 164871, "The Thundercaller"},
            {"ratchet -14457.7,495.3,15.2,0 horde", 20808, "The Maiden's Fancy"},
            {"-8647.4,1329.38,5.7,0 6406.5,515.4,8.7,1 alliance", 176310, "The Bravery"},
            {"stormwind 2282.3,5210.8,12.6,571 alliance", 190536, "Stormwind's Pride"},
            {"orgrimmar 2822.7,6171.7,122.1,571 horde", 186238, "The Mighty Wind"},
        };
        auto const endsWith = [](std::string_view name, std::string_view tail)
        { return name.size() >= tail.size() && name.substr(name.size() - tail.size()) == tail; };
        for (Crossing const& crossing : crossings)
        {
            std::string const label = std::string(crossing.args) + " (" + crossing.name + ")";
            if (!RouteQuery::Parse(crossing.args, parsed, error))
            {
                check(false, label + ": " + error);
                continue;
            }
            std::vector<std::string> const run = RouteQuery::Run(graph, parsed);
            for (std::string const& line : run)
                std::cout << "  " << line << "\n";
            TravelRoute::Result const route = TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, {});
            auto const ride =
                std::find_if(route.legs.begin(), route.legs.end(), [&crossing](TravelRoute::Leg const& leg)
                             { return leg.type == TravelRoute::LegType::Transport && leg.object == crossing.vessel; });
            bool const rides = route.ok && ride != route.legs.end();
            check(rides, label + ": no transport leg of the vessel");
            if (!rides)
                continue;
            bool const waits = ride->nodes.size() == 4 && endsWith(graph.GetName(ride->nodes.front()), "dock") &&
                               endsWith(graph.GetName(ride->nodes.back()), "dock") &&
                               graph.GetNode(ride->nodes[1]).waitStop && graph.GetNode(ride->nodes[2]).waitStop;
            check(waits, label + ": the leg runs wait point, stop, stop, wait point");
            std::string const text = ", wait points '" + std::string(graph.GetName(ride->nodes.front())) + "' -> '" +
                                     std::string(graph.GetName(ride->nodes.back())) + "'";
            check(std::any_of(run.begin(), run.end(),
                              [&text](std::string const& line) { return line.find(text) != std::string::npos; }),
                  label + ": the route names both wait points");
            check(std::count_if(route.legs.begin(), route.legs.end(), [](TravelRoute::Leg const& leg)
                                { return leg.type == TravelRoute::LegType::Transport && !leg.object; }) == 0,
                  label + ": a transport leg without a vessel");
            check(boardsFromWaitPoints(route), label + ": a transport boarded at a stop with a wait point");
        }

        // Static portals (WT55d): a trip from a portal object a player clicks takes it, one static portal leg of
        // the object between its two nodes (graph ids); plain Dijkstra plans the same seconds
        struct Through
        {
            char const* args;
            std::uint32_t object;
            std::uint32_t fromId;
            std::uint32_t toId;
        };
        Through const portals[] = {
            {"5719.19,719.681,641.728,571 stormwind alliance", 190960, 2186, 5708},    // Dalaran -> Stormwind
            {"-1792.78,5406.54,-12.4279,530 stormwind alliance", 183325, 2503, 5708},  // Shattrath -> Stormwind
            {"5822.35,837.076,680.657,571 5848.48,853.706,843.182,571 horde", 194011, 2410, 2411},  // one map
        };
        TravelRoute::Params dijkstra;
        dijkstra.heuristic = false;
        for (Through const& through : portals)
        {
            std::string const label =
                std::string(through.args) + " (static portal " + std::to_string(through.object) + ")";
            if (!RouteQuery::Parse(through.args, parsed, error))
            {
                check(false, label + ": " + error);
                continue;
            }
            for (std::string const& line : RouteQuery::Run(graph, parsed))
                std::cout << "  " << line << "\n";
            TravelRoute::Result const route = TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, {});
            auto const leg = std::find_if(route.legs.begin(), route.legs.end(), [](TravelRoute::Leg const& candidate)
                                          { return candidate.type == TravelRoute::LegType::StaticPortal; });
            bool const takes = route.ok && leg != route.legs.end();
            check(takes, label + ": no static portal leg");
            if (!takes)
                continue;
            check(leg->object == through.object && leg->nodes.size() == 2 &&
                      graph.GetNode(leg->nodes.front()).id == through.fromId &&
                      graph.GetNode(leg->nodes.back()).id == through.toId,
                  label + ": the leg is the object's link between its nodes");
            TravelRoute::Result const plain = TravelRoute::Search(graph, RouteQuery::RequestOf(parsed), {}, dijkstra);
            check(plain.ok && std::fabs(plain.totalSeconds - route.totalSeconds) < 0.01f,
                  label + ": A* and Dijkstra plan the same seconds");
        }
    }
    std::cout << "route-query-selftest: " << (checks - failures) << "/" << checks << " passed\n";
    return failures ? 1 : 0;
}
