/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ROUTESELFTEST_H
#define _PLAYERBOT_ROUTESELFTEST_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "RouteRules.h"
#include "RouteService.h"

// The route search's checks (RouteRules.h) and the route service's (RouteService.h), for
// tests/route-rules-selftest.cpp; only it includes this header.
namespace TravelRoute
{
// The checks of tests/route-rules-selftest.cpp on the shipped graph with its TaxiPath data.
// Returns the number of checks; failures get one line each, notes the route summaries
inline std::uint32_t Selftest(TravelGraph const& graph, std::vector<std::string>& failures,
                              std::vector<std::string>& notes)
{
    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back(what);
        return ok;
    };
    auto const num = [](double value) { return std::to_string(std::llround(value)); };

    if (!check(graph.IsReady(), "graph ready"))
        return checks;
    if (!check(graph.Stats().taxiPaths > 0, "the graph has TaxiPath data (DBC)"))
        return checks;
    check(graph.Stats().flightsWithoutTaxi == 0,
          std::to_string(graph.Stats().flightsWithoutTaxi) + " flight links without a TaxiPath");

    Request notReady;
    TravelGraph const idle;
    check(Search(idle, notReady, StuckEdges{}, Params{}).failure == Failure::GraphNotReady,
          "a graph that is not ready gives no route");

    // Places by name nearest a known position (names are not unique), as in TravelGraph::Selftest
    auto const place = [&graph](char const* name, std::uint32_t mapId, float x, float y) -> Point
    {
        std::uint32_t const index = graph.FindNear(name, mapId, x, y);
        if (index == TravelGraph::NO_NODE)
            return {TravelGraph::ANY_MAP, 0.0f, 0.0f, 0.0f};
        TravelGraphNode const& node = graph.GetNode(index);
        return {node.mapId, node.x, node.y, node.z};
    };
    // The taxi node of a flight master node: the origin of its flight links
    auto const taxiNodeAt = [&graph](Point const& at) -> std::uint32_t
    {
        std::vector<std::uint32_t> const closest = graph.NearestNodes(at.mapId, at.x, at.y, at.z, 1);
        if (closest.empty())
            return 0;
        for (TravelGraphLink const& link : graph.LinksOf(closest.front()))
            if (TravelTaxiPath const* path = graph.TaxiPathOf(link))
                return path->from;
        return 0;
    };

    Point const goldshire = place("Goldshire innkeeper", 0, -9462.7f, 16.2f);
    Point const stormwindInn = place("Stormwind City innkeeper", 0, -8867.8f, 673.7f);
    Point const stormwindFlight = place("flightMaster", 0, -8835.8f, 490.1f);
    Point const ironforgeFlight = place("flightMaster", 0, -4821.8f, -1152.4f);
    Point const darnassus = place("Darnassus", 1, 9947.0f, 2482.0f);
    std::uint32_t const stormwindTaxi = taxiNodeAt(stormwindFlight);
    std::uint32_t const ironforgeTaxi = taxiNodeAt(ironforgeFlight);
    bool const placed = goldshire.mapId == 0 && stormwindInn.mapId == 0 && stormwindFlight.mapId == 0 &&
                        ironforgeFlight.mapId == 0 && darnassus.mapId == 1;
    if (!check(placed && stormwindTaxi && ironforgeTaxi, "fixture places and taxi nodes found"))
        return checks;

    // Every route: legs chain from the start to the goal and their seconds add up
    auto const describe = [&num](Result const& route)
    {
        std::string text = num(route.totalSeconds) + " s, " + std::to_string(route.expandedNodes) + " expanded:";
        for (Leg const& leg : route.legs)
            text += std::string(" ") + LegTypeWord(leg.type) + " " + num(leg.seconds) + " s" +
                    (leg.fareCopper ? " " + std::to_string(leg.fareCopper) + "c" : "") +
                    (leg.object ? " #" + std::to_string(leg.object) : "") + ";";
        return text;
    };
    auto const legCount = [](Result const& route, LegType type)
    {
        return static_cast<std::size_t>(
            std::count_if(route.legs.begin(), route.legs.end(), [type](Leg const& leg) { return leg.type == type; }));
    };
    auto const same = [](Point const& a, Point const& b) { return a.mapId == b.mapId && Distance(a, b) < 0.01f; };
    auto const sound = [&](Result const& route, Request const& request, std::string const& label)
    {
        if (!check(route.ok, label + ": no route (" + FailureWord(route.failure) + ")"))
            return false;
        bool chained = !route.legs.empty() && same(route.legs.front().from, request.snapshot.position) &&
                       same(route.legs.back().to, request.goal);
        float sum = 0.0f;
        for (std::size_t i = 0; i < route.legs.size(); ++i)
        {
            sum += route.legs[i].seconds;
            chained = chained && (i == 0 || same(route.legs[i - 1].to, route.legs[i].from));
        }
        check(chained, label + ": legs do not chain from start to goal");
        check(std::fabs(sum - route.totalSeconds) <= 0.001f * route.totalSeconds + 0.05f,
              label + ": legs sum to " + num(sum) + " s, not " + num(route.totalSeconds) + " s");
        notes.push_back(label + ": " + describe(route));
        return true;
    };
    Params const aStar;
    Params dijkstraParams;
    dijkstraParams.heuristic = false;
    auto const optimal =
        [&](Result const& route, Request const& request, StuckEdges const& stuck, std::string const& label)
    {
        Result const reference = Search(graph, request, stuck, dijkstraParams);
        check(reference.ok == route.ok &&
                  std::fabs(reference.totalSeconds - route.totalSeconds) <= 0.001f * reference.totalSeconds + 0.05f,
              label + ": A* " + num(route.totalSeconds) + " s, Dijkstra " + num(reference.totalSeconds) + " s");
        return reference;
    };

    // a) and c) stay on their own continent: the portals between maps are closed for them. Their subjects are the walk
    //    and the hearthstone against the flight. By time alone the cheapest way of a) is through the Dark Portal: the
    //    offline graph of tests/route-rules-selftest.cpp has no portal gates, the core lets every level through that
    //    portal, and the capitals' portals to the Blasted Lands are gated at 58 (PA38c). In a server the danger term
    //    (awareness AW37a) keeps bots off it, and the graph is ready only with the term folded; this selftest does not
    //    test the term
    StuckEdges homeMap;
    // A route's seconds less the danger term of its walk links (the term only adds): for each consecutive node pair of
    // a walk leg the shortest walk link between them, as DangerFold.h's WalkLinksOf picks it
    auto const withoutTerm = [&graph](Result const& route, Snapshot const& bot)
    {
        float seconds = route.totalSeconds;
        for (Leg const& leg : route.legs)
        {
            if (leg.type != LegType::Walk)
                continue;
            for (std::size_t i = 1; i < leg.nodes.size(); ++i)
            {
                TravelGraphLink const* best = nullptr;
                if (leg.nodes[i - 1] < graph.NodeCount())
                    for (TravelGraphLink const& link : graph.LinksOf(leg.nodes[i - 1]))
                        if (link.to == leg.nodes[i] && link.type == TravelLinkType::Walk &&
                            (!best || link.distance < best->distance))
                            best = &link;
                if (best)
                    seconds -= DangerRules::LinkTerm(graph.LinkCount(), graph.IndexOfLink(*best), bot.team, bot.level);
            }
        }
        return seconds;
    };
    for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
        for (TravelGraphLink const& link : graph.LinksOf(index))
            if ((link.type == TravelLinkType::Portal || link.type == TravelLinkType::StaticPortal) &&
                graph.GetNode(link.from).mapId != graph.GetNode(link.to).mapId)
                homeMap.flags[EdgeKey(link.from, link.to)] = STUCK_SKIP_FLAGS;

    // a) A level 20 human at the Goldshire inn, no flight points, bound in Stormwind (ready), to Ironforge. With no
    //    flights and no transports (the Deeprun Tram is one) the way is on foot through Redridge, the Burning Steppes,
    //    the Searing Gorge, the Badlands and Loch Modan or Dun Morogh: slow
    Snapshot human;
    human.position = goldshire;
    human.team = 0;
    human.level = 20;
    human.money = 10000;
    human.hasHearthstone = true;
    human.hearth = stormwindInn;
    Request toIronforge{human, ironforgeFlight};
    Result const walked = Search(graph, toIronforge, StuckEdges{}, aStar);  // d) flags an edge of it
    Result const onFoot = Search(graph, toIronforge, homeMap, aStar);
    if (sound(onFoot, toIronforge, "a) Goldshire -> Ironforge, no flight points"))
    {
        Result const reference = optimal(onFoot, toIronforge, homeMap, "a)");
        check(legCount(onFoot, LegType::Flight) == 0, "a) a flight leg without known flight points");
        check(legCount(onFoot, LegType::Transport) == 0, "a) a transport leg without allowTransport");
        check(legCount(onFoot, LegType::Hearth) == legCount(reference, LegType::Hearth),
              "a) A* and Dijkstra disagree on the hearth");
        float const onFootPlain = withoutTerm(onFoot, human);
        check(onFootPlain >= 1500.0f && onFootPlain <= 20000.0f,
              "a) " + num(onFootPlain) + " s without the danger term (" + num(onFoot.totalSeconds) +
                  " s with it) outside 1500..20000 s");
        check(onFoot.expandedNodes <= reference.expandedNodes,
              "a) A* expanded " + std::to_string(onFoot.expandedNodes) + " nodes, Dijkstra " +
                  std::to_string(reference.expandedNodes));
    }

    // b) The same bot at the Stormwind flight master, Stormwind and Ironforge known: one flight of about 6500 yd
    //    (200 s, 3.5 min in the game) beats any walk; without money the flight is gone
    Snapshot flyer = human;
    flyer.position = stormwindFlight;
    flyer.LearnTaxiNode(stormwindTaxi);
    flyer.LearnTaxiNode(ironforgeTaxi);
    Request flight{flyer, ironforgeFlight};
    Result const flown = Search(graph, flight, StuckEdges{}, aStar);
    if (sound(flown, flight, "b) Stormwind -> Ironforge, both known"))
    {
        optimal(flown, flight, StuckEdges{}, "b)");
        auto const leg = std::find_if(flown.legs.begin(), flown.legs.end(),
                                      [](Leg const& candidate) { return candidate.type == LegType::Flight; });
        check(legCount(flown, LegType::Flight) == 1, "b) not exactly one flight leg");
        check(leg != flown.legs.end() && leg->seconds < 400.0f && leg->fareCopper > 0,
              "b) the flight leg is not under 400 s with a fare");
        check(leg != flown.legs.end() && leg->taxiNodes.size() == 2 && leg->taxiNodes.front() == stormwindTaxi &&
                  leg->taxiNodes.back() == ironforgeTaxi,
              "b) the flight leg's taxi nodes are not Stormwind -> Ironforge");
        check(flown.totalSeconds < 400.0f, "b) " + num(flown.totalSeconds) + " s, not under 400 s");
    }
    Request broke = flight;
    broke.snapshot.money = 0;
    Result const poor = Search(graph, broke, StuckEdges{}, aStar);
    check(legCount(poor, LegType::Flight) == 0, "b) a flight leg without money");
    check(!poor.ok || poor.totalSeconds > flown.totalSeconds, "b) the route without money is not dearer");
    // The follower's time-value rule and the search agree: the flown route (fare weighed in) is chosen exactly when
    // FlightWorthIt says the flight saves more than its fare weighs
    if (poor.ok && flown.ok)
    {
        std::uint32_t const fare = RouteFare(flown);
        float const pure = flown.totalSeconds - FareSeconds(fare, flyer.money, flyer.thrift);
        check(FlightWorthIt(poor.totalSeconds, pure, fare, flyer.money, flyer.thrift) ==
                  (flown.totalSeconds < poor.totalSeconds),
              "b) FlightWorthIt and the search disagree on Stormwind -> Ironforge");
    }
    check(FlightWorthIt(1000.0f, 200.0f, 100, 100000, 50), "b) FlightWorthIt: a cheap fare saves 800 s");
    check(!FlightWorthIt(1000.0f, 200.0f, 100000, 100000, 100), "b) FlightWorthIt: the whole purse weighs an hour");
    check(!FlightWorthIt(1000.0f, 200.0f, 500, 100, 50), "b) FlightWorthIt: an unaffordable fare");
    check(!FlightWorthIt(200.0f, 190.0f, 50000, 100000, 100), "b) FlightWorthIt: 10 s saved, half a purse spent");
    Request unknown = flight;
    unknown.snapshot.knownTaxi = {};
    unknown.snapshot.LearnTaxiNode(stormwindTaxi);
    check(legCount(Search(graph, unknown, StuckEdges{}, aStar), LegType::Flight) == 0,
          "b) a flight to an unknown node");
    Request learned = flight;
    learned.snapshot.knownTaxi = {};
    learned.snapshot.LearnTaxiNode(ironforgeTaxi);
    check(legCount(Search(graph, learned, StuckEdges{}, aStar), LegType::Flight) == 1,
          "b) the origin's node is not learned at its flight master");
    Request horde = flight;
    horde.snapshot.team = 1;
    check(legCount(Search(graph, horde, StuckEdges{}, aStar), LegType::Flight) == 0,
          "b) a Horde bot flies from an Alliance flight master");

    // c) At the Ironforge flight master, home in Stormwind. The stone is priced at what it could save later
    //    (HEARTH_WORTH_SECONDS): with the flight known (200 s) the stone is kept; a bot without flight points, whose
    //    walk home is far longer than the worth, uses it; with 20 minutes of cooldown nobody does
    Request home{flyer, stormwindInn};
    home.snapshot.position = ironforgeFlight;
    Result const kept = Search(graph, home, homeMap, aStar);
    if (sound(kept, home, "c) Ironforge -> Stormwind inn, hearth ready, the flight known"))
    {
        optimal(kept, home, homeMap, "c) kept");
        check(legCount(kept, LegType::Hearth) == 0, "c) the stone is used where a flight takes 200 s");
        check(legCount(kept, LegType::Flight) == 1, "c) no flight home");
    }
    Request walkHome{human, stormwindInn};
    walkHome.snapshot.position = ironforgeFlight;
    Result const hearthed = Search(graph, walkHome, homeMap, aStar);
    if (sound(hearthed, walkHome, "c) Ironforge -> Stormwind inn, hearth ready, no flight points"))
    {
        optimal(hearthed, walkHome, homeMap, "c) ready");
        check(!hearthed.legs.empty() && hearthed.legs.front().type == LegType::Hearth,
              "c) the ready hearth is not the first leg");
        check(hearthed.totalSeconds < HEARTH_WORTH_SECONDS + 60.0f,
              "c) " + num(hearthed.totalSeconds) + " s with a ready hearth");
    }
    Request cooling = home;
    cooling.snapshot.hearthCooldownMs = 20 * 60 * 1000;
    Result const flownHome = Search(graph, cooling, homeMap, aStar);
    if (sound(flownHome, cooling, "c) Ironforge -> Stormwind inn, hearth in 20 min"))
    {
        optimal(flownHome, cooling, homeMap, "c) cooling");
        check(legCount(flownHome, LegType::Hearth) == 0, "c) the cooling hearth is used");
        check(legCount(flownHome, LegType::Flight) == 1, "c) no flight home");
    }
    // A short cooldown is waited for by the bot on foot (60 s + 10 s + the worth beats its walk); one past the cap is
    // no edge at all
    Request shortWait = walkHome;
    shortWait.snapshot.hearthCooldownMs = 60 * 1000;
    Result const waited = Search(graph, shortWait, homeMap, aStar);
    if (sound(waited, shortWait, "c) Ironforge -> Stormwind inn, hearth in 60 s"))
        check(legCount(waited, LegType::Hearth) == 1 && waited.totalSeconds < HEARTH_WORTH_SECONDS + 120.0f,
              "c) a 60 s cooldown is not waited for (" + num(waited.totalSeconds) + " s)");
    Request pastCap = home;
    pastCap.snapshot.hearthCooldownMs = HEARTH_WAIT_CAP_MS + 1000;
    check(legCount(Search(graph, pastCap, StuckEdges{}, aStar), LegType::Hearth) == 0,
          "c) a cooldown past the wait cap is used");
    Request noStone = home;
    noStone.snapshot.hasHearthstone = false;
    check(legCount(Search(graph, noStone, StuckEdges{}, aStar), LegType::Hearth) == 0,
          "c) a hearth leg without a hearthstone");

    // c2) A class teleport (PA117g): a level 20 druid at the Auberdine flight master, no flight points, no hearthstone,
    //     to a goal in Moonglade 28 yd from where the druid's teleport lands (spell 18960; the place as lab8's
    //     spell_target_position holds it; the server reads it from the core). With the spell the route is the
    //     teleport, then the walk; without it, refused or cooling past the cap no teleport leg; a goal near the start
    //     still walks; and the search without a goal prices the landing's nodes from the teleport
    Snapshot druid;
    druid.position = {1, 6343.2f, 561.651f, 16.1047f};
    druid.team = 0;
    druid.level = 20;
    druid.money = 10000;
    Snapshot teleporter = druid;
    teleporter.teleports.push_back({18960, {1, 7991.88f, -2679.84f, 512.1f}, 10.0f, 0});
    Point const moonGoal{1, 8020.0f, -2678.74f, 524.53f};
    Request moon{teleporter, moonGoal};
    Result const teleported = Search(graph, moon, StuckEdges{}, aStar);
    if (sound(teleported, moon, "c2) Auberdine -> Moonglade, the druid's teleport known"))
    {
        optimal(teleported, moon, StuckEdges{}, "c2) teleport");
        check(teleported.legs.size() == 2 && teleported.legs.front().type == LegType::Teleport &&
                  teleported.legs.front().object == 18960 && teleported.legs.back().type == LegType::Walk,
              "c2) the route is not the teleport, then a walk");
        check(std::fabs(teleported.legs.front().seconds - 10.0f) < 0.01f && teleported.totalSeconds < 20.0f,
              "c2) the teleport leg " + num(teleported.legs.front().seconds) + " s, the route " +
                  num(teleported.totalSeconds) + " s (the cast, then 28 yd)");
    }
    Request unknownSpell{druid, moonGoal};
    Result const withoutSpell = Search(graph, unknownSpell, StuckEdges{}, aStar);
    check(legCount(withoutSpell, LegType::Teleport) == 0, "c2) a teleport leg without the spell");
    notes.push_back(std::string("c2) Auberdine -> Moonglade without the teleport: ") +
                    (withoutSpell.ok ? describe(withoutSpell) : FailureWord(withoutSpell.failure)));
    Request refusedSpell = moon;
    RefuseWay(refusedSpell, FailedAttempts::Way::ClassTeleport);
    Result const refusedRoute = Search(graph, refusedSpell, StuckEdges{}, aStar);
    check(legCount(refusedRoute, LegType::Teleport) == 0 && refusedRoute.counts.teleportRefused,
          "c2) a refused teleport is taken");
    Request coolingSpell = moon;
    coolingSpell.snapshot.teleports.front().cooldownMs = HEARTH_WAIT_CAP_MS + 1000;
    check(legCount(Search(graph, coolingSpell, StuckEdges{}, aStar), LegType::Teleport) == 0,
          "c2) a teleport cooling past the wait cap is taken");
    // c3) A mage (PB19c): of two teleports the one whose landing is nearer the goal is taken, and without the rune
    //     (WithReagents, as FillSnapshot keeps them) there is no teleport edge. Darnassus's landing first
    Request twoCities = moon;
    twoCities.snapshot.teleports = {{3565, {1, 9947.0f, 2482.0f, 1316.0f}, 10.0f, 0},
                                    {18960, {1, 7991.88f, -2679.84f, 512.1f}, 10.0f, 0}};
    Result const nearer = Search(graph, twoCities, StuckEdges{}, aStar);
    if (sound(nearer, twoCities, "c3) two teleports"))
        check(nearer.legs.front().type == LegType::Teleport && nearer.legs.front().object == 18960,
              "c3) the nearer of two teleports is not taken");
    Request noRune = twoCities;
    noRune.snapshot.teleports = WithReagents(noRune.snapshot.teleports, [](std::uint32_t) { return false; });
    check(legCount(Search(graph, noRune, StuckEdges{}, aStar), LegType::Teleport) == 0,
          "c3) a teleport without its rune is an edge");
    Request nearGoal{teleporter, {1, 6438.62f, 471.896f, 8.12515f}};
    Result const walkedNear = Search(graph, nearGoal, StuckEdges{}, aStar);
    if (sound(walkedNear, nearGoal, "c2) Auberdine flight master -> Auberdine, the teleport known"))
        check(legCount(walkedNear, LegType::Teleport) == 0, "c2) a goal near the start is reached by the teleport");
    {
        Request priced{teleporter, {}};
        NodeCosts const costs = CostsFrom(graph, priced, StuckEdges{}, aStar, 60.0f);
        std::vector<std::uint32_t> const landing = graph.NearestNodes(1, 7991.88f, -2679.84f, 512.1f, 1);
        check(!landing.empty() && landing.front() < costs.seconds.size() && costs.seconds[landing.front()] < 60.0f,
              "c2) the search without a goal does not price the landing's node from the teleport");
    }

    // c4) The flight by a creature's talk (pathing-4 PF9): a level 40 druid of either side near Moonglade's flight
    //     masters, its stone ready and bound in Darnassus or Bloodhoof Village, no known flight points, to a goal near
    //     the flight's end. It walks to the talker and flies, and keeps the stone; without the flight (a mage, who is
    //     offered none, a refused way, no taxi) the stone is the way; a ghost never flies
    check(!TalkFlightOf(8, 0) && !TalkFlightOf(8, 1), "c4) a mage is offered a talk flight");
    struct TalkTrip
    {
        Point bind;
        Point goal;
    };
    TalkTrip const talkTrips[] = {{{1, 9951.88f, 2282.82f, 1345.16f}, {1, 8667.4f, 876.873f, 22.575f}},
                                  {{1, -2365.37f, -347.31f, -8.87f}, {1, -1210.99f, 39.908f, 132.427f}}};
    for (std::uint8_t team = 0; team < 2; ++team)
    {
        std::string const label = std::string("c4) Moonglade, ") + (team ? "Horde" : "Alliance");
        Snapshot mage;
        mage.position = {1, 7883.85f, -2494.74f, 491.64f};
        mage.team = team;
        mage.level = 40;
        mage.money = 10000;
        mage.allowTransport = true;  // Thunder Bluff's lift
        mage.hasHearthstone = true;
        mage.hearth = talkTrips[team].bind;
        mage.talkFlight = TalkFlightOf(8, team);
        Request const byStone{mage, talkTrips[team].goal};
        Result const stone = Search(graph, byStone, homeMap, aStar);
        if (sound(stone, byStone, label + " mage"))
            check(stone.legs.front().type == LegType::Hearth && legCount(stone, LegType::Flight) == 0,
                  label + ": the mage does not take its stone");

        Request byTalk = byStone;
        byTalk.snapshot.talkFlight = TalkFlightOf(11, team);
        Result const flown = Search(graph, byTalk, homeMap, aStar);
        if (sound(flown, byTalk, label + " druid"))
        {
            optimal(flown, byTalk, homeMap, label + " druid");
            auto const leg = std::find_if(flown.legs.begin(), flown.legs.end(),
                                          [](Leg const& candidate) { return candidate.type == LegType::Flight; });
            check(legCount(flown, LegType::Flight) == 1 && legCount(flown, LegType::Hearth) == 0 &&
                      flown.legs.front().type == LegType::Walk && flown.legs.back().type == LegType::Walk,
                  label + ": the druid does not walk, fly and walk");
            check(leg != flown.legs.end() && leg->talker == (team ? 11798u : 11800u) && leg->taxiNodes.size() == 2 &&
                      leg->nodes.empty() && !leg->fareCopper,
                  label + ": the flight is not the talker's");
        }
        NodeCosts const costs = CostsFrom(graph, byTalk, homeMap, aStar, 600.0f);
        Point const end = byTalk.snapshot.talkFlight->to;
        std::vector<std::uint32_t> const landing = graph.NearestNodes(end.mapId, end.x, end.y, end.z, 1);
        check(!landing.empty() && landing.front() < costs.seconds.size() && costs.seconds[landing.front()] < 450.0f,
              label + ": the search without a goal does not price the landing's node from the flight");
        Request refusedTalk = byTalk;
        RefuseWay(refusedTalk, FailedAttempts::Way::TalkFlight);
        Result const refusedFlight = Search(graph, refusedTalk, homeMap, aStar);
        check(legCount(refusedFlight, LegType::Flight) == 0 && refusedFlight.counts.talkFlightRefused,
              label + ": a refused talk flight is taken");
        Request noTaxi = byTalk;
        noTaxi.snapshot.NoTaxi();
        check(legCount(Search(graph, noTaxi, homeMap, aStar), LegType::Flight) == 0,
              label + ": a bot that takes no taxi flies");
        Request ghost = byTalk;
        ghost.snapshot.AsGhost();
        check(legCount(Search(graph, ghost, homeMap, aStar), LegType::Flight) == 0, label + ": a ghost flies");

        // From afar with the druid's teleport, no stone and no known flight points (Astranaar, Splintertree Post): the
        // teleport, a walk, the flight and a walk, quicker than the same bot's way without the flight; and no second
        // round: from Moonglade and from the flight's end on the rest of the route casts no teleport
        Request afar = byTalk;
        afar.snapshot.position = team ? Point{1, 2305.0f, -2520.0f, 104.0f} : Point{1, 2745.0f, -378.0f, 108.0f};
        afar.snapshot.hasHearthstone = false;
        afar.snapshot.teleports = {{18960, {1, 7991.88f, -2679.84f, 512.1f}, 10.0f, 0}};
        Result const round = Search(graph, afar, homeMap, aStar);
        if (sound(round, afar, label + " druid from afar"))
        {
            optimal(round, afar, homeMap, label + " druid from afar");
            check(round.legs.size() == 4 && round.legs[0].type == LegType::Teleport &&
                      round.legs[1].type == LegType::Walk && round.legs[2].type == LegType::Flight &&
                      round.legs[2].talker && round.legs[3].type == LegType::Walk,
                  label + ": from afar not teleport, walk, flight, walk: " + describe(round));
            Request grounded = afar;
            grounded.snapshot.talkFlight.reset();
            Result const byFoot = Search(graph, grounded, homeMap, aStar);
            check(!byFoot.ok || round.totalSeconds < byFoot.totalSeconds,
                  label + ": the round by Moonglade is no quicker than the way without the flight");
            notes.push_back(label + " from afar: " + num(round.totalSeconds) + " s, without the flight " +
                            (byFoot.ok ? num(byFoot.totalSeconds) + " s" : FailureWord(byFoot.failure)));
        }
        for (Point const& at : {Point{1, 7991.88f, -2679.84f, 512.1f}, end})
        {
            Request onward = afar;
            onward.snapshot.position = at;
            Result const rest = Search(graph, onward, homeMap, aStar);
            check(rest.ok && legCount(rest, LegType::Teleport) == 0 &&
                      legCount(rest, LegType::Flight) == (Distance(at, end) < 1.0f ? 0u : 1u),
                  label + ": a second round on the way: " + describe(rest));
        }
    }

    // c3) Death Gate (KD4a): the table names it for the death knight alone, and a death knight in either capital
    //     reaches a trainer on the hold's lower level by the gate and a walk (the landing is spell 53822's, as the core
    //     reads it over the gate); without the spell the route holds no teleport
    check(std::count_if(CLASS_TELEPORTS.begin(), CLASS_TELEPORTS.end(), [](ClassTeleportSpell const& entry)
                        { return entry.spell == 50977 && entry.classId == 6; }) == 1,
          "c3) Death Gate is not the death knight's class teleport");
    Point const capitals[] = {{0, -9003.46f, 870.031f, 29.6206f}, {1, 1469.85f, -4221.52f, 58.9939f}};
    for (std::uint8_t team = 0; team < 2; ++team)
    {
        Snapshot knight;
        knight.position = capitals[team];
        knight.team = team;
        knight.level = 58;
        knight.money = 10000;
        Request toTrainer{knight, {0, 2527.73f, -5549.21f, 377.185f}};
        check(legCount(Search(graph, toTrainer, StuckEdges{}, aStar), LegType::Teleport) == 0,
              "c3) a teleport leg without Death Gate");
        toTrainer.snapshot.teleports.push_back({50977, {0, 2353.53f, -5665.82f, 382.249f}, 10.0f, 0});
        Result const gated = Search(graph, toTrainer, StuckEdges{}, aStar);
        if (sound(gated, toTrainer, "c3) capital -> Ebon Hold's trainer, Death Gate known"))
            check(gated.legs.size() == 2 && gated.legs.front().type == LegType::Teleport &&
                      gated.legs.front().object == 50977 && gated.legs.back().type == LegType::Walk,
                  "c3) the route is not Death Gate, then a walk: " + describe(gated));
    }

    // d) Stuck edges: flag the first graph edge of the walk in a); one flag makes it dearer or avoided, three skip it,
    //    and the book's flags expire after the avoid window
    std::uint32_t flaggedFrom = TravelGraph::NO_NODE;
    std::uint32_t flaggedTo = TravelGraph::NO_NODE;
    for (Leg const& leg : walked.legs)
    {
        if (leg.type == LegType::Walk && leg.nodes.size() >= 2)
        {
            flaggedFrom = leg.nodes[0];
            flaggedTo = leg.nodes[1];
            break;
        }
    }
    auto const uses = [&](Result const& route)
    {
        for (Leg const& leg : route.legs)
            for (std::size_t i = 1; i < leg.nodes.size(); ++i)
                if (leg.nodes[i - 1] == flaggedFrom && leg.nodes[i] == flaggedTo)
                    return true;
        return false;
    };
    if (check(walked.ok && flaggedFrom != TravelGraph::NO_NODE, "d) a walk edge to flag"))
    {
        StuckEdges once;
        once.flags[EdgeKey(flaggedFrom, flaggedTo)] = 1;
        Result const penalised = Search(graph, toIronforge, once, aStar);
        optimal(penalised, toIronforge, once, "d) one flag");
        check(penalised.ok && (penalised.totalSeconds > walked.totalSeconds || !uses(penalised)),
              "d) one flag neither costs more nor changes the route");
        StuckEdges thrice;
        thrice.flags[EdgeKey(flaggedFrom, flaggedTo)] = STUCK_SKIP_FLAGS;
        Result const avoided = Search(graph, toIronforge, thrice, aStar);
        check(!avoided.ok || !uses(avoided), "d) a skipped edge is used");

        StuckBook book;
        TravelGraphNode const& a = graph.GetNode(flaggedFrom);
        TravelGraphNode const& b = graph.GetNode(flaggedTo);
        StuckBook::Report const report{{a.mapId, a.x, a.y, a.z}, {b.mapId, b.x, b.y, b.z}};
        std::uint32_t const avoidMs = 600 * 1000;
        std::uint32_t const nowMs = 0xFFFFF000u;  // the clock wraps during the window
        std::shared_ptr<StuckEdges const> const before = book.Current();
        book.Push(report);
        check(book.Update(graph, nowMs, avoidMs) == 1, "d) the report flags no edge");
        std::shared_ptr<StuckEdges const> const flagged = book.Current();
        check(before->flags.empty() && flagged != before && flagged->flags.size() == 1 &&
                  flagged->flags.count(EdgeKey(flaggedFrom, flaggedTo)),
              "d) the book does not publish the flagged edge (the old snapshot must stay as it was)");
        Result const fromBook = Search(graph, toIronforge, *flagged, aStar);
        check(std::fabs(fromBook.totalSeconds - penalised.totalSeconds) <= 0.05f,
              "d) the book's flag costs differ from a hand-made flag");
        book.Update(graph, nowMs + avoidMs - 1000, avoidMs);
        check(book.Current()->flags.size() == 1, "d) the flag expires before the avoid window ends");
        book.Update(graph, nowMs + avoidMs + 1000, avoidMs);
        check(book.Current()->flags.empty(), "d) the flag does not expire after the avoid window");
        check(Search(graph, toIronforge, *book.Current(), aStar).totalSeconds == walked.totalSeconds,
              "d) the route is not back after the flag expired");
        book.Push({{0, 0.0f, 0.0f, 0.0f}, {0, 1.0f, 1.0f, 0.0f}});
        check(book.Update(graph, nowMs, avoidMs) == 0, "d) a destination off the graph flags an edge");
        // A follower's report names the edge: flagged although the positions match no node
        StuckBook exact;
        StuckBook::Report named;
        named.bot = {0, 0.0f, 0.0f, 0.0f};
        named.destination = {0, 1.0f, 1.0f, 0.0f};
        named.fromNode = flaggedFrom;
        named.toNode = flaggedTo;
        exact.Push(named);
        check(exact.Update(graph, nowMs, avoidMs) == 1 && exact.Current()->flags.size() == 1 &&
                  exact.Current()->flags.count(EdgeKey(flaggedFrom, flaggedTo)),
              "d) a report naming its edge does not flag exactly that edge");
        notes.push_back("d) flagged " + std::string(graph.GetName(flaggedFrom)) + " -> " +
                        std::string(graph.GetName(flaggedTo)) + ": " + num(penalised.totalSeconds) +
                        " s with one flag");
    }

    // e) Darnassus -> Stormwind leaves Kalimdor only by ship: no transport legs by default, one or more with
    //    allowTransport
    Snapshot elf = human;
    elf.position = darnassus;
    elf.hearth = darnassus;
    Request crossing{elf, stormwindInn};
    Result const stayed = Search(graph, crossing, StuckEdges{}, aStar);
    check(legCount(stayed, LegType::Transport) == 0, "e) a transport leg without allowTransport");
    notes.push_back(std::string("e) Darnassus -> Stormwind inn without transports: ") +
                    (stayed.ok ? describe(stayed) : FailureWord(stayed.failure)));
    crossing.snapshot.allowTransport = true;
    Result const sailed = Search(graph, crossing, StuckEdges{}, aStar);
    if (sound(sailed, crossing, "e) Darnassus -> Stormwind inn with transports"))
    {
        optimal(sailed, crossing, StuckEdges{}, "e)");
        // The merged graph's static portals (round 2c, WT55d) lead Kalimdor -> Stormwind without a vessel
        check(legCount(sailed, LegType::Transport) + legCount(sailed, LegType::StaticPortal) +
                      legCount(sailed, LegType::Portal) >=
                  1,
              "e) no transport or portal leg with allowTransport");
    }

    // f) Determinism and A* = Dijkstra on 50 random pairs (fixed seed), every flight node known, transports allowed,
    //    both teams, the hearth ready or cooling
    //    Pairs are drawn from the nodes the tier keeps open: a closed one has no link
    std::vector<std::uint32_t> openNodes;
    for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
        if (!graph.IsClosed(index))
            openNodes.push_back(index);
    std::mt19937 random(20261109u);
    std::uniform_int_distribution<std::uint32_t> anyNode(0, static_cast<std::uint32_t>(openNodes.size() - 1));
    std::uint32_t pairs = 0;
    std::uint32_t mismatches = 0;
    std::uint32_t unstable = 0;
    std::uint64_t expandedAStar = 0;
    std::uint64_t expandedDijkstra = 0;
    double microsAStar = 0.0;
    double microsDijkstra = 0.0;
    using Clock = std::chrono::steady_clock;
    auto const micros = [](Clock::time_point since)
    { return std::chrono::duration<double, std::micro>(Clock::now() - since).count(); };
    for (std::uint32_t i = 0; i < 50; ++i)
    {
        TravelGraphNode const& a = graph.GetNode(openNodes[anyNode(random)]);
        TravelGraphNode const& b = graph.GetNode(openNodes[anyNode(random)]);
        Snapshot traveller = human;
        traveller.position = {a.mapId, a.x, a.y, a.z};
        traveller.team = static_cast<std::uint8_t>(i % 2);
        traveller.level = static_cast<std::uint8_t>(10 + (i * 7) % 71);
        traveller.money = 1000000;
        traveller.knownTaxi.fill(0xFFFFFFFFu);
        traveller.allowTransport = true;
        traveller.hearthCooldownMs = (i % 3) ? 0 : 20 * 60 * 1000;
        Request const pair{traveller, {b.mapId, b.x, b.y, b.z}};
        Clock::time_point const started = Clock::now();
        Result const first = Search(graph, pair, StuckEdges{}, aStar);
        microsAStar += micros(started);
        Result const again = Search(graph, pair, StuckEdges{}, aStar);
        Clock::time_point const reset = Clock::now();
        Result const reference = Search(graph, pair, StuckEdges{}, dijkstraParams);
        microsDijkstra += micros(reset);
        bool stable =
            first.ok == again.ok && first.totalSeconds == again.totalSeconds && first.legs.size() == again.legs.size();
        for (std::size_t leg = 0; stable && leg < first.legs.size(); ++leg)
            stable = first.legs[leg].nodes == again.legs[leg].nodes && first.legs[leg].type == again.legs[leg].type;
        unstable += stable ? 0 : 1;
        if (first.ok != reference.ok ||
            std::fabs(first.totalSeconds - reference.totalSeconds) > 0.001f * reference.totalSeconds + 0.05f)
        {
            ++mismatches;
            notes.push_back("f) mismatch: pair " + std::to_string(i) + " " + std::to_string(a.id) + " -> " +
                            std::to_string(b.id) + ": A* " + num(first.totalSeconds) + " s, Dijkstra " +
                            num(reference.totalSeconds) + " s");
        }
        pairs += first.ok ? 1 : 0;
        expandedAStar += first.expandedNodes;
        expandedDijkstra += reference.expandedNodes;
    }
    check(unstable == 0, "f) " + std::to_string(unstable) + " pairs gave different routes twice");
    check(mismatches == 0, "f) " + std::to_string(mismatches) + " A*/Dijkstra mismatches (see the notes)");
    check(pairs >= 25, "f) only " + std::to_string(pairs) + " of 50 random pairs have a route");
    notes.push_back("f) 50 random pairs: " + std::to_string(pairs) + " routed, " + std::to_string(mismatches) +
                    " A*/Dijkstra mismatches, expanded A* " + std::to_string(expandedAStar / 50) + " / Dijkstra " +
                    std::to_string(expandedDijkstra / 50) + " per search, " + num(microsAStar / 50.0) + " / " +
                    num(microsDijkstra / 50.0) + " us per search");

    // h) The fare budget. The core charges a taxi chain's total up front and every flight of a route draws on the same
    //    purse: find a route with a flight leg of several hops (every flight node known, thrift 0 so fares weigh no
    //    time and only the purse decides), then give the bot one copper less than the route's fares. Every hop alone
    //    is still affordable, yet the new route's flights must fit the purse. A route with two flight legs gets the
    //    same check when the random pairs find one
    auto const dearestHop = [&graph](Leg const& leg)
    {
        std::uint32_t dearest = 0;
        for (std::size_t i = 1; leg.type == LegType::Flight && i < leg.nodes.size(); ++i)
            for (TravelGraphLink const& link : graph.LinksOf(leg.nodes[i - 1]))
                if (link.to == leg.nodes[i])
                    if (TravelTaxiPath const* path = graph.TaxiPathOf(link))
                        dearest = std::max(dearest, path->price);
        return dearest;
    };
    Snapshot spender = human;
    spender.money = 1000000;
    spender.thrift = 0;
    spender.knownTaxi.fill(0xFFFFFFFFu);
    spender.hasHearthstone = false;
    std::mt19937 fareRandom(20261110u);
    bool chained = false;
    bool twoLegs = false;
    for (std::uint32_t i = 0; i < 600 && !(chained && twoLegs); ++i)
    {
        TravelGraphNode const& a = graph.GetNode(openNodes[anyNode(fareRandom)]);
        TravelGraphNode const& b = graph.GetNode(openNodes[anyNode(fareRandom)]);
        Request request{spender, {b.mapId, b.x, b.y, b.z}};
        request.snapshot.position = {a.mapId, a.x, a.y, a.z};
        request.snapshot.team = static_cast<std::uint8_t>(i % 2);
        Result const free = Search(graph, request, StuckEdges{}, aStar);
        std::uint32_t const total = RouteFare(free);
        std::uint32_t hop = 0;
        bool severalHops = false;
        for (Leg const& leg : free.legs)
        {
            hop = std::max(hop, dearestHop(leg));
            severalHops = severalHops || (leg.type == LegType::Flight && leg.taxiNodes.size() >= 3);
        }
        bool const several = legCount(free, LegType::Flight) >= 2;
        if (!free.ok || total <= hop || ((!severalHops || chained) && (!several || twoLegs)))
            continue;
        request.snapshot.money = total - 1;
        Result const tight = Search(graph, request, StuckEdges{}, aStar);
        bool legsFit = true;
        for (Leg const& leg : tight.legs)
            legsFit = legsFit && leg.fareCopper <= request.snapshot.money;
        std::string const label = std::string("h) ") + (severalHops ? "a chain of hops" : "") +
                                  (severalHops && several ? ", " : "") + (several ? "two flight legs" : "");
        check(legsFit && RouteFare(tight) <= request.snapshot.money,
              label + ": a route paying " + std::to_string(RouteFare(tight)) + "c from a purse of " +
                  std::to_string(request.snapshot.money) + "c");
        notes.push_back(label + " " + std::to_string(a.id) + " -> " + std::to_string(b.id) + ", dearest hop " +
                        std::to_string(hop) + "c, fares " + std::to_string(total) + "c: " + describe(free) +
                        " | purse " + std::to_string(request.snapshot.money) +
                        "c: " + (tight.ok ? describe(tight) : FailureWord(tight.failure)));
        chained = chained || severalHops;
        twoLegs = twoLegs || several;
    }
    check(chained, "h) no route with a flight leg of several hops among 600 random pairs");
    if (!twoLegs)
        notes.push_back("h) no route with two separate flight legs among the random pairs");
    // j) Start areas and avoided edges (WT10e-2): a level-1 bot in each race's start area walks to its first town (a
    //    route the graph lacks is noted), and an edge the trip avoids after deaths is not used
    struct StartArea
    {
        char const* name;
        std::uint8_t team;
        Point start;
        Point town;
    };
    StartArea const starts[] = {
        {"Northshire -> Goldshire", 0, {0, -8949.95f, -132.49f, 83.53f}, goldshire},
        {"Coldridge Valley -> Kharanos", 0, {0, -6240.32f, 331.03f, 382.76f}, {0, -5601.6f, -531.2f, 399.65f}},
        {"Shadowglen -> Dolanaar", 0, {1, 10311.3f, 832.46f, 1326.41f}, {1, 9886.0f, 974.0f, 1313.0f}},
        {"Ammen Vale -> Azure Watch", 0, {530, -3961.64f, -13931.2f, 100.62f}, {530, -4190.0f, -12470.0f, 44.0f}},
        {"Valley of Trials -> Razor Hill", 1, {1, -618.52f, -4251.67f, 38.72f}, {1, 320.0f, -4740.0f, 10.0f}},
        {"Camp Narache -> Bloodhoof Village", 1, {1, -2917.58f, -257.98f, 53.0f}, {1, -2300.0f, -400.0f, -9.0f}},
        {"Deathknell -> Brill", 1, {0, 1676.71f, 1678.31f, 121.67f}, {0, 2260.0f, 290.0f, 34.0f}},
        {"Sunstrider Isle -> Falconwing Square", 1, {530, 10349.6f, -6357.29f, 33.4f}, {530, 9500.0f, -6830.0f, 17.0f}},
    };
    for (StartArea const& area : starts)
    {
        Snapshot fresh;
        fresh.position = area.start;
        fresh.team = area.team;
        fresh.level = 1;
        Request const request{fresh, area.town};
        Result const route = Search(graph, request, StuckEdges{}, aStar);
        std::string const label = std::string("j) level 1, ") + area.name;
        if (route.ok)
            sound(route, request, label);
        else
            notes.push_back(label + ": no route (" + FailureWord(route.failure) + ")");
    }
    Snapshot veteran;
    veteran.position = {0, 2.7f, -857.9f, 58.9f};  // Tarren Mill
    veteran.team = 1;
    veteran.level = 80;
    veteran.money = 10000;
    Request const veteranTrip{veteran, {530, 9738.0f, -7454.0f, 13.6f}};  // Silvermoon
    Result const unbounded = Search(graph, veteranTrip, StuckEdges{}, aStar);
    if (sound(unbounded, veteranTrip, "j) level 80, Tarren Mill -> Silvermoon"))
    {
        Request avoiding = veteranTrip;
        for (Leg const& leg : unbounded.legs)
            if (leg.type == LegType::Walk && leg.nodes.size() >= 2 && avoiding.refused.empty())
                RefuseLink(avoiding, leg.nodes[1], leg.nodes[0]);  // given the other way round
        Result const around = Search(graph, avoiding, StuckEdges{}, aStar);
        Refusals const refusals = RefusalsOf(avoiding);
        bool used = false;
        for (Leg const& leg : around.legs)
            for (std::size_t i = 1; leg.type == LegType::Walk && i < leg.nodes.size(); ++i)
                used = used || refusals.AvoidsEdge(leg.nodes[i - 1], leg.nodes[i]);
        check(!avoiding.refused.empty() && !used, "j) an avoided edge is used");
        notes.push_back("j) avoided edge: " +
                        (around.ok ? describe(around) : std::string(FailureWord(around.failure))));
    }

    // l) Without the mesh's word (an estimate's request) walks off the graph are proposed by distance alone (WT56):
    //    from Thunder Bluff's foot to its mesa (64 yd across, 65 yd up) and back, no end at a node, the route is one
    //    direct walk priced as a run over its distance. From the elevator scenario's start to the inn (74 yd across,
    //    66 yd up) both ends are at nodes: the route is graph links. Without the direct walk the route runs through
    //    nodes or there is none; a goal beyond DIRECT_YARDS is no direct walk
    Point const bluffFoot{1, -1290.7f, 172.0f, 67.4f};
    Point const liftStart{1, -1279.9f, 195.38f, 69.44f};
    Point const bluffInn{1, -1274.74f, 121.51f, 134.98f};
    Point const bluffTop{1, -1283.0f, 108.0f, 132.5f};
    Snapshot climber;
    climber.position = bluffFoot;
    climber.team = 1;
    climber.level = 10;
    climber.money = 10000;
    climber.allowTransport = true;
    auto const directWalk = [](Result const& route)
    {
        return route.ok && route.legs.size() == 1 && route.legs.front().type == LegType::Walk &&
               route.legs.front().nodes.empty();
    };
    Result const climbed = Search(graph, Request{climber, bluffTop}, StuckEdges{}, aStar);
    check(directWalk(climbed), "l) Thunder Bluff foot -> mesa is not one direct walk");
    notes.push_back("l) Thunder Bluff foot -> mesa: " +
                    (climbed.ok ? describe(climbed) : std::string(FailureWord(climbed.failure))));
    Snapshot onTop = climber;
    onTop.position = bluffTop;
    check(directWalk(Search(graph, Request{onTop, bluffFoot}, StuckEdges{}, aStar)),
          "l) Thunder Bluff mesa -> foot is not one direct walk");
    climber.position = liftStart;
    Result const lifted = Search(graph, Request{climber, bluffInn}, StuckEdges{}, aStar);
    check(lifted.ok && !directWalk(lifted), "l) the elevator scenario's start -> inn, both at nodes: a direct walk");
    check(std::fabs(WalkSeconds(liftStart, bluffInn, 7.0f) - Distance(liftStart, bluffInn) / 7.0f) < 0.01f,
          "l) a walk off the graph is priced by more than its distance");
    climber.position = bluffFoot;
    Request refusedDirect{climber, bluffTop};
    RefuseWalk(refusedDirect, bluffFoot, bluffTop);  // the record's walk entry of the direct walk
    Result const around = Search(graph, refusedDirect, StuckEdges{}, aStar);
    check(!directWalk(around), "l) without the direct walk the route still walks directly");
    notes.push_back("l) Thunder Bluff foot -> mesa without the direct walk: " +
                    (around.ok ? describe(around) : std::string(FailureWord(around.failure))));
    check(!directWalk(Search(graph, Request{climber, {1, bluffFoot.x + 150.0f, bluffFoot.y, bluffFoot.z}}, StuckEdges{},
                             aStar)),
          "l) a goal 150 yd off is one direct walk");
    // l) With the mesh's word (DirectChoice, PA.26 item 2: a search bounded at GoTo::ApproachBound on the bot's map
    //    thread) the walk is direct only where that search found the way, priced by its walked yards; without one the
    //    graph decides
    climber.position = bluffFoot;
    Request measured{climber, bluffTop};
    measured.direct = {true, 90.0f};
    Result const measuredWalk = Search(graph, measured, StuckEdges{}, aStar);
    check(directWalk(measuredWalk), "l) a direct walk the mesh measured at 90 yd is not one direct walk");
    Request dearer{climber, bluffTop};
    dearer.direct = {true, 300.0f};
    Result const dear = Search(graph, dearer, StuckEdges{}, aStar);
    check(dear.ok && (!directWalk(dear) || dear.totalSeconds > measuredWalk.totalSeconds + 20.0f),
          "l) a direct walk is not priced by the mesh's walked yards");
    notes.push_back("l) Thunder Bluff foot -> mesa, the direct walk measured 300 yd: " +
                    (dear.ok ? describe(dear) : std::string(FailureWord(dear.failure))));
    Request farRound{climber, bluffTop};
    farRound.direct = {true, std::nullopt};
    Result const round = Search(graph, farRound, StuckEdges{}, aStar);
    check(!directWalk(round), "l) a direct walk the mesh found no way for within its bound is still walked directly");
    notes.push_back("l) Thunder Bluff foot -> mesa, no direct walk within the bound: " +
                    (round.ok ? describe(round) : std::string(FailureWord(round.failure))));

    // k) Fly legs (WU10) over made-up flat height maps (ground 100 yd, open but where named) around Hellfire Peninsula
    //    (Honor Hold -> Thrallmar) and the Borean Tundra (Valiance Keep -> Fizzcrank Airstrip); the same request's
    //    ground route is the reference
    auto const nodeNear = [&graph](std::uint32_t mapId, float x, float y, float z) -> Point
    {
        std::vector<std::uint32_t> const nearest = graph.NearestNodes(mapId, x, y, z, 1);
        if (nearest.empty())
            return {TravelGraph::ANY_MAP, 0.0f, 0.0f, 0.0f};
        TravelGraphNode const& node = graph.GetNode(nearest.front());
        return {node.mapId, node.x, node.y, node.z};
    };
    Point const honorHold = nodeNear(FLY_MAP_OUTLAND, -683.0f, 2657.0f, 92.0f);
    Point const thrallmar = nodeNear(FLY_MAP_OUTLAND, 228.0f, 2633.0f, 87.0f);
    Point const valianceKeep = nodeNear(FLY_MAP_NORTHREND, 2272.0f, 5200.0f, 11.0f);
    Point const fizzcrank = nodeNear(FLY_MAP_NORTHREND, 4126.0f, 5303.0f, 28.0f);
    if (!check(honorHold.mapId == FLY_MAP_OUTLAND && thrallmar.mapId == FLY_MAP_OUTLAND &&
                   valianceKeep.mapId == FLY_MAP_NORTHREND && fizzcrank.mapId == FLY_MAP_NORTHREND,
               "k) fixture nodes on Outland and Northrend"))
        return checks;
    auto const closedAt = [&graph](Point const& at)
    {
        std::vector<std::uint32_t> const nearest = graph.NearestNodes(at.mapId, at.x, at.y, at.z, 1);
        return !nearest.empty() && graph.IsClosed(nearest.front());
    };
    if (closedAt(honorHold) || closedAt(thrallmar))
    {
        notes.push_back("k) closed at this tier");
        return checks;
    }
    bool const northrendClosed = closedAt(valianceKeep) || closedAt(fizzcrank);
    if (northrendClosed)
        notes.push_back("k) Northrend closed at this tier");
    auto const groundMap = [](Point const& a, Point const& b, std::function<bool(float, float)> const& openAt,
                              std::function<float(float, float)> const& groundAt)
    {
        float const margin = 1500.0f;
        float const cell = 67.0f;
        std::int32_t const width = static_cast<std::int32_t>(std::ceil((std::fabs(a.x - b.x) + 2.0f * margin) / cell));
        std::int32_t const height = static_cast<std::int32_t>(std::ceil((std::fabs(a.y - b.y) + 2.0f * margin) / cell));
        return FlightRules::MakeMap(a.mapId, std::min(a.x, b.x) - margin, std::min(a.y, b.y) - margin, cell, width,
                                    height, groundAt, openAt);
    };
    auto const flatMap = [&groundMap](Point const& a, Point const& b, std::function<bool(float, float)> const& openAt)
    { return groundMap(a, b, openAt, [](float, float) { return 100.0f; }); };
    auto const mapSet = [](std::vector<FlightRules::HeightMap> maps)
    {
        auto set = std::make_shared<FlightRules::FlightMapSet>();
        set->maps = std::move(maps);
        return std::shared_ptr<FlightRules::FlightMapSet const>(std::move(set));
    };
    auto const flyLeg = [](Result const& route) -> Leg const*
    {
        for (Leg const& leg : route.legs)
            if (leg.type == LegType::Fly)
                return &leg;
        return nullptr;
    };
    auto const open = [](float, float) { return true; };
    auto const awayFrom = [](Point const& at, float x, float y) { return std::hypot(x - at.x, y - at.y); };

    Snapshot rider;
    rider.position = honorHold;
    rider.team = 0;
    rider.level = 70;
    rider.flyOutland = true;
    rider.flySpeed = 17.5f;  // 150% flying (riding 225)
    rider.flightStyle = FlightRules::BotFlightStyle(0.0f, 1001);
    Request const hellfire{rider, thrallmar};
    Params flying;
    flying.flightMaps = mapSet({flatMap(honorHold, thrallmar, open)});
    Request groundOnly = hellfire;  // the reference: the same bot with flying closed
    RefuseFlying(groundOnly);
    Result const ground = Search(graph, groundOnly, StuckEdges{}, aStar);
    Result const flownOver = Search(graph, hellfire, StuckEdges{}, flying);
    bool const routed = sound(ground, groundOnly, "k) Honor Hold -> Thrallmar on the ground");
    if (!routed || !sound(flownOver, hellfire, "k) Honor Hold -> Thrallmar flying"))
        return checks;
    Leg const* fly = flyLeg(flownOver);
    check(fly && legCount(flownOver, LegType::Fly) == 1, "k) no single fly leg on an open map");
    check(flownOver.totalSeconds < ground.totalSeconds, "k) flying " + num(flownOver.totalSeconds) +
                                                            " s is not quicker than walking " +
                                                            num(ground.totalSeconds) + " s");
    check(fly && fly->flightPoints.size() >= 3 && same(fly->flightPoints.front(), fly->from) &&
              same(fly->flightPoints.back(), fly->to) && fly->flightLevels >= 1 && fly->flightYards > 0.0f &&
              fly->flightClearance == rider.flightStyle.clearanceYards,
          "k) the fly leg's flight does not run from its start to its end");
    check(flownOver.flightSearches == 1, "k) " + std::to_string(flownOver.flightSearches) + " flight searches");
    notes.push_back("k) " + std::to_string(flownOver.flightSearches) + " flight searches in " +
                    num(flownOver.flightMicros) + " us");
    Params flyingDijkstra = flying;
    flyingDijkstra.heuristic = false;
    Result const flownReference = Search(graph, hellfire, StuckEdges{}, flyingDijkstra);
    check(std::fabs(flownReference.totalSeconds - flownOver.totalSeconds) <= 0.001f * flownOver.totalSeconds + 0.05f,
          "k) flying: A* " + num(flownOver.totalSeconds) + " s, Dijkstra " + num(flownReference.totalSeconds) + " s");
    // g) for fly legs: the same request twice gives the same legs and flights
    Result const flownAgain = Search(graph, hellfire, StuckEdges{}, flying);
    bool stable = flownAgain.legs.size() == flownOver.legs.size() && flownAgain.totalSeconds == flownOver.totalSeconds;
    for (std::size_t i = 0; stable && i < flownOver.legs.size(); ++i)
    {
        Leg const& a = flownOver.legs[i];
        Leg const& b = flownAgain.legs[i];
        stable = a.type == b.type && a.nodes == b.nodes && a.flightPoints.size() == b.flightPoints.size();
        for (std::size_t p = 0; stable && p < a.flightPoints.size(); ++p)
            stable = a.flightPoints[p].x == b.flightPoints[p].x && a.flightPoints[p].y == b.flightPoints[p].y &&
                     a.flightPoints[p].z == b.flightPoints[p].z;
    }
    check(stable, "k) the same request twice gave different fly legs");

    // WT61b, fly edges in the search. Without flight maps a flyer's route is priced with its fly legs, unflown
    Result const unflownOver = Search(graph, hellfire, StuckEdges{}, aStar);
    Leg const* unflownLeg = flyLeg(unflownOver);
    check(unflownOver.ok && legCount(unflownOver, LegType::Fly) == 1 && unflownLeg &&
              unflownLeg->flightPoints.empty() && unflownOver.flightSearches == 0,
          "k) without flight maps a flyer's route is not one unflown fly leg");
    // Between two outdoor points (Hellfire, west of Honor Hold -> the Temple of Telhamat, every flight master known)
    // the walker's route takes a taxi or a detour; a 280% flyer's is one fly leg, and a walker's is the one with flying
    // closed
    Snapshot swift = rider;
    swift.flySpeed = 7.0f * 3.8f;
    swift.money = 1000000;
    swift.knownTaxi.fill(0xFFFFFFFFu);
    Point const outdoorStart{FLY_MAP_OUTLAND, -815.9f, 2724.6f, 111.4f};
    Point const telhamat{FLY_MAP_OUTLAND, 199.1f, 4238.4f, 121.8f};
    swift.position = outdoorStart;
    Request const overTaxi{swift, telhamat};
    Request closedTaxi = overTaxi;
    RefuseFlying(closedTaxi);
    Snapshot walkerBot = swift;
    walkerBot.flyOutland = false;
    walkerBot.flySpeed = 0.0f;
    Request const walkerTrip{walkerBot, telhamat};
    Params wide;
    wide.flightMaps = mapSet({flatMap(outdoorStart, telhamat, open)});
    Result const taxiWalk = Search(graph, closedTaxi, StuckEdges{}, wide);
    Result const taxiFly = Search(graph, overTaxi, StuckEdges{}, wide);
    Result const walkerRoute = Search(graph, walkerTrip, StuckEdges{}, wide);
    if (sound(taxiWalk, closedTaxi, "k) Hellfire -> Telhamat, flying closed") &&
        sound(taxiFly, overTaxi, "k) Hellfire -> Telhamat flying") &&
        sound(walkerRoute, walkerTrip, "k) Hellfire -> Telhamat, a walker"))
    {
        float const straightWalk = Distance(outdoorStart, telhamat) / swift.runSpeed;
        check(legCount(taxiWalk, LegType::Flight) >= 1 || taxiWalk.totalSeconds > 1.3f * straightWalk,
              "k) fixture: the walk to Telhamat takes no taxi and no detour");
        check(taxiFly.legs.size() == 1 && legCount(taxiFly, LegType::Fly) == 1,
              "k) a flyer between two outdoor points: not one fly leg without a taxi or a walk");
        bool equal = walkerRoute.legs.size() == taxiWalk.legs.size() &&
                     std::fabs(walkerRoute.totalSeconds - taxiWalk.totalSeconds) < 0.001f;
        for (std::size_t i = 0; equal && i < walkerRoute.legs.size(); ++i)
            equal = walkerRoute.legs[i].type == taxiWalk.legs[i].type &&
                    walkerRoute.legs[i].nodes == taxiWalk.legs[i].nodes;
        check(equal, "k) a walker's route to Telhamat is not the flyer's with flying closed");
    }

    // A* = Dijkstra for flyers on 30 random pairs of Outland and Northrend nodes (no flight maps: fly edges priced,
    // unflown), and the search's cost for a flyer and a walker on the same pairs (expanded nodes, microseconds; the
    // walkers' seconds and legs summed, to compare builds)
    std::vector<std::uint32_t> flyNodes;
    for (std::uint32_t index = 0; index < graph.NodeCount(); ++index)
        if (!graph.IsClosed(index) &&
            (graph.GetNode(index).mapId == FLY_MAP_OUTLAND || graph.GetNode(index).mapId == FLY_MAP_NORTHREND))
            flyNodes.push_back(index);
    if (check(!flyNodes.empty(), "k) no nodes on Outland and Northrend"))
    {
        std::mt19937 flyRandom(20261117u);
        std::uniform_int_distribution<std::size_t> anyFlyNode(0, flyNodes.size() - 1);
        std::uint32_t flyMismatches = 0;
        std::uint32_t flyRouted = 0;
        std::uint64_t flyExpanded = 0;
        std::uint64_t walkExpanded = 0;
        double flyMicros = 0.0;
        double walkMicros = 0.0;
        double walkSeconds = 0.0;
        std::size_t walkLegs = 0;
        for (std::uint32_t i = 0; i < 30; ++i)
        {
            TravelGraphNode const& a = graph.GetNode(flyNodes[anyFlyNode(flyRandom)]);
            TravelGraphNode const& b = graph.GetNode(flyNodes[anyFlyNode(flyRandom)]);
            Snapshot pairBot = swift;
            pairBot.position = {a.mapId, a.x, a.y, a.z};
            pairBot.team = static_cast<std::uint8_t>(i % 2);
            pairBot.level = 80;
            pairBot.flyNorthrend = true;
            pairBot.allowTransport = true;
            Snapshot pairWalker = pairBot;
            pairWalker.flySpeed = 0.0f;
            Request const flyPair{pairBot, {b.mapId, b.x, b.y, b.z}};
            Request const walkPair{pairWalker, {b.mapId, b.x, b.y, b.z}};
            Clock::time_point const started = Clock::now();
            Result const flyRoute = Search(graph, flyPair, StuckEdges{}, aStar);
            flyMicros += micros(started);
            Clock::time_point const walkStarted = Clock::now();
            Result const walkRoute = Search(graph, walkPair, StuckEdges{}, aStar);
            walkMicros += micros(walkStarted);
            Result const flyReference = Search(graph, flyPair, StuckEdges{}, dijkstraParams);
            if (flyRoute.ok != flyReference.ok || std::fabs(flyRoute.totalSeconds - flyReference.totalSeconds) >
                                                      0.001f * flyReference.totalSeconds + 0.05f)
            {
                ++flyMismatches;
                notes.push_back("k) flyer mismatch: pair " + std::to_string(i) + " " + std::to_string(a.id) + " -> " +
                                std::to_string(b.id) + ": A* " + num(flyRoute.totalSeconds) + " s, Dijkstra " +
                                num(flyReference.totalSeconds) + " s");
            }
            flyRouted += flyRoute.ok ? 1 : 0;
            flyExpanded += flyRoute.expandedNodes;
            walkExpanded += walkRoute.expandedNodes;
            walkSeconds += walkRoute.ok ? walkRoute.totalSeconds : 0.0f;
            walkLegs += walkRoute.legs.size();
        }
        check(flyMismatches == 0, "k) " + std::to_string(flyMismatches) + " flyer A*/Dijkstra mismatches");
        notes.push_back("k) 30 flyer pairs: " + std::to_string(flyRouted) + " routed, " +
                        std::to_string(flyMismatches) + " mismatches, expanded flyer " +
                        std::to_string(flyExpanded / 30) + " / walker " + std::to_string(walkExpanded / 30) +
                        " per search, " + num(flyMicros / 30.0) + " / " + num(walkMicros / 30.0) +
                        " us per search; walkers " + num(walkSeconds) + " s, " + std::to_string(walkLegs) + " legs");
    }

    // A bot that cannot take off where it stands (indoors, in water, a WMO no-fly area over open cells) walks to the
    // leg's first graph node and flies from there
    Snapshot indoors = rider;
    indoors.takeoffHere = false;
    Request const fromInside{indoors, thrallmar};
    Result const walkedOut = Search(graph, fromInside, StuckEdges{}, flying);
    if (sound(walkedOut, fromInside, "k) Honor Hold indoors -> Thrallmar flying"))
    {
        Leg const* out = flyLeg(walkedOut);
        check(out && walkedOut.legs.front().type == LegType::Walk && same(walkedOut.legs.front().from, honorHold) &&
                  awayFrom(honorHold, out->from.x, out->from.y) > FLY_OWN_SPOT_YARDS &&
                  same(out->flightPoints.front(), out->from),
              "k) no takeoff here: the fly leg does not start at the first graph node after a walk");
        if (out)
            notes.push_back("k) no takeoff at Honor Hold: walk " + num(walkedOut.legs.front().seconds) +
                            " s, then fly " + num(out->seconds) + " s from " +
                            num(awayFrom(honorHold, out->from.x, out->from.y)) + " yd out");
    }

    // The replan after a takeoff refused at a node (WU11b: Dalaran's portal node lies over open cells): the bot
    // stands where its walk ended, 4 yd from the node, and no flight starts there. The trip runs from Thrallmar
    // indoors, whose walk passes two graph nodes after the refused one: the walk from Honor Hold has only one left,
    // 110 yd short of Thrallmar, a ground hop (since l)'s priced climb it no longer ends at the node 193 yd out)
    Snapshot inThrallmar = indoors;
    inThrallmar.position = thrallmar;
    Request const fromThrallmar{inThrallmar, honorHold};
    Result const refusedAt = Search(graph, fromThrallmar, StuckEdges{}, flying);
    Leg const* refused =
        sound(refusedAt, fromThrallmar, "k) Thrallmar indoors -> Honor Hold flying") ? flyLeg(refusedAt) : nullptr;
    check(refused && awayFrom(thrallmar, refused->from.x, refused->from.y) > FLY_OWN_SPOT_YARDS,
          "k) no takeoff in Thrallmar: no fly leg after a walk");
    if (refused)
    {
        Snapshot atNode = inThrallmar;
        atNode.position = {refused->from.mapId, refused->from.x + 4.0f, refused->from.y, refused->from.z};
        Request const replan{atNode, honorHold};
        Result const onward = Search(graph, replan, StuckEdges{}, flying);
        Leg const* again = sound(onward, replan, "k) replan at the refused node") ? flyLeg(onward) : nullptr;
        check(again && awayFrom(refused->from, again->from.x, again->from.y) > FLY_OWN_SPOT_YARDS,
              "k) a replan at a node where the takeoff was refused flies from it again");
        if (again)
            notes.push_back("k) replan at the refused node: fly " + num(again->seconds) + " s from " +
                            num(awayFrom(refused->from, again->from.x, again->from.y)) + " yd on");
    }

    // No-fly ground at each end: the start's own cell (the start 40 yd west and 40 yd south of Honor Hold's node, so
    //    the walk's next node, 50 yd off, lies outside it: the map's origin lies 1500 yd west of that node, so the
    //    start falls in the next cell west) and 60 yd around Thrallmar's node (the merged graph's walk passes one node
    //    90 yd out). Walk to the first open node, fly, walk in
    Point const westOfHold{FLY_MAP_OUTLAND, honorHold.x - 40.0f, honorHold.y - 40.0f, honorHold.z};
    Params towns;
    towns.flightMaps = mapSet({flatMap(honorHold, thrallmar,
                                       [&](float x, float y)
                                       {
                                           bool const startCell = std::fabs(x - westOfHold.x) <= 33.5f &&
                                                                  std::fabs(y - westOfHold.y) <= 33.5f;
                                           return !startCell && awayFrom(thrallmar, x, y) > 60.0f;
                                       })});
    Snapshot townRider = rider;
    townRider.position = westOfHold;
    Request const fromWest{townRider, thrallmar};
    Request westOnGround = fromWest;
    RefuseFlying(westOnGround);
    Result const groundWest = Search(graph, westOnGround, StuckEdges{}, aStar);
    Result const fromTown = Search(graph, fromWest, StuckEdges{}, towns);
    if (sound(groundWest, westOnGround, "k) west of Honor Hold -> Thrallmar on the ground") &&
        sound(fromTown, fromWest, "k) no-fly ground at both ends"))
    {
        Leg const* townFly = flyLeg(fromTown);
        FlightRules::HeightMap const& townMap = towns.flightMaps->maps.front();
        check(fromTown.legs.size() >= 3 && fromTown.legs.front().type == LegType::Walk &&
                  fromTown.legs.back().type == LegType::Walk && legCount(fromTown, LegType::Fly) == 1 && townFly &&
                  townMap.IsOpen(townFly->from.x, townFly->from.y) && townMap.IsOpen(townFly->to.x, townFly->to.y),
              "k) no-fly ends: not walk, fly, walk with open fly ends");
        check(fromTown.totalSeconds < groundWest.totalSeconds, "k) no-fly ends: flying is not quicker");
    }

    // A floating platform (WU11b, Dalaran): a point more than FLY_PLATFORM_YARDS above its cell's ground is no fly
    // end. The ground lies 400 yd lower within platformYards of Thrallmar (cell centres: the walk's last graph node,
    // 90 yd out in the merged graph, stays on the plain since l)'s priced climb), so its nodes there float: the
    // flight ends before them and the bot walks the rest
    float const platformYards = 60.0f;
    // Whether a point lies on the platform is read back from the map (a sunk cell), not from the radius: the cells
    // are 67 yd wide, so wherever the graph's nodes lie a fly end is never on the platform (FlyEnd is false there)
    auto const sunkAt = [](FlightRules::HeightMap const& map, float x, float y)
    { return map.IsOpen(x, y) && map.Ground(map.CellX(x), map.CellY(y)) < 0; };
    FlightRules::HeightMap const plain = flatMap(honorHold, thrallmar, open);
    check(FlyEnd(plain, {FLY_MAP_OUTLAND, honorHold.x, honorHold.y, 120.0f}) &&
              !FlyEnd(plain, {FLY_MAP_OUTLAND, honorHold.x, honorHold.y, 100.0f + FLY_PLATFORM_YARDS + 1.0f}),
          "k) platform: a point 20 yd above the ground is no fly end, or one 101 yd above is one");
    Params platform;
    platform.flightMaps =
        mapSet({groundMap(honorHold, thrallmar, open, [&](float x, float y)
                          { return awayFrom(thrallmar, x, y) <= platformYards ? -400.0f : 100.0f; })});
    Result const toPlatform = Search(graph, hellfire, StuckEdges{}, platform);
    if (sound(toPlatform, hellfire, "k) Honor Hold -> Thrallmar on a platform"))
    {
        Leg const* high = flyLeg(toPlatform);
        FlightRules::HeightMap const& sunk = platform.flightMaps->maps.front();
        check(high && toPlatform.legs.back().type == LegType::Walk && FlyEnd(sunk, high->from) &&
                  FlyEnd(sunk, high->to) && !sunkAt(sunk, high->to.x, high->to.y) &&
                  sunkAt(sunk, thrallmar.x, thrallmar.y),
              "k) platform: the fly leg does not end below the platform before a walk up");
        if (high)
            notes.push_back("k) platform at Thrallmar: the flight ends " +
                            num(awayFrom(thrallmar, high->to.x, high->to.y)) + " yd out, " +
                            num(toPlatform.legs.back().seconds) + " s walk");
    }

    // Takeoff spots on that platform (WU11b fix 7, Krasus' Landing): a bot on the platform walks straight to the spot
    // up to 40 yd off Thrallmar and flies from it; a flight to the platform lands there and walks in. Without a spot,
    // or with the bot standing at the spot unable to take off, the flight starts beyond the platform. The spot lies on
    // the way to Honor Hold, so that no graph node just beyond the platform is a nearer way to the flight than the
    // spot; how far out the platform goes there hangs on the cells, which start at the graph's own nodes
    auto const onTheWay = [&](float yards)
    {
        float const share = yards / awayFrom(thrallmar, honorHold.x, honorHold.y);
        return Point{FLY_MAP_OUTLAND, thrallmar.x + (honorHold.x - thrallmar.x) * share,
                     thrallmar.y + (honorHold.y - thrallmar.y) * share, thrallmar.z};
    };
    float spotYards = 40.0f;
    while (spotYards > 15.0f &&
           !sunkAt(platform.flightMaps->maps.front(), onTheWay(spotYards).x, onTheWay(spotYards).y))
        spotYards -= 1.0f;
    Point const spotAt = onTheWay(spotYards);
    Params spotted;
    {
        FlightRules::HeightMap withSpot = platform.flightMaps->maps.front();
        withSpot.takeoffs.push_back({spotAt.x, spotAt.y, spotAt.z});
        spotted.flightMaps = mapSet({withSpot});
    }
    check(sunkAt(platform.flightMaps->maps.front(), spotAt.x, spotAt.y),
          "k) takeoff spot: the fixture's spot lies on the platform");
    Snapshot onPlatform = rider;
    onPlatform.position = thrallmar;
    onPlatform.takeoffHere = false;
    Request const fromPlatform{onPlatform, honorHold};
    auto const viaSpot = [&](Result const& route, std::size_t walkIdx, std::size_t flyIdx)
    {
        return route.legs.size() > std::max(walkIdx, flyIdx) && route.legs[walkIdx].type == LegType::Walk &&
               route.legs[walkIdx].nodes.empty() && route.legs[flyIdx].type == LegType::Fly;
    };
    Result const offSpot = Search(graph, fromPlatform, StuckEdges{}, spotted);
    if (sound(offSpot, fromPlatform, "k) Thrallmar on a platform with a takeoff spot -> Honor Hold"))
        check(viaSpot(offSpot, 0, 1) && same(offSpot.legs[0].from, thrallmar) && same(offSpot.legs[0].to, spotAt) &&
                  same(offSpot.legs[1].from, spotAt),
              "k) takeoff spot: the bot does not walk straight to the spot and fly from it");
    Result const ontoSpot = Search(graph, hellfire, StuckEdges{}, spotted);
    if (sound(ontoSpot, hellfire, "k) Honor Hold -> Thrallmar on a platform with a takeoff spot"))
    {
        std::size_t const n = ontoSpot.legs.size();
        check(n >= 2 && viaSpot(ontoSpot, n - 1, n - 2) && same(ontoSpot.legs[n - 2].to, spotAt) &&
                  same(ontoSpot.legs[n - 1].from, spotAt) && same(ontoSpot.legs[n - 1].to, thrallmar),
              "k) takeoff spot: the flight onto the platform does not land at the spot and walk in");
    }
    auto const offBeyond = [&](Request const& request, Params const& params, std::string const& label)
    {
        Result const walked = Search(graph, request, StuckEdges{}, params);
        if (!sound(walked, request, "k) " + label))
            return;
        Leg const* off = flyLeg(walked);
        check(off && walked.legs.front().type == LegType::Walk && !walked.legs.front().nodes.empty() &&
                  !sunkAt(platform.flightMaps->maps.front(), off->from.x, off->from.y),
              "k) " + label + ": the flight does not start beyond the platform");
    };
    Request mayTakeOff = fromPlatform;
    mayTakeOff.snapshot.takeoffHere = true;
    offBeyond(mayTakeOff, platform, "a platform without a spot");
    Request atSpot = fromPlatform;
    atSpot.snapshot.position = {FLY_MAP_OUTLAND, spotAt.x + 3.0f, spotAt.y, spotAt.z};
    offBeyond(atSpot, spotted, "the bot at the spot, unable to take off");

    if (!northrendClosed)
    {
        // Dalaran on the shipped graph (WU11b fix 7): the walk from Runeweaver Square to Wintergarde Keep steps down
        // from the city to Crystalsong Forest, which no bot can walk. Over a flat map (ground 150 yd) with the takeoff
        // spot of Krasus' Landing (taxi node 310) the bot walks there straight and flies from it
        Point const runeweaver{FLY_MAP_NORTHREND, 5818.7f, 642.9f, 647.9f};
        Point const wintergarde{FLY_MAP_NORTHREND, 3712.4f, -694.9f, 215.4f};
        Point const krasus{FLY_MAP_NORTHREND, 5813.9f, 449.1f, 658.8f};
        Snapshot dalaran = rider;
        dalaran.position = runeweaver;
        dalaran.level = 77;
        dalaran.flyNorthrend = true;
        dalaran.takeoffHere = false;
        Request const fromDalaran{dalaran, wintergarde};
        FlightRules::HeightMap crystalsongMap =
            groundMap(runeweaver, wintergarde, open, [](float, float) { return 150.0f; });
        Params crystalsong;
        crystalsong.flightMaps = mapSet({crystalsongMap});
        crystalsongMap.takeoffs.push_back({krasus.x, krasus.y, krasus.z});
        Params landing;
        landing.flightMaps = mapSet({crystalsongMap});
        Result const dalaranBare = Search(graph, fromDalaran, StuckEdges{}, crystalsong);
        Result const dalaranFlown = Search(graph, fromDalaran, StuckEdges{}, landing);
        // Without the spot, a fly leg on the platform is an air link from a node the build marked outdoors
        Leg const* bare = flyLeg(dalaranBare);
        check(!bare || FlyEnd(crystalsongMap, bare->from) ||
                  (bare->air && !bare->nodes.empty() && graph.GetNode(bare->nodes.front()).outdoor == 1),
              "k) Dalaran without a takeoff spot: a platform fly leg is no air link from an outdoor node");
        notes.push_back(std::string("k) Runeweaver Square -> Wintergarde without a takeoff spot: ") +
                        (dalaranBare.ok ? describe(dalaranBare) : FailureWord(dalaranBare.failure)));
        if (sound(dalaranFlown, fromDalaran, "k) Runeweaver Square -> Wintergarde via Krasus' Landing"))
        {
            check(viaSpot(dalaranFlown, 0, 1) && same(dalaranFlown.legs[0].from, runeweaver) &&
                      same(dalaranFlown.legs[0].to, krasus) && same(dalaranFlown.legs[1].from, krasus),
                  "k) Dalaran: the bot does not walk to Krasus' Landing and fly from there");
            if (viaSpot(dalaranFlown, 0, 1))
                notes.push_back("k) Dalaran: walk " + num(dalaranFlown.legs[0].seconds) +
                                " s to Krasus' Landing, fly " + num(dalaranFlown.legs[1].seconds) + " s, " +
                                num(dalaranFlown.totalSeconds) + " s in all");
        }
    }

    // A hop under 150 yd stays on the ground, straight (90 yd) or through nodes (140 yd), without a flight search
    for (float const yards : {90.0f, 140.0f})
    {
        Request const hop{rider, {FLY_MAP_OUTLAND, honorHold.x + yards, honorHold.y, honorHold.z}};
        Result const hopped = Search(graph, hop, StuckEdges{}, flying);
        check(hopped.ok && legCount(hopped, LegType::Fly) == 0 && hopped.flightSearches == 0,
              "k) a hop of " + num(yards) + " yd is flown or searched");
    }

    // The fallbacks keep the ground route: flying refused, no flying speed, no height map of the bot's map, a closed
    // map, and a goal on a void-ringed island (open within 150 yd, closed from 150 to 450 yd: the flight search finds
    // no path)
    //    (each failed flight closes its fly edge's ends, FLY_TRIES searches, then the last one walks)
    auto const walksAsGround = [&](Request const& request, Params const& params, std::string const& label, bool failing)
    {
        Result const kept = Search(graph, request, StuckEdges{}, params);
        bool const searches =
            failing ? kept.flightSearches >= 1 && kept.flightSearches <= FLY_TRIES : kept.flightSearches == 0;
        check(kept.ok && legCount(kept, LegType::Fly) == 0 && searches &&
                  std::fabs(kept.totalSeconds - ground.totalSeconds) < 0.01f,
              "k) " + label + ": not the ground route (" + std::to_string(kept.flightSearches) + " searches)");
    };
    Request grounded = hellfire;
    RefuseFlying(grounded);
    walksAsGround(grounded, flying, "flying refused", false);
    Request slow = hellfire;
    slow.snapshot.flySpeed = 0.0f;
    walksAsGround(slow, flying, "no flying speed", false);
    Params elsewhere;
    elsewhere.flightMaps = mapSet({flatMap(valianceKeep, fizzcrank, open)});
    walksAsGround(hellfire, elsewhere, "no Outland height map", false);
    Params closed;
    closed.flightMaps = mapSet({flatMap(honorHold, thrallmar, [](float, float) { return false; })});
    walksAsGround(hellfire, closed, "a closed map", false);
    Params ringed;
    ringed.flightMaps = mapSet({flatMap(honorHold, thrallmar,
                                        [&](float x, float y)
                                        {
                                            float const yards = awayFrom(thrallmar, x, y);
                                            return yards < 150.0f || yards > 450.0f;
                                        })});
    walksAsGround(hellfire, ringed, "a void-ringed goal", true);

    if (!northrendClosed)
    {
        // Northrend: without Cold Weather Flying the snapshot allows no flying there; with it the tundra is flown
        Params both;
        both.flightMaps = mapSet({flatMap(honorHold, thrallmar, open), flatMap(valianceKeep, fizzcrank, open)});
        Snapshot northerner = rider;
        northerner.position = valianceKeep;
        Request const borean{northerner, fizzcrank};
        Result const noColdWeather = Search(graph, borean, StuckEdges{}, both);
        if (sound(noColdWeather, borean, "k) Valiance Keep -> Fizzcrank without Cold Weather Flying"))
            check(legCount(noColdWeather, LegType::Fly) == 0 && noColdWeather.flightSearches == 0,
                  "k) Northrend without Cold Weather Flying: a fly leg");
        Request coldWeather = borean;
        coldWeather.snapshot.flyNorthrend = true;
        Result const flownNorth = Search(graph, coldWeather, StuckEdges{}, both);
        if (sound(flownNorth, coldWeather, "k) Valiance Keep -> Fizzcrank with Cold Weather Flying") &&
            noColdWeather.ok)
            check(legCount(flownNorth, LegType::Fly) == 1 && flownNorth.totalSeconds < noColdWeather.totalSeconds,
                  "k) Northrend with Cold Weather Flying: no quicker fly leg");
    }
    return checks;
}

// g) The service under load: four threads submit 150 requests each (50 random pairs, 3 rounds while this thread
//    republishes a stuck flag on one of their walk edges) to a four-worker service. Every answer must be the
//    single-thread search with or without that flag. Then each thread submits a search and, without waiting, a
//    second one, 49 times: the second's answer must arrive though it can finish first. Returns the number of checks
inline std::uint32_t ServiceSelftest(TravelGraph const& graph, std::vector<std::string>& failures,
                                     std::vector<std::string>& notes)
{
    constexpr std::uint32_t THREADS = 4;
    constexpr std::uint32_t PAIRS = 50;
    constexpr std::uint32_t TOGGLED_ROUNDS = 3;
    constexpr auto ANSWER_DEADLINE = std::chrono::seconds(30);

    std::uint32_t checks = 0;
    auto const check = [&checks, &failures](bool ok, std::string const& what)
    {
        ++checks;
        if (!ok)
            failures.push_back(what);
        return ok;
    };
    if (!check(graph.IsReady(), "g) graph ready"))
        return checks;

    StuckBook book;
    {
        TravelGraph const idle;
        RouteService unready(idle, book);
        unready.Start(1);
        check(!unready.Submit(1, Request{}, Params{}), "g) a service on a graph that is not ready accepts a request");
        RouteService stopped(graph, book);
        check(!stopped.Submit(1, Request{}, Params{}), "g) a service that was never started accepts a request");
    }

    // The pairs of f) with the hearth ready, and a walk edge one of their routes uses
    std::mt19937 random(20261109u);
    std::uniform_int_distribution<std::uint32_t> anyNode(0, static_cast<std::uint32_t>(graph.NodeCount() - 1));
    std::vector<Request> requests;
    for (std::uint32_t i = 0; i < PAIRS; ++i)
    {
        TravelGraphNode const& a = graph.GetNode(anyNode(random));
        TravelGraphNode const& b = graph.GetNode(anyNode(random));
        Snapshot traveller;
        traveller.position = {a.mapId, a.x, a.y, a.z};
        traveller.team = static_cast<std::uint8_t>(i % 2);
        traveller.level = static_cast<std::uint8_t>(10 + (i * 7) % 71);
        traveller.money = 1000000;
        traveller.knownTaxi.fill(0xFFFFFFFFu);
        traveller.allowTransport = true;
        requests.push_back({traveller, {b.mapId, b.x, b.y, b.z}});
    }
    Params const params;
    std::vector<Result> plain;
    StuckBook::Report report{};
    bool edge = false;
    for (Request const& request : requests)
    {
        plain.push_back(Search(graph, request, StuckEdges{}, params));
        for (Leg const& leg : plain.back().legs)
        {
            if (edge || leg.type != LegType::Walk || leg.nodes.size() < 2)
                continue;
            TravelGraphNode const& from = graph.GetNode(leg.nodes[0]);
            TravelGraphNode const& to = graph.GetNode(leg.nodes[1]);
            report = {{from.mapId, from.x, from.y, from.z}, {to.mapId, to.x, to.y, to.z}};
            edge = true;
        }
    }
    std::uint32_t const avoidMs = 600 * 1000;
    std::uint32_t nowMs = 1000;
    book.Push(report);
    if (!check(edge && book.Update(graph, nowMs, avoidMs) == 1, "g) no walk edge to flag"))
        return checks;
    std::shared_ptr<StuckEdges const> const flaggedEdges = book.Current();
    std::vector<Result> flagged;
    std::uint32_t differ = 0;
    for (std::size_t i = 0; i < requests.size(); ++i)
    {
        flagged.push_back(Search(graph, requests[i], *flaggedEdges, params));
        differ += flagged.back().totalSeconds != plain[i].totalSeconds ? 1 : 0;
    }

    std::atomic<std::uint32_t> sinkCalls{0};
    std::atomic<std::uint32_t> togglesSeen{0};
    std::atomic<std::uint32_t> inToggledRounds{THREADS};
    std::atomic<std::uint32_t> wrong{0};
    std::atomic<std::uint32_t> lost{0};
    std::atomic<std::uint32_t> withFlag{0};
    std::atomic<std::uint32_t> staleTaken{0};
    RouteService service(graph, book);
    service.Start(THREADS, [&sinkCalls](std::uint64_t, std::uint64_t, std::uint32_t, float) { ++sinkCalls; });

    // The consumer's loop (WT8): poll, drop an answer to an older request of the bot, keep polling
    auto const answerFor = [&](RouteService& on, std::uint64_t bot, std::uint32_t requestId) -> std::optional<Answer>
    {
        auto const deadline = RouteService::Clock::now() + ANSWER_DEADLINE;
        while (RouteService::Clock::now() < deadline)
        {
            std::optional<Answer> answer = on.TryTake(bot);
            if (answer && answer->requestId == requestId)
                return answer;
            if (answer)
                ++staleTaken;
            else
                std::this_thread::yield();
        }
        return std::nullopt;
    };
    auto const ask = [&](std::uint64_t bot, std::uint32_t requestId, std::size_t pair) -> std::optional<Answer>
    {
        Request request = requests[pair];
        request.snapshot.requestId = requestId;
        if (!service.Submit(bot, request, params))
            return std::nullopt;
        return answerFor(service, bot, requestId);
    };
    auto const same = [](Result const& a, Result const& b)
    {
        if (a.ok != b.ok || a.totalSeconds != b.totalSeconds || a.legs.size() != b.legs.size())
            return false;
        for (std::size_t leg = 0; leg < a.legs.size(); ++leg)
            if (a.legs[leg].type != b.legs[leg].type || a.legs[leg].nodes != b.legs[leg].nodes)
                return false;
        return true;
    };
    auto const submitter = [&](std::uint32_t thread)
    {
        std::uint64_t const bot = thread + 1;
        std::uint32_t requestId = 0;
        auto const judge = [&](std::optional<Answer> const& answer, std::size_t pair)
        {
            if (!answer)
            {
                ++lost;
                return;
            }
            bool const asPlain = same(answer->result, plain[pair]);
            bool const asFlagged = same(answer->result, flagged[pair]);
            wrong += asPlain || asFlagged ? 0 : 1;
            withFlag += asFlagged && !asPlain ? 1 : 0;
        };
        for (std::uint32_t round = 0; round < TOGGLED_ROUNDS; ++round)
            for (std::uint32_t pair = 0; pair < PAIRS; ++pair)
                judge(ask(bot, ++requestId, pair), pair);
        --inToggledRounds;
        // Two requests without waiting: a search, then the last pair. A gap of 0-75 us lets a worker take the first
        // before the second replaces it, so both run at once and the second can finish first
        for (std::uint32_t pair = 0; pair + 1 < PAIRS; ++pair)
        {
            Request first = requests[pair];
            first.snapshot.requestId = ++requestId;
            Request second = requests[PAIRS - 1];
            second.snapshot.requestId = ++requestId;
            bool submitted = service.Submit(bot, first, params);
            auto const gapEnd = RouteService::Clock::now() + std::chrono::microseconds(25 * (pair % 4));
            while (RouteService::Clock::now() < gapEnd)
                std::this_thread::yield();
            submitted = service.Submit(bot, second, params) && submitted;
            if (!submitted)
            {
                ++lost;
                continue;
            }
            judge(answerFor(service, bot, requestId), PAIRS - 1);
        }
    };
    std::vector<std::thread> threads;
    for (std::uint32_t thread = 0; thread < THREADS; ++thread)
        threads.emplace_back(submitter, thread);
    // The world thread's part: expire the flag, flag the edge again, each a new publication, while searches run
    while (inToggledRounds.load() != 0)
    {
        nowMs += avoidMs + 1000;
        book.Update(graph, nowMs, avoidMs);
        book.Push(report);
        book.Update(graph, nowMs, avoidMs);
        togglesSeen += 2;
        std::this_thread::yield();
    }
    for (std::thread& thread : threads)
        thread.join();
    service.Stop();  // joins the workers: an unwaited first request may still run
    service.Stop();  // twice is harmless
    ServiceStats const stats = service.Stats();

    // The unwaited round submits two requests and awaits one answer, 49 times
    std::uint32_t const awaited = THREADS * PAIRS * TOGGLED_ROUNDS + THREADS * (PAIRS - 1);
    std::uint32_t const asked = awaited + THREADS * (PAIRS - 1);
    check(lost == 0, "g) " + std::to_string(lost.load()) + " of " + std::to_string(awaited) +
                         " awaited answers did not arrive within the deadline");
    check(wrong == 0, "g) " + std::to_string(wrong.load()) +
                          " answers differ from the single-thread search with and without the flag");
    // A request replaced while it waited is never searched
    check(stats.requests == asked && stats.searches + stats.replaced == asked,
          "g) the counters do not add up: " + std::to_string(stats.requests) + " requests, " +
              std::to_string(stats.searches) + " searches, " + std::to_string(stats.replaced) + " replaced");
    check(sinkCalls == asked - stats.replaced, "g) the sink ran " + std::to_string(sinkCalls.load()) + " times");
    notes.push_back("g) " + std::to_string(asked) + " requests on " + std::to_string(THREADS) +
                    " workers: " + std::to_string(stats.searches) + " searches, " + std::to_string(withFlag.load()) +
                    " answers with the flag (" + std::to_string(differ) + " of " + std::to_string(PAIRS) +
                    " pairs change with it), " + std::to_string(togglesSeen.load()) +
                    " publications, unwaited pairs: " + std::to_string(stats.replaced) + " replaced, " +
                    std::to_string(stats.superseded) + " older answers not kept, " + std::to_string(staleTaken.load()) +
                    " taken and dropped; search p50/p95 " + std::to_string(stats.searchP50Us) + "/" +
                    std::to_string(stats.searchP95Us) + " us");
    return checks;
}
}  // namespace TravelRoute

#endif
