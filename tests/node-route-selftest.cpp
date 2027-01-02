/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the quest route on travel graph nodes (questing-2 QS24b). Part 1, NodeOffers.h: what a node offers
// in a stay, the offers listed need-first, the gap `unreached` and the place keys, on planted graphs and node targets
// with the real search without a goal (TravelRoute::CostsFrom). Generated worlds (the seed is printed; argv[1]
// replays it) are held against the invariants: the listed offers equal each node offered alone over all needs, no
// need is credited above its count left, no kind above its supply, the stay is never exceeded, and the input's row
// order changes nothing. The hand-built cases are worked by hand.
//
// The needs, the takes and KillValues themselves are quest-fields-selftest.cpp's.
//
// Part 2, NodeRoute.h: the route's steps, one search each, the order on its node, at hand, the gap. Generated routes
// (quests, a log and the takes over a grid of nodes that hold the spawns within reach; the seed is the given one with
// ROUTE_SALT's bits flipped) are replayed stop by stop with the log as the plan expects it (Route::Advance), and each
// stop is asked again of the node offered alone with the harness's own questions.
//
// Part 3 (QS24c), GoalRoute.h's build on nodes as Goals::PlanGoals calls it, the search the job's (PlannerRouteCost.h's
// NodeSearch): GoalRoutes' invariants on the generated routes' worlds (the bot sometimes mounted), GoalRouteTakes (the
// parts are the node build's six, the meter's counts), AtHandMounted (the ender at place at the speed the
// search walks) and a failed later step (the stops before it stay).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel /I src/Ai/Awareness
//     tests/node-route-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "DangerRules.h"
#include "GoalInterface.h"
#include "GoalRoute.h"
#include "KillValues.h"
#include "NodeOffers.h"
#include "NodeRoute.h"
#include "NodeTargets.h"
#include "NodeZones.h"
#include "PlannerRouteCost.h"
#include "QuestFields.h"
#include "QuestTakeFixture.h"
#include "RouteRules.h"
#include "TravelGraph.h"

using namespace Planner;
using namespace Planner::QuestFields;

namespace
{
constexpr std::uint32_t DEFAULT_SEED = 20261130;
constexpr std::size_t WORLDS = 400;
constexpr std::uint32_t MAP_A = 0;
constexpr std::uint32_t MAP_B = 1;
constexpr float RUN_SPEED = 7.0f;  // yards per second
constexpr float STAY = 5.0f;       // minutes
constexpr float BOUND_SECONDS = NodeRoute::BOUND_MINUTES * SECONDS_PER_MINUTE;
constexpr std::uint8_t TRIGGER = static_cast<std::uint8_t>(NodeTargetKind::AreaTrigger);
constexpr std::uint8_t FLOOR = static_cast<std::uint8_t>(NodeTargetKind::Floor);
constexpr std::uint32_t VESSEL = 20808;             // a ship between two maps (Planting::Vessel)
constexpr std::uint32_t VESSEL_PERIOD_MS = 240000;  // an explicit test period: the wait is half of it
constexpr float VESSEL_RIDE_S = 90.0f;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

bool Near(float a, double b) { return std::fabs(static_cast<double>(a) - b) <= 1e-3 * std::max(1.0, std::fabs(b)); }

// One invariant over every generated world: the first violation names its world so it replays alone
struct Invariant
{
    explicit Invariant(char const* text) : name(text) {}

    char const* name;
    std::uint32_t checked{0};
    std::uint32_t broken{0};
    std::size_t firstWorld{0};
    std::string firstWhat;

    void Note(bool ok, std::size_t world, std::string const& what)
    {
        ++checked;
        if (ok)
            return;
        if (!broken++)
        {
            firstWorld = world;
            firstWhat = what;
        }
    }
};

struct Gen
{
    std::mt19937 random;

    int Int(int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); }
    float Real(float low, float high) { return std::uniform_real_distribution<float>(low, high)(random); }
    bool Chance(float p) { return Real(0.0f, 1.0f) < p; }
    std::uint32_t Pick(std::uint32_t first, std::uint32_t count)
    {
        return first + static_cast<std::uint32_t>(Int(0, static_cast<int>(count) - 1));
    }
};

// --- A planted world: graph nodes with walk links, and what the nodes hold

struct Planting
{
    struct At
    {
        std::uint32_t id{0};
        std::uint32_t map{0};
        float x{0.0f};
        float y{0.0f};
        float z{0.0f};
    };

    std::vector<At> nodes;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> links;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> rides;  // a ship's two stops (Vessel)
    std::vector<FieldSpawn> spawns;                              // spawns[guid - 1]
    std::vector<NodeTargetRow> rows;

    void Node(std::uint32_t id, float x, float y = 0.0f, float z = 0.0f, std::uint32_t map = MAP_A)
    {
        nodes.push_back({id, map, x, y, z});
    }

    void Link(std::uint32_t a, std::uint32_t b) { links.emplace_back(a, b); }

    // A ship between the two nodes, its stops, as route-rules selftest plants one: the bot waits half its period and
    // rides VESSEL_RIDE_S (a search with transport: CostsAt)
    void Vessel(std::uint32_t a, std::uint32_t b) { rides.emplace_back(a, b); }

    void Row(std::uint32_t node, std::uint8_t kind, std::uint64_t key)
    {
        NodeTargetRow row;
        row.node = node;
        row.kind = kind;
        row.key = key;
        row.walkedYards = 30;
        rows.push_back(row);
    }

    // One spawn held by the node; its guid, for a second node that holds it too (Row)
    std::uint32_t Spawn(std::uint32_t node, FieldKind kind, std::uint32_t entry, std::uint32_t respawn = 300,
                        float share = 1.0f)
    {
        FieldSpawn spawn;
        spawn.kind = kind;
        spawn.entry = entry;
        spawn.respawnSecs = respawn;
        spawn.share = share;
        spawn.guid = static_cast<std::uint32_t>(spawns.size()) + 1;
        spawns.push_back(spawn);
        Row(node, static_cast<std::uint8_t>(kind), spawn.guid);
        return spawn.guid;
    }

    void Spawns(std::uint32_t node, std::uint32_t entry, int count, std::uint32_t respawn = 300)
    {
        for (int i = 0; i < count; ++i)
            Spawn(node, FieldKind::Creature, entry, respawn);
    }

    At const* Find(std::uint32_t id) const
    {
        for (At const& node : nodes)
            if (node.id == id)
                return &node;
        return nullptr;
    }

    Place PlaceOf(std::uint32_t id) const
    {
        At const* node = Find(id);
        return node ? Place{node->map, node->x, node->y, node->z} : Place{};
    }
};

struct World
{
    TravelGraph graph;
    std::optional<NodeTargets> targets;
};

NodeTargets TargetsOf(Planting const& p, std::vector<NodeTargetRow> const& rows, std::vector<FieldSpawn> const& spawns)
{
    NodeTargetBuildRow build;
    build.build = "test";
    build.graphNodes = static_cast<std::uint32_t>(p.nodes.size());
    return NodeTargets::Build(build, rows, spawns);
}

std::string Plant(Planting const& p, World& world)
{
    TravelGraphBuilder builder;
    for (Planting::At const& node : p.nodes)
        builder.AddNode(node.id, "n" + std::to_string(node.id), node.map, node.x, node.y, node.z);
    for (auto const& [a, b] : p.rides)
    {
        std::array<Planting::At const*, 2> const stops = {p.Find(a), p.Find(b)};
        for (std::uint32_t stop = 0; stop < 2; ++stop)
            for (std::uint32_t direction = 0; direction < 2 && stops[stop]; ++direction)
            {
                TravelGraphBuilder::CrossingRow row;
                row.entry = VESSEL;
                row.stop = stop;
                row.mapId = stops[stop]->map;
                row.x = stops[stop]->x;
                row.y = stops[stop]->y;
                row.z = stops[stop]->z;
                row.direction = direction;
                builder.AddCrossing(row);
            }
        for (auto const& [from, to] : {std::pair{a, b}, std::pair{b, a}})
        {
            TravelGraphBuilder::LinkRow row;
            row.fromId = from;
            row.toId = to;
            row.type = static_cast<std::uint32_t>(TravelLinkType::Transport);
            row.object = VESSEL;
            row.distance = 0.1f;
            row.extraCost = 0.0033f;
            row.periodMs = VESSEL_PERIOD_MS;
            row.rideSeconds = VESSEL_RIDE_S;
            builder.AddLink(row);
        }
    }
    for (auto const& [a, b] : p.links)
        for (auto const& [from, to] : {std::pair{a, b}, std::pair{b, a}})
        {
            Planting::At const* one = p.Find(from);
            Planting::At const* two = p.Find(to);
            TravelGraphBuilder::LinkRow row;
            row.fromId = from;
            row.toId = to;
            row.type = 1;
            row.distance = one && two ? std::hypot(one->x - two->x, one->y - two->y, one->z - two->z) : 0.0f;
            builder.AddLink(row);
        }
    std::string error;
    builder.EndLinks(error);
    // The loader wants path points: one, on the first link
    if (!p.links.empty())
        if (Planting::At const* first = p.Find(p.links.front().first))
            builder.AddPoint(first->id, p.links.front().second, 0, first->map, first->x, first->y, first->z);
    builder.Finish(world.graph, error);
    world.graph.Publish(0, 0);
    world.targets.emplace(TargetsOf(p, p.rows, p.spawns));
    return error;
}

TravelRoute::NodeCosts CostsAt(TravelGraph const& graph, Place const& from, float boundSeconds, bool transport = false,
                               std::span<std::uint32_t const> wanted = {})
{
    TravelRoute::Request request;
    request.snapshot.position = {from.map, from.x, from.y, from.z};
    request.snapshot.runSpeed = RUN_SPEED;
    request.snapshot.allowTransport = transport;
    return TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{}, boundSeconds,
                                  wanted);
}

// --- Needs made by hand

Need KillNeed(std::uint32_t quest, std::uint32_t entry, std::uint32_t left, float worth)
{
    return {quest, 0, NeedKind::Kill, {{FieldKind::Creature, entry, 1.0f}}, left, worth, QuestPlan::KILL_SECONDS, {}};
}

Need LootNeed(std::uint32_t quest, std::vector<NeedSource> sources, std::uint32_t left, float worth, bool wide = false)
{
    return {quest, 0, NeedKind::Loot, std::move(sources), left, worth, QuestPlan::ITEM_SECONDS, {}, wide};
}

Need VisitNeed(std::uint32_t quest, NeedKind kind, std::uint32_t entry, float worth)
{
    return {quest,
            kind == NeedKind::Take ? TAKE : HAND_IN,
            kind,
            {{FieldKind::Creature, entry, 1.0f}},
            1,
            worth,
            QuestPlan::TURNIN_SECONDS,
            {}};
}

Need PlaceNeed(std::uint32_t quest, NeedKind kind, std::uint32_t left, float worth, NeedPlace place)
{
    return {quest,
            1,
            kind,
            {},
            left,
            worth,
            kind == NeedKind::Explore ? QuestPlan::EXPLORE_SECONDS : QuestPlan::KILL_SECONDS,
            {std::move(place)}};
}

NodeRoute::OfferAsk AskOf(NodeRoute::Meter* meter, float stayMinutes = STAY)
{
    NodeRoute::OfferAsk ask;
    ask.mapId = MAP_A;
    ask.level = 10;
    ask.stayMinutes = stayMinutes;
    ask.meter = meter;
    return ask;
}

NodeRoute::Candidate const* Find(std::vector<NodeRoute::Candidate> const& candidates, std::uint32_t node)
{
    for (NodeRoute::Candidate const& candidate : candidates)
        if (candidate.node == node)
            return &candidate;
    return nullptr;
}

float CreditsOf(NodeRoute::Offer const& offer, std::uint32_t need)
{
    for (NodeRoute::NeedCredits const& one : offer.needs)
        if (one.need == need)
            return one.credits;
    return 0.0f;
}

float KillsOf(NodeRoute::Offer const& offer, std::uint32_t entry)
{
    for (NodeRoute::KindKills const& one : offer.kills)
        if (one.entry == entry)
            return one.kills;
    return 0.0f;
}

std::string OfferText(NodeRoute::Offer const& offer)
{
    char line[160];
    std::snprintf(line, sizeof line, "n%u w%.9g s%.9g m%.9g v%d", offer.node, offer.worth, offer.seconds, offer.minutes,
                  offer.visitOnly ? 1 : 0);
    std::string text = line;
    for (NodeRoute::NeedCredits const& one : offer.needs)
    {
        std::snprintf(line, sizeof line, " %u:%.9g", one.need, one.credits);
        text += line;
    }
    for (NodeRoute::KindKills const& one : offer.kills)
    {
        std::snprintf(line, sizeof line, " k%u/%u:%.9g", static_cast<unsigned>(one.kind), one.entry, one.kills);
        text += line;
    }
    return text;
}

std::string CandidatesText(std::vector<NodeRoute::Candidate> const& candidates)
{
    std::string text;
    for (NodeRoute::Candidate const& candidate : candidates)
    {
        char line[64];
        std::snprintf(line, sizeof line, "@%.9g ", candidate.seconds);
        text += line + OfferText(*candidate.offer) + "\n";
    }
    return text;
}

// The candidates of one listing from a place, with a fresh Offers
std::vector<NodeRoute::Candidate> Listed(World const& world, std::vector<Need> const& needs, Place const& from,
                                         NodeRoute::Offers& offers, float boundSeconds = BOUND_SECONDS)
{
    offers.List(needs);
    return offers.Priced(needs, CostsAt(world.graph, from, boundSeconds));
}

// A line of nodes 200 yd apart from x = 0: ids 1 to count
Planting Line(std::uint32_t count)
{
    Planting p;
    for (std::uint32_t id = 1; id <= count; ++id)
    {
        p.Node(id, 200.0f * static_cast<float>(id - 1));
        if (id > 1)
            p.Link(id - 1, id);
    }
    return p;
}

// --- The exit's cases

// The user's test case (QS.25): the only kind that drops an item the bot needs 2 of, at 20 %, against a kind it needs
// 10 kills of, quests of equal worth. A kill is worth 0.4 / 2 x 0.2 = 0.04 and 0.4 / 10 = 0.04 of the quest either
// way, so two nodes that hold one kind each offer the same
void UsersCase()
{
    constexpr std::uint32_t DROPPER = 100;
    constexpr std::uint32_t PLAIN = 101;
    constexpr float QUEST = 1000.0f;
    Planting p = Line(3);
    p.Spawns(1, DROPPER, 20);
    p.Spawns(3, PLAIN, 20);
    World world;
    std::string const error = Plant(p, world);
    std::vector<Need> const needs = {LootNeed(1, {{FieldKind::Creature, DROPPER, 0.2f}}, 2, QUEST * 0.4f / 2.0f),
                                     KillNeed(2, PLAIN, 10, QUEST * 0.4f / 10.0f)};
    KillValues const values(needs);
    Check(error.empty() && Near(values.Of(FieldKind::Creature, DROPPER), 40.0) &&
              Near(values.Of(FieldKind::Creature, PLAIN), 40.0),
          "the user's case: a kill of either kind is worth 0.04 of the quest " + error);
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(2), offers);
    NodeRoute::Candidate const* items = Find(found, 1);
    NodeRoute::Candidate const* kills = Find(found, 3);
    // Ten kills fill the 5 minutes at either node: 10 x 0.2 = 2 items, or 10 kills
    Check(found.size() == 2 && items && kills && Near(items->offer->worth, 400.0) && Near(kills->offer->worth, 400.0) &&
              std::fabs(items->offer->worth - kills->offer->worth) < 1e-2f && Near(CreditsOf(*items->offer, 0), 2.0) &&
              Near(CreditsOf(*kills->offer, 1), 10.0) && Near(items->seconds, 200.0 / RUN_SPEED) &&
              Near(kills->seconds, 200.0 / RUN_SPEED),
          "the user's case: two nodes of equal offer, 0.4 of the quest each, equally far");
}

// 5 items at 20 % take 25 kills: a stay of 5 minutes gives 10 kills and 2 items, so the need is not done in it (the
// cells' rule counted every spawn's drop and read 5)
void FiveAtTwenty()
{
    constexpr std::uint32_t DROPPER = 100;
    Planting p = Line(2);
    p.Spawns(1, DROPPER, 20);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {LootNeed(1, {{FieldKind::Creature, DROPPER, 0.2f}}, 5, 50.0f)};
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(2), offers);
    NodeRoute::Candidate const* at = Find(found, 1);
    Check(at && Near(CreditsOf(*at->offer, 0), 2.0) && CreditsOf(*at->offer, 0) < static_cast<float>(needs[0].left) &&
              Near(KillsOf(*at->offer, DROPPER), 10.0) && Near(at->offer->seconds, 300.0) &&
              Near(at->offer->worth, 100.0),
          "5 items at 20 %: 10 kills in the stay bring 2, the need is not done");
}

// One rare spawn with a high chance offers less than a camp of many at a lower one: no more of a kind than its spawns
// and respawns give in the stay. Rare: 1 x (1 + 300 / 3600) kills x 0.9 = 0.975 items. Camp: 12 x 2 = 24 stand, the
// stay allows 10 kills x 0.3 = 3 items. Both at one node: the rare first, 32.5 s, then 8.917 camp kills = 3.65 items
void RareBelowCamp()
{
    constexpr std::uint32_t RARE = 110;
    constexpr std::uint32_t CAMP = 111;
    Planting p = Line(4);
    p.Spawn(1, FieldKind::Creature, RARE, 3600);
    p.Spawns(3, CAMP, 12);
    p.Spawn(4, FieldKind::Creature, RARE, 3600);
    p.Spawns(4, CAMP, 12);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {
        LootNeed(1, {{FieldKind::Creature, RARE, 0.9f}, {FieldKind::Creature, CAMP, 0.3f}}, 6, 50.0f)};
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(2), offers);
    NodeRoute::Candidate const* rare = Find(found, 1);
    NodeRoute::Candidate const* camp = Find(found, 3);
    NodeRoute::Candidate const* both = Find(found, 4);
    Check(rare && camp && both && Near(rare->offer->worth, 0.975 * 50.0) && Near(camp->offer->worth, 150.0) &&
              rare->offer->worth < camp->offer->worth && Near(KillsOf(*rare->offer, RARE), 1.0 + 300.0 / 3600.0),
          "a rare spawn at 90 % offers 0.975 items, a camp of 12 at 30 % offers 3");
    Check(both && Near(both->offer->worth, 3.65 * 50.0) && Near(KillsOf(*both->offer, RARE), 1.0 + 300.0 / 3600.0) &&
              Near(KillsOf(*both->offer, CAMP), (300.0 - 32.5) / 30.0) && Near(both->offer->seconds, 300.0),
          "rare and camp at one node: the rare first, the rest of the stay at the camp");
}

// A creature that serves two needs is timed once: 20 boars, 10 kills wanted and 4 items at 50 %. 8 kills bring both
// (the items are then done), 2 more the kills: 10 kills in 300 s. Timed per need it would be 18 kills, 540 s
void TwoNeedsOnce()
{
    constexpr std::uint32_t BOAR = 120;
    Planting p = Line(2);
    p.Spawns(1, BOAR, 20);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {KillNeed(1, BOAR, 10, 10.0f),
                                     LootNeed(2, {{FieldKind::Creature, BOAR, 0.5f}}, 4, 30.0f)};
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(2), offers);
    NodeRoute::Candidate const* at = Find(found, 1);
    Check(at && at->offer->kills.size() == 1 && Near(KillsOf(*at->offer, BOAR), 10.0) &&
              Near(at->offer->seconds, 300.0) && Near(CreditsOf(*at->offer, 0), 10.0) &&
              Near(CreditsOf(*at->offer, 1), 4.0) && Near(at->offer->worth, 10.0 * 10.0 + 4.0 * 30.0),
          "a creature that serves two needs is timed once: 10 kills bring 10 kills and 4 items in 300 s");
}

// A wide need (QS.24) is in no node's offer and is no gap, spawned or not; its kinds keep their value
void WideNeed()
{
    constexpr std::uint32_t CLOTH = 130;
    constexpr std::uint32_t NOWHERE = 990;
    Planting p = Line(2);
    p.Spawns(1, CLOTH, 6);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {LootNeed(1, {{FieldKind::Creature, CLOTH, 0.3f}}, 5, 40.0f, true),
                                     LootNeed(2, {{FieldKind::Creature, CLOTH, 0.3f}}, 5, 40.0f),
                                     LootNeed(3, {{FieldKind::Creature, NOWHERE, 0.3f}}, 5, 40.0f, true)};
    NodeRoute::Meter meter;
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(&meter));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(2), offers);
    NodeRoute::Candidate const* at = Find(found, 1);
    KillValues const values(needs);
    Check(at && offers.NeedsAt(1) == std::vector<std::uint32_t>{1} && at->offer->needs.size() == 1 &&
              at->offer->needs[0].need == 1 && offers.Unreached(needs).empty() && meter.needs == 1 &&
              meter.listed == 1 && Near(values.Of(FieldKind::Creature, CLOTH), 2.0 * 0.3 * 40.0),
          "a wide need is in no offer and no gap; its kind keeps its value");
    std::vector<Need> const wideOnly = {needs[0], needs[2]};
    NodeRoute::Meter alone;
    NodeRoute::Offers none(*world.targets, world.graph, AskOf(&alone));
    Check(Listed(world, wideOnly, p.PlaceOf(2), none).empty() && none.ListedNodes() == 0 &&
              none.Unreached(wideOnly).empty() && alone.listed == 0 &&
              NodeRoute::NodesOfNeed(*world.targets, needs[0]).nodes.empty() &&
              NodeRoute::NodesOfNeed(*world.targets, needs[1]).nodes == std::vector<std::uint32_t>{1} &&
              NodeRoute::OfferAlone(*world.targets, wideOnly, 1, STAY).needs.empty(),
          "wide needs alone: no node is listed, none is a candidate, none is a gap");
}

// A spawn two nodes hold (within reach of both) is offered at both
void MemberOfTwoNodes()
{
    constexpr std::uint32_t WOLF = 140;
    Planting p = Line(3);
    std::uint32_t const guid = p.Spawn(1, FieldKind::Creature, WOLF);
    p.Row(2, static_cast<std::uint8_t>(FieldKind::Creature), guid);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {KillNeed(1, WOLF, 3, 10.0f)};
    NodeRoute::Meter meter;
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(&meter));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(3), offers);
    NodeRoute::Candidate const* first = Find(found, 1);
    NodeRoute::Candidate const* second = Find(found, 2);
    // One wolf and its respawn in the stay: 2 kills at either node
    Check(found.size() == 2 && first && second && offers.NeedsAt(1) == std::vector<std::uint32_t>{0} &&
              offers.NeedsAt(2) == std::vector<std::uint32_t>{0} && Near(first->offer->worth, 20.0) &&
              Near(second->offer->worth, 20.0) && meter.listed == 2,
          "a member of two nodes is offered at both");
}

// `unreached`: an open need no node holds, once per quest and objective. A need whose nodes are on another map or
// beyond the search's bound is no gap; neither is a need with nothing left. A node beyond the bound is no candidate
void UnreachedAndBound()
{
    constexpr std::uint32_t NOWHERE = 990;
    constexpr std::uint32_t ABROAD = 150;
    constexpr std::uint32_t DISTANT = 151;
    constexpr std::uint32_t CLOSE = 152;
    Planting p = Line(3);
    p.Node(9, 20000.0f);  // 2,857 s at run speed: beyond the bound
    p.Link(3, 9);
    p.Node(20, 100.0f, 100.0f, 0.0f, MAP_B);
    p.Spawns(20, ABROAD, 5);
    p.Spawns(9, DISTANT, 5);
    p.Spawns(3, CLOSE, 5);
    p.Row(3, TRIGGER, 4010);
    World world;
    Plant(p, world);
    NeedPlace nowhere;
    nowhere.trigger = 4011;
    NeedPlace here;
    here.trigger = 4010;
    std::vector<Need> needs = {KillNeed(1, NOWHERE, 5, 10.0f), KillNeed(2, ABROAD, 5, 10.0f),
                               KillNeed(3, DISTANT, 5, 10.0f), PlaceNeed(4, NeedKind::Explore, 1, 10.0f, nowhere),
                               KillNeed(1, NOWHERE, 5, 10.0f), KillNeed(5, NOWHERE, 0, 10.0f),
                               KillNeed(6, CLOSE, 5, 10.0f),   PlaceNeed(7, NeedKind::Explore, 1, 10.0f, here)};
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(1), offers);
    Check(offers.Unreached(needs) == std::vector<std::uint32_t>{0, 3},
          "unreached: the needs no node holds, once per quest and objective; another map, the bound and a done need "
          "are no gap");
    NodeRoute::Candidate const* close = Find(found, 3);
    Check(found.size() == 1 && close && Near(close->seconds, 400.0 / RUN_SPEED) &&
              Near(CreditsOf(*close->offer, 6), 5.0) && Near(CreditsOf(*close->offer, 7), 1.0) && !Find(found, 9) &&
              !Find(found, 20),
          "a node beyond the bound or on another map is no candidate; the one within is, with its trigger's explore");
    std::vector<NodeRoute::Candidate> const wider = offers.Priced(needs, CostsAt(world.graph, p.PlaceOf(1), 3600.0f));
    NodeRoute::Candidate const* distant = Find(wider, 9);
    Check(wider.size() == 2 && distant && Near(distant->seconds, 20000.0 / RUN_SPEED) &&
              Near(CreditsOf(*distant->offer, 2), 5.0),
          "the same node within a bound of an hour is a candidate: the bound alone kept it out");
}

// The listing's work is the sum of the needs' nodes, not nodes times needs: it does not grow with nodes and targets no
// need names, an offer is computed once, and after a need changed only its nodes' offers are computed anew
void ListingWork()
{
    constexpr std::uint32_t BOAR = 160;
    constexpr std::uint32_t WOLF = 161;
    constexpr std::uint32_t ENDER = 760;
    constexpr std::uint32_t FIRST_OTHER = 3000;
    constexpr std::uint32_t OTHERS = 300;
    auto const plant = [](bool crowded)
    {
        Planting p = Line(6);
        p.Node(9, 20000.0f);
        p.Link(6, 9);
        for (std::uint32_t const node : {1u, 2u, 3u, 9u})
            p.Spawns(node, BOAR, 4);
        p.Spawns(3, WOLF, 4);
        p.Spawns(4, WOLF, 4);
        p.Spawn(5, FieldKind::Creature, ENDER);
        if (crowded)
            for (std::uint32_t i = 0; i < OTHERS; ++i)
            {
                p.Node(100 + i, 10.0f * static_cast<float>(i), 150.0f);
                p.Link(1, 100 + i);
                p.Spawns(100 + i, FIRST_OTHER + i % 40, 3);
                p.Spawns(1 + i % 6, FIRST_OTHER + i % 40, 1);
            }
        return p;
    };
    std::vector<Need> const needs = {KillNeed(1, BOAR, 8, 10.0f), KillNeed(2, WOLF, 8, 12.0f),
                                     VisitNeed(3, NeedKind::HandIn, ENDER, 100.0f)};
    std::string texts[2];
    NodeRoute::Meter meters[2];
    NodeRoute::Meter counts[2];  // after the first search
    for (int crowded = 0; crowded < 2; ++crowded)
    {
        Planting const p = plant(crowded == 1);
        World world;
        Plant(p, world);
        NodeRoute::Meter& meter = meters[crowded];
        NodeRoute::Offers offers(*world.targets, world.graph, AskOf(&meter));
        texts[crowded] = CandidatesText(Listed(world, needs, p.PlaceOf(1), offers));
        counts[crowded] = meter;
        if (crowded)
            continue;
        // Boars at 1, 2, 3 and at 9 beyond the bound; wolves at 3 and 4; the ender at 5
        Check(meter.needs == 3 && meter.listed == 4 + 2 + 1 && meter.priced == 3 + 2 + 1 && meter.offers == 5 &&
                  meter.candidates == 5 && meter.priced < world.graph.NodeCount() * needs.size(),
              "the listing's work: 7 nodes over the three needs, 6 of them priced, 5 offers");
        std::vector<Need> later = needs;
        offers.Priced(later, CostsAt(world.graph, p.PlaceOf(2), BOUND_SECONDS));
        Check(meter.offers == 5 && meter.priced == 12, "a second search computes no offer anew");
        later[1].left = 2;
        offers.Changed(1);
        std::vector<NodeRoute::Candidate> const after =
            offers.Priced(later, CostsAt(world.graph, p.PlaceOf(2), BOUND_SECONDS));
        NodeRoute::Offers fresh(*world.targets, world.graph, AskOf(nullptr));
        Check(meter.offers == 7 && CandidatesText(after) == CandidatesText(Listed(world, later, p.PlaceOf(2), fresh)),
              "after a need changed only its two nodes' offers are computed anew, and they are a fresh listing's");
    }
    Check(!texts[0].empty() && texts[0] == texts[1] && counts[0].listed == counts[1].listed &&
              counts[0].priced == counts[1].priced && counts[0].offers == counts[1].offers &&
              counts[0].needs == counts[1].needs,
          "300 more nodes and their targets that no need names: the same offers for the same work");
}

// --- quest-fields-selftest's hand-built cases on nodes

// The research's minute 10 (WQ35-run-fields.md D): Harvest Watchers 20 at 16.8, Goretusk Liver 8 at 43.75 from
// Goretusks at 50 %, Murloc Eye 3 at 53.33 from murlocs at 40 %; watchers and goretusks at one node, the murlocs
// 2,000 yd off. Ten minutes: a goretusk kill is worth 21.875, a watcher 16.8: 4 x 3 = 12 goretusks (360 s, 6
// livers), then 8 watchers. The cells counted 18 watchers and 12 goretusks, 900 s of kills in a stay of 600
void MomentTen()
{
    constexpr std::uint32_t WATCHER = 114;
    constexpr std::uint32_t GORETUSK = 157;
    constexpr std::uint32_t MURLOC = 458;
    Planting p;
    p.Node(1, 0.0f);
    p.Node(2, 2000.0f);
    p.Link(1, 2);
    p.Spawns(1, WATCHER, 6);
    p.Spawns(1, GORETUSK, 4);
    p.Spawns(2, MURLOC, 3);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {KillNeed(9, WATCHER, 20, 16.8f),
                                     LootNeed(22, {{FieldKind::Creature, GORETUSK, 0.5f}}, 8, 43.75f),
                                     LootNeed(38, {{FieldKind::Creature, MURLOC, 0.4f}}, 3, 400.0f * 0.4f / 3.0f)};
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr, 10.0f));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(1), offers);
    NodeRoute::Candidate const* field = Find(found, 1);
    NodeRoute::Candidate const* murlocs = Find(found, 2);
    Check(field && Near(CreditsOf(*field->offer, 1), 6.0) && Near(CreditsOf(*field->offer, 0), 8.0) &&
              Near(field->offer->worth, 6.0 * 43.75 + 8.0 * 16.8) && Near(field->offer->seconds, 600.0) &&
              field->seconds < 1.0f,
          "minute 10: 12 goretusks for 6 livers, then 8 watchers: 396.9 in the ten minutes");
    // 3 x 3 = 9 murlocs stand; 7.5 kills bring the 3 eyes in 225 s
    Check(murlocs && Near(murlocs->seconds, 2000.0 / RUN_SPEED) && Near(CreditsOf(*murlocs->offer, 2), 3.0) &&
              Near(KillsOf(*murlocs->offer, MURLOC), 7.5) && Near(murlocs->offer->seconds, 225.0),
          "minute 10: the murlocs 2,000 yd off are a candidate at the search's seconds (no radius)");
    NodeRoute::Offer const brief = NodeRoute::OfferAlone(*world.targets, needs, 1, 1.0f);
    Check(brief.needs.size() == 1 && Near(CreditsOf(brief, 1), 1.0) && Near(brief.worth, 43.75),
          "minute 10: one minute is 2 goretusk kills, one liver");
}

// An item from two sources at different chances: the strong 2 (no respawn) first, 1.2 items in 60 s; the weak
// 5 x (1 + 600 / 600) = 10 kills at 10 %, 1 item in 300 s: 2.2 items in ten minutes
void TwoSources()
{
    constexpr std::uint32_t STRONG = 300;
    constexpr std::uint32_t WEAK = 301;
    Planting p = Line(2);
    p.Spawns(1, STRONG, 2, 0);
    p.Spawns(1, WEAK, 5, 600);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {
        LootNeed(50, {{FieldKind::Creature, STRONG, 0.6f}, {FieldKind::Creature, WEAK, 0.1f}}, 10, 4.0f)};
    NodeRoute::Offer const offer = NodeRoute::OfferAlone(*world.targets, needs, 1, 10.0f);
    Check(Near(CreditsOf(offer, 0), 2.2) && Near(offer.seconds, 360.0) && Near(KillsOf(offer, STRONG), 2.0) &&
              Near(KillsOf(offer, WEAK), 10.0),
          "two sources at 60 % and 10 %: 2.2 items in ten minutes, 360 s of kills");
}

// Deadly ground (QS16b, DP.23) is refused at the node's point with the node's height: the store calls one 25-yard
// cell deadly near the ground for an Alliance bot of level 10. The node there is no candidate, the node in the same
// cell 60 yd above it is, and so is one elsewhere; the need is no gap. Asked once per node
void DeadlyGround()
{
    constexpr std::uint32_t HIGH = 310;
    Planting p;
    p.Node(1, 12.5f, 12.5f, 0.0f);
    p.Node(2, 17.5f, 12.5f, 60.0f);
    p.Node(3, 400.0f, 12.5f, 0.0f);
    p.Link(1, 2);
    p.Link(2, 3);
    for (std::uint32_t node = 1; node <= 3; ++node)
        p.Spawns(node, HIGH, 5);
    World world;
    Plant(p, world);
    std::vector<Need> const needs = {KillNeed(60, HIGH, 5, 100.0f)};

    DangerRules::Row danger;
    danger.map = static_cast<std::uint16_t>(MAP_A);
    danger.cx = static_cast<std::int16_t>(std::floor(12.5f / DangerRules::CELL_YARDS));
    danger.cy = danger.cx;
    danger.side = 0;
    danger.value.zLo = -5;
    danger.value.zHi = 5;
    danger.value.facts.level[static_cast<std::size_t>(AwarenessRules::Rank::Normal)] = 20;
    danger.value.facts.count[static_cast<std::size_t>(AwarenessRules::Rank::Normal)] = 5;
    DangerRules::BuildRow build;
    build.build = "qs24b";
    build.cellYards = DangerRules::CELL_YARDS;
    build.heightReachYards = DangerRules::HEIGHT_REACH_YARDS;
    build.rowCount = 1;
    build.maxLayers = 1;
    DangerRules::Known known;
    std::string const refusal = DangerRules::Assemble({build}, {danger}, known);
    DeadlyAt const deadly = [&known](Place const& place, std::uint8_t level, std::uint8_t side)
    {
        return DangerRules::GroundOfPlace(&known, {place.map, place.x, place.y, place.z}, side, level) ==
               DangerRules::Ground::Deadly;
    };
    Check(refusal.empty() &&
              std::floor(17.5f / DangerRules::CELL_YARDS) == std::floor(12.5f / DangerRules::CELL_YARDS) &&
              deadly(p.PlaceOf(1), 10, 0) && !deadly(p.PlaceOf(2), 10, 0) && !deadly(p.PlaceOf(1), 20, 0) &&
              !deadly(p.PlaceOf(1), 10, 1),
          "deadly ground: the store calls node 1's point deadly for an Alliance bot of level 10, not 60 yd above it, "
          "at level 20 or for the Horde");

    auto const nodes = [&](std::uint8_t level, std::uint8_t team, DeadlyAt const* with, NodeRoute::Meter& meter)
    {
        NodeRoute::OfferAsk ask = AskOf(&meter);
        ask.level = level;
        ask.team = team;
        ask.deadly = with;
        NodeRoute::Offers offers(*world.targets, world.graph, ask);
        std::vector<NodeRoute::Candidate> found = Listed(world, needs, p.PlaceOf(3), offers);
        found = offers.Priced(needs, CostsAt(world.graph, p.PlaceOf(2), BOUND_SECONDS));
        std::vector<std::uint32_t> ids;
        for (NodeRoute::Candidate const& candidate : found)
            ids.push_back(candidate.node);
        Check(offers.Unreached(needs).empty(), "deadly ground: a need at a deadly node is no gap");
        return ids;
    };
    NodeRoute::Meter low;
    NodeRoute::Meter later;
    NodeRoute::Meter horde;
    NodeRoute::Meter none;
    Check(nodes(10, 0, &deadly, low) == std::vector<std::uint32_t>{2, 3} && low.deadlyNodes == 1 && low.deadlyAsks == 3,
          "deadly ground: the node on it is no candidate at level 10, the node above it is; three asks in two "
          "searches");
    Check(nodes(20, 0, &deadly, later) == std::vector<std::uint32_t>{1, 2, 3} && later.deadlyNodes == 0,
          "deadly ground: the same node ten levels later is a candidate");
    Check(nodes(10, 1, &deadly, horde) == std::vector<std::uint32_t>{1, 2, 3} &&
              nodes(10, 0, nullptr, none) == std::vector<std::uint32_t>{1, 2, 3} && none.deadlyNodes == 0,
          "deadly ground: the same node for the other side, and without a danger store, is a candidate");
}

QuestIndex FixedIndex(std::vector<QuestRecord> quests)
{
    QuestIndex index;
    index.sources = SourceTable::Build(SourceGather{});
    index.quests = std::move(quests);
    return index;
}

QuestRecord MakeQuest(std::uint32_t id, std::uint32_t xp, std::vector<QuestObjective> objectives)
{
    QuestRecord quest;
    quest.id = id;
    quest.xpBase = xp;
    quest.objectives = std::move(objectives);
    return quest;
}

// Questing-4 QU38: a quest counts one quest whatever its XP, but the route's scenarios need quests of different worth.
// There each fixture quest's xpBase is its worth, given as the class bonus a quest's count adds (1 + bonus); sorted
std::vector<std::pair<std::uint32_t, float>> Dial(QuestIndex const& index)
{
    std::vector<std::pair<std::uint32_t, float>> bonus;
    for (QuestRecord const& quest : index.quests)
        if (quest.xpBase)
            bonus.emplace_back(quest.id, static_cast<float>(quest.xpBase) - 1.0f);
    std::sort(bonus.begin(), bonus.end());
    return bonus;
}

QuestObjective MakeObjective(ObjectiveKind kind, std::uint32_t target, std::uint32_t count, std::int32_t poi)
{
    QuestObjective objective;
    objective.kind = kind;
    objective.target = target;
    objective.count = count;
    objective.poiIndex = poi;
    return objective;
}

// The log's needs by kind: a talk is worked at its talker's node, a hand-in at its ender's and lasts its own seconds;
// an explore the index has no place for is `unreached`
void Kinds()
{
    constexpr std::uint32_t TALKER = 720;
    constexpr std::uint32_t ENDER = 721;
    QuestObjective talk = MakeObjective(ObjectiveKind::Kill, TALKER, 1, 0);
    talk.talk.how = TalkHow::Select;
    talk.talk.friendlyTo = TEAM_BOTH;
    QuestRecord ready = MakeQuest(73, 300, {MakeObjective(ObjectiveKind::Kill, TALKER, 3, 0)});
    ready.enders = {0};
    QuestIndex index =
        FixedIndex({MakeQuest(70, 300, {MakeObjective(ObjectiveKind::Explore, 4001, 0, POI_NONE), talk}), ready});
    QuestPlace place;
    place.mapId = MAP_A;
    place.entry = ENDER;
    index.places.push_back(place);
    std::vector<QuestSlot> const log = {{70, 0, {}}, {73, QuestPlan::SLOT_COMPLETE, {3, 0, 0, 0}}};
    std::vector<Need> const needs = Needs(index, log, 0, Pricing{}, 1);
    Check(needs.size() == 3 && needs[0].kind == NeedKind::Explore && needs[1].kind == NeedKind::Talk &&
              needs[2].kind == NeedKind::HandIn,
          "kinds: an explore, a talk and a hand-in from the log");
    if (needs.size() != 3)
        return;
    Planting p = Line(3);
    p.Spawn(1, FieldKind::Creature, TALKER);
    p.Spawn(3, FieldKind::Creature, ENDER);
    World world;
    Plant(p, world);
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(2), offers);
    NodeRoute::Candidate const* talker = Find(found, 1);
    NodeRoute::Candidate const* ender = Find(found, 3);
    Check(offers.Unreached(needs) == std::vector<std::uint32_t>{0} && found.size() == 2 && talker && ender &&
              Near(CreditsOf(*talker->offer, 1), 1.0) && talker->offer->kills.empty() && !talker->offer->visitOnly &&
              Near(talker->offer->minutes, STAY),
          "kinds: the explore without a place is unreached; the talk is one credit at its talker's node, no kill");
    Check(
        ender && Near(CreditsOf(*ender->offer, 2), 1.0) && Near(ender->offer->worth, needs[2].worth) &&
            ender->offer->visitOnly && Near(ender->offer->seconds, QuestPlan::TURNIN_SECONDS) &&
            Near(ender->offer->minutes, Route::STAY_FLOOR_MINUTES),
        "kinds: the hand-in is one credit at its ender's node, a visit of its own seconds, counting the quest's worth");

    // Groups-guilds WS20e (WS.83): at a node whose danger entry the side does not hold no field work is listed, not
    // only a fight: the talk at its talker's node is not; the hand-in at its ender's node stays. A side that holds
    // lists both
    std::vector<DangerNode> const danger = {{1, 2000, 10}, {3, 2000, 10}};
    NodeRoute::OfferAsk unheld = AskOf(nullptr);
    unheld.dangerNodes = danger;  // the side asked: none, which holds nothing
    NodeRoute::OfferAsk held = unheld;
    held.side = {9000, 0, 10, 1};
    NodeRoute::Offers unheldOffers(*world.targets, world.graph, unheld);
    std::vector<NodeRoute::Candidate> const unheldFound = Listed(world, needs, p.PlaceOf(2), unheldOffers);
    NodeRoute::Offers heldOffers(*world.targets, world.graph, held);
    std::vector<NodeRoute::Candidate> const heldFound = Listed(world, needs, p.PlaceOf(2), heldOffers);
    NodeRoute::Candidate const* enderUnheld = Find(unheldFound, 3);
    Check(!Find(unheldFound, 1) && enderUnheld && enderUnheld->offer->visitOnly && Find(heldFound, 1) &&
              Find(heldFound, 3),
          "kinds: at nodes whose danger entry the side does not hold the talk is not listed, the hand-in is; a side "
          "that holds lists both (mutant: Offers::List hides only fights)");
}

// The place keys: the index gives an Explore objective's area its trigger and a POI area every floored point's key;
// the needs carry them, and a need no spawn places is worked at the nodes that hold one of them, the area's own
// point or not. A take is worked at its giver's node
void PlacesAndTakes()
{
    constexpr std::uint32_t UNSPAWNED = 990;
    constexpr std::uint32_t GIVER = 750;
    constexpr std::uint32_t POI = 2;
    QuestGather gather;
    gather.quests = {MakeQuest(100, 500, {MakeObjective(ObjectiveKind::Kill, UNSPAWNED, 4, 0)})};
    gather.pois = {{100, 0, MAP_A, {{10.0f, 10.0f}, {20.0f, 10.0f}, {40.0f, 10.0f}}, {5.0f, NO_FLOOR, 7.0f}, POI}};
    gather.triggers = {{100, 4003, MAP_A, 50.0f, 50.0f, 0.0f, 15.0f}};
    QuestIndex const built = QuestIndex::Build(gather);
    QuestRecord const* record = built.Find(100);
    bool const shaped = record && record->objectives.size() >= 2 && record->objectives[0].areas.size() == 1 &&
                        record->objectives[1].kind == ObjectiveKind::Explore && record->objectives[1].areas.size() == 1;
    Check(shaped, "place keys: the kill objective has its POI's area, the explore its trigger's");
    if (!shaped)
        return;
    AreaPoint const& poi = record->objectives[0].areas[0];
    AreaPoint const& trigger = record->objectives[1].areas[0];
    Check(poi.floors == std::vector<std::uint64_t>{FloorKey(100, POI, 0), FloorKey(100, POI, 2)} && poi.trigger == 0 &&
              FloorKey(100, POI, 2) == 10000202ull && trigger.trigger == 4003 && trigger.floors.empty() &&
              FloorKey(50000, 3, 7) == 5000000307ull,
          "place keys: a POI area carries its floored points' keys (quest, POI id, point index), not the unfloored "
          "one's; the explore's area its trigger");

    // The objectives as the index placed them, in a log; the giver for the take
    QuestRecord placed = MakeQuest(100, 500, {record->objectives[0], record->objectives[1]});
    placed.givers = {0};
    QuestIndex index = FixedIndex({placed});
    QuestPlace giver;
    giver.mapId = MAP_A;
    giver.entry = GIVER;
    index.places.push_back(giver);
    std::vector<QuestSlot> const log = {{100, 0, {}}};
    std::vector<Need> needs = Needs(index, log, 0, Pricing{}, 1);
    bool const keyed = needs.size() == 2 && needs[0].places.size() == 1 && needs[0].places[0].floors == poi.floors &&
                       needs[1].places.size() == 1 && needs[1].places[0].trigger == 4003;
    Check(keyed, "place keys: the needs' places carry the areas' keys");
    std::optional<Need> const take = TakeNeed(index, index.quests[0], 0, Pricing{});
    if (!keyed || !take)
        return;
    needs.push_back(*take);
    // The node holds the floored point that is not the area's own
    std::uint32_t const other = poi.x == 10.0f ? 2 : 0;
    Planting p = Line(4);
    p.Row(1, FLOOR, FloorKey(100, POI, other));
    p.Row(2, TRIGGER, 4003);
    p.Spawn(4, FieldKind::Creature, GIVER);
    World world;
    Plant(p, world);
    NodeRoute::Offers offers(*world.targets, world.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const found = Listed(world, needs, p.PlaceOf(3), offers);
    NodeRoute::Candidate const* floor = Find(found, 1);
    NodeRoute::Candidate const* explore = Find(found, 2);
    NodeRoute::Candidate const* giverAt = Find(found, 4);
    // The kill no spawn places: 4 credits at its own 30 s each
    Check(found.size() == 3 && floor && explore && offers.Unreached(needs).empty() &&
              Near(CreditsOf(*floor->offer, 0), 4.0) && Near(floor->offer->seconds, 4.0 * QuestPlan::KILL_SECONDS) &&
              floor->offer->kills.empty() && Near(CreditsOf(*explore->offer, 1), 1.0) &&
              Near(explore->offer->seconds, QuestPlan::EXPLORE_SECONDS) && !explore->offer->visitOnly,
          "place keys: a need no spawn places is worked at the node that holds one of its floors, the explore at its "
          "trigger's node");
    Check(giverAt && Near(CreditsOf(*giverAt->offer, 2), 1.0) && giverAt->offer->visitOnly &&
              giverAt->offer->worth == 0.0f && giverAt->offer->takes,
          "a take is one credit at its giver's node, a visit that counts nothing itself");
    // Groups-guilds WS20e (WS.83): at nodes whose danger entry the side does not hold the kill and the explore are
    // not listed, the take is: the quest stays reachable by its take, and by its field work at nodes it holds
    std::vector<DangerNode> const danger = {{1, 2000, 10}, {2, 2000, 10}, {4, 2000, 10}};
    NodeRoute::OfferAsk unheld = AskOf(nullptr);
    unheld.dangerNodes = danger;
    NodeRoute::Offers unheldOffers(*world.targets, world.graph, unheld);
    std::vector<NodeRoute::Candidate> const unheldFound = Listed(world, needs, p.PlaceOf(3), unheldOffers);
    NodeRoute::Candidate const* takeUnheld = Find(unheldFound, 4);
    Check(!Find(unheldFound, 1) && !Find(unheldFound, 2) && takeUnheld && takeUnheld->offer->takes,
          "place keys: at nodes whose danger entry the side does not hold the kill and the explore are not listed, "
          "the take is (mutant: Offers::List hides only fights)");
    // A spawned source wins over the places: the need is then worked where its creature stands, by kills
    Planting spawned = p;
    spawned.Spawns(3, UNSPAWNED, 2);
    World second;
    Plant(spawned, second);
    NodeRoute::Offers sourced(*second.targets, second.graph, AskOf(nullptr));
    std::vector<NodeRoute::Candidate> const again = Listed(second, needs, p.PlaceOf(3), sourced);
    NodeRoute::Candidate const* camp = Find(again, 3);
    Check(!Find(again, 1) && camp && Near(KillsOf(*camp->offer, UNSPAWNED), 4.0) &&
              !NodeRoute::NodesOfNeed(*second.targets, needs[0]).atPlaces &&
              NodeRoute::NodesOfNeed(*world.targets, needs[0]).atPlaces,
          "place keys: with a spawn of its source at a node the need is worked there, not at its floors");
}

// --- Generated worlds

constexpr std::uint32_t FIRST_CREATURE = 100;
constexpr std::uint32_t CREATURES = 20;
constexpr std::uint32_t FIRST_OBJECT = 500;
constexpr std::uint32_t OBJECTS = 8;
constexpr std::uint32_t FIRST_NPC = 700;
constexpr std::uint32_t NPCS = 6;
constexpr std::uint32_t FIRST_UNSPAWNED = 900;
constexpr std::uint32_t UNSPAWNED = 4;
constexpr std::uint32_t FIRST_TRIGGER = 4000;
constexpr std::uint32_t TRIGGERS = 6;
constexpr std::uint32_t FLOOR_QUESTS = 4;
constexpr std::uint32_t FLOOR_POINTS = 4;

// A stand-in for awareness's ground: one 25-yard cell in four (by the cell and the side) is deadly below level 40,
// near the ground only, so a node's height counts
DeadlyAt const GENERATED_DEADLY = [](Place const& place, std::uint8_t level, std::uint8_t side)
{
    int const cx = static_cast<int>(std::floor(place.x / 25.0f));
    int const cy = static_cast<int>(std::floor(place.y / 25.0f));
    return ((cx * 7 + cy * 13 + side) % 4 + 4) % 4 == 0 && level < 40 && place.z < 20.0f;
};

struct Made
{
    Planting p;
    std::vector<Need> needs;
    Place bot;
    Place other;  // a second start
    float bound{BOUND_SECONDS};
    std::uint8_t level{10};
    std::uint8_t team{0};
};

Made Generate(Gen& gen)
{
    Made made;
    Planting& p = made.p;
    std::uint32_t const count = static_cast<std::uint32_t>(gen.Int(4, 36));
    for (std::uint32_t i = 0; i < count; ++i)
    {
        std::uint32_t const id = 10 + 3 * i;
        p.Node(id, gen.Real(-1500.0f, 1500.0f), gen.Real(-1500.0f, 1500.0f), gen.Chance(0.3f) ? 40.0f : 0.0f);
        if (i && gen.Chance(0.85f))
            p.Link(id - 3, id);
    }
    std::uint32_t const last = 10 + 3 * (count - 1);
    p.Node(800, 40000.0f, 0.0f);  // beyond every bound
    p.Link(last, 800);
    p.Node(900, 0.0f, 0.0f, 0.0f, MAP_B);
    p.Node(901, 200.0f, 0.0f, 0.0f, MAP_B);
    p.Link(900, 901);
    std::vector<std::uint32_t> ids;
    for (Planting::At const& node : p.nodes)
        ids.push_back(node.id);
    auto const anyNode = [&] { return ids[static_cast<std::size_t>(gen.Int(0, static_cast<int>(ids.size()) - 1))]; };
    constexpr std::uint32_t RESPAWNS[] = {0, 60, 300, 900};
    for (std::uint32_t const node : ids)
    {
        int const supplies = gen.Int(0, 4);
        for (int s = 0; s < supplies; ++s)
        {
            bool const object = gen.Chance(0.25f);
            std::uint32_t const entry = object ? gen.Pick(FIRST_OBJECT, OBJECTS) : gen.Pick(FIRST_CREATURE, CREATURES);
            int const spawns = gen.Int(1, 6);
            for (int i = 0; i < spawns; ++i)
            {
                std::uint32_t const guid = p.Spawn(node, object ? FieldKind::Object : FieldKind::Creature, entry,
                                                   RESPAWNS[gen.Int(0, 3)], gen.Chance(0.2f) ? 0.5f : 1.0f);
                std::uint32_t const also = anyNode();
                if (gen.Chance(0.15f) && also != node)
                    p.Row(also, static_cast<std::uint8_t>(object ? FieldKind::Object : FieldKind::Creature), guid);
            }
        }
    }
    for (std::uint32_t npc = 0; npc < NPCS; ++npc)
        for (int i = gen.Int(0, 2); i > 0; --i)
            p.Spawn(anyNode(), FieldKind::Creature, FIRST_NPC + npc);
    for (std::uint32_t trigger = 0; trigger + 1 < TRIGGERS; ++trigger)  // the last trigger is at no node
        if (gen.Chance(0.8f))
            p.Row(anyNode(), TRIGGER, FIRST_TRIGGER + trigger);
    for (std::uint32_t quest = 0; quest < FLOOR_QUESTS; ++quest)
        for (std::uint32_t point = 0; point < FLOOR_POINTS; ++point)
            if (gen.Chance(0.4f))
                p.Row(anyNode(), FLOOR, FloorKey(1000 + quest, 1, point));

    int const needCount = gen.Int(0, 10);
    for (int i = 0; i < needCount; ++i)
    {
        std::uint32_t const quest = 1000 + static_cast<std::uint32_t>(i);
        std::uint32_t const left = gen.Chance(0.12f) ? 0 : static_cast<std::uint32_t>(gen.Int(1, 12));
        float const worth = gen.Chance(0.05f) ? 0.0f : gen.Real(1.0f, 60.0f);
        std::uint32_t const creature =
            gen.Chance(0.12f) ? gen.Pick(FIRST_UNSPAWNED, UNSPAWNED) : gen.Pick(FIRST_CREATURE, CREATURES);
        NeedPlace place;
        place.mapId = MAP_A;
        if (gen.Chance(0.5f))
            place.trigger = gen.Pick(FIRST_TRIGGER, TRIGGERS);
        else
            for (int k = gen.Int(1, 3); k > 0; --k)
                place.floors.push_back(FloorKey(gen.Pick(1000, FLOOR_QUESTS), 1, gen.Pick(0, FLOOR_POINTS)));
        switch (gen.Int(0, 7))
        {
            case 0:
                made.needs.push_back(KillNeed(quest, creature, left, worth));
                break;
            case 1:
            case 2:
            {
                std::vector<NeedSource> sources;
                for (int k = gen.Int(1, 3); k > 0; --k)
                {
                    std::uint32_t const entry = gen.Pick(FIRST_CREATURE, CREATURES);
                    if (std::none_of(sources.begin(), sources.end(),
                                     [entry](NeedSource const& source) { return source.entry == entry; }))
                        sources.push_back({FieldKind::Creature, entry, gen.Real(0.05f, 1.0f)});
                }
                made.needs.push_back(LootNeed(quest, std::move(sources), left, worth, gen.Chance(0.1f)));
                break;
            }
            case 3:
                made.needs.push_back({quest,
                                      0,
                                      NeedKind::Object,
                                      {{FieldKind::Object, gen.Pick(FIRST_OBJECT, OBJECTS), 1.0f}},
                                      left,
                                      worth,
                                      QuestPlan::OBJECT_SECONDS,
                                      {}});
                break;
            case 4:
                made.needs.push_back(VisitNeed(quest, gen.Chance(0.5f) ? NeedKind::HandIn : NeedKind::Take,
                                               gen.Pick(FIRST_NPC, NPCS), worth));
                break;
            case 5:
                made.needs.push_back({quest,
                                      0,
                                      NeedKind::Talk,
                                      {{FieldKind::Creature, gen.Pick(FIRST_NPC, NPCS), 1.0f}},
                                      std::min<std::uint32_t>(left, 1),
                                      worth,
                                      QuestPlan::KILL_SECONDS,
                                      {}});
                break;
            case 6:
                made.needs.push_back(
                    PlaceNeed(quest, NeedKind::Explore, std::min<std::uint32_t>(left, 1), worth, place));
                break;
            default:
            {
                // A kill no spawn places, or one whose creature stands somewhere: then its places do not count
                Need need = PlaceNeed(quest, NeedKind::Kill, left, worth, place);
                need.sources = {{FieldKind::Creature, creature, 1.0f}};
                made.needs.push_back(std::move(need));
                break;
            }
        }
    }
    made.bot = p.PlaceOf(10 + 3 * static_cast<std::uint32_t>(gen.Int(0, static_cast<int>(count) - 1)));
    made.other = p.PlaceOf(10 + 3 * static_cast<std::uint32_t>(gen.Int(0, static_cast<int>(count) - 1)));
    if (gen.Chance(0.3f))
        made.bot.x += gen.Real(-60.0f, 60.0f);
    made.bound = gen.Chance(0.25f) ? gen.Real(30.0f, 240.0f) : BOUND_SECONDS;
    made.level = gen.Chance(0.8f) ? 10 : 45;
    made.team = static_cast<std::uint8_t>(gen.Int(0, 1));
    return made;
}

// The nodes that hold a need, counted from the planting's rows: those of its sources' spawns; only without one, those
// of its places' keys
std::vector<std::uint32_t> HeldAt(Planting const& p, Need const& need)
{
    std::vector<std::uint32_t> nodes;
    for (NodeTargetRow const& row : p.rows)
    {
        if (row.kind > 1)
            continue;
        FieldSpawn const& spawn = p.spawns[static_cast<std::size_t>(row.key) - 1];
        if (static_cast<std::uint8_t>(spawn.kind) != row.kind)
            continue;
        for (NeedSource const& source : need.sources)
            if (source.kind == spawn.kind && source.entry == spawn.entry)
                nodes.push_back(row.node);
    }
    if (nodes.empty())
        for (NodeTargetRow const& row : p.rows)
            for (NeedPlace const& place : need.places)
            {
                if (row.kind == TRIGGER && place.trigger && row.key == place.trigger)
                    nodes.push_back(row.node);
                if (row.kind == FLOOR &&
                    std::find(place.floors.begin(), place.floors.end(), row.key) != place.floors.end())
                    nodes.push_back(row.node);
            }
    std::sort(nodes.begin(), nodes.end());
    nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
    return nodes;
}

void GeneratedWorlds(std::uint32_t seed)
{
    Gen gen{std::mt19937(seed)};
    Invariant alone{
        "the listed offers equal each node offered alone over all the needs; a priced node that is no "
        "candidate is worth nothing alone or stands on deadly ground"};
    Invariant caps{
        "no need is credited above its count left, no kind killed above its supply, the stay never exceeded"};
    Invariant once{"the stay's seconds are the kills' and the visits', each timed once; the worth is the credits'"};
    // Questing-4 QU39: a take counts nothing itself, so a candidate that only takes quests is worth 0
    Invariant finite{
        "every candidate's worth is finite and above 0 (0 when it only takes quests), its seconds are the search's and "
        "within the bound"};
    Invariant same{"the same input gives the same output (twice, and from rows and spawns in another order)"};
    Invariant zeroNeed{"a need whose count left is 0 is in no offer and no gap"};
    Invariant zeroField{"with nothing left of any need no node is a candidate and nothing is a gap"};
    Invariant covered{
        "every open need that is not wide is listed at its nodes or unreached, never both; a wide need "
        "is at no node and no gap"};
    Invariant refuse{"a node on deadly ground is never a candidate"};
    Invariant sorted{"the candidates are sorted by node id, each node once, all on the route's map"};
    Invariant walkUp{"a longer walk leaves a node's offer as it is and never raises its value per minute"};
    Invariant spawnsUp{"one more spawn of a needed kind never lowers a node's offer"};
    Invariant work{"the listing's work is the sum of the needs' nodes, the priced the sum of their priced nodes"};
    Invariant advance{
        "after credits are taken off a need, the offers are those of a fresh listing; only that need's "
        "nodes are computed anew"};
    std::size_t candidateCount = 0;
    std::size_t gapCount = 0;
    std::size_t needCount = 0;
    std::size_t deadlyCount = 0;
    for (std::size_t w = 0; w < WORLDS; ++w)
    {
        Made made = Generate(gen);
        Planting const& p = made.p;
        std::vector<Need> const& needs = made.needs;
        World world;
        std::string const error = Plant(p, world);
        NodeTargets const& targets = *world.targets;
        needCount += needs.size();
        NodeRoute::Meter meter;
        NodeRoute::OfferAsk ask = AskOf(&meter);
        ask.level = made.level;
        ask.team = made.team;
        ask.deadly = &GENERATED_DEADLY;
        NodeRoute::OfferAsk quiet = ask;
        quiet.meter = nullptr;
        TravelRoute::NodeCosts const costs = CostsAt(world.graph, made.bot, made.bound);
        NodeRoute::Offers offers(targets, world.graph, ask);
        offers.List(needs);
        std::vector<NodeRoute::Candidate> const found = offers.Priced(needs, costs);
        std::vector<std::uint32_t> const gaps = offers.Unreached(needs);
        std::string const text = CandidatesText(found);
        candidateCount += found.size();
        gapCount += gaps.size();
        deadlyCount += meter.deadlyNodes;
        float const stay = STAY * SECONDS_PER_MINUTE;
        auto const priced = [&](std::uint32_t id)
        {
            std::uint32_t const index = world.graph.IndexOfId(id);
            return index != TravelGraph::NO_NODE && world.graph.GetNode(index).mapId == MAP_A &&
                   costs.seconds[index] < TravelRoute::UNREACHED;
        };
        auto const inGaps = [&gaps](std::uint32_t need)
        { return std::find(gaps.begin(), gaps.end(), need) != gaps.end(); };

        // The listed offers against each node alone; the caps
        std::uint32_t before = 0;
        bool ascending = true;
        for (NodeRoute::Candidate const& candidate : found)
        {
            NodeRoute::Offer const& offer = *candidate.offer;
            std::string const at = "node " + std::to_string(candidate.node);
            alone.Note(OfferText(offer) == OfferText(NodeRoute::OfferAlone(targets, needs, candidate.node, STAY)), w,
                       at + ": " + OfferText(offer));
            ascending = ascending && candidate.node > before && priced(candidate.node);
            before = candidate.node;
            Planting::At const* node = p.Find(candidate.node);
            refuse.Note(node && !GENERATED_DEADLY({node->map, node->x, node->y, node->z}, made.level, made.team), w,
                        at);
            finite.Note(std::isfinite(offer.worth) && (offer.worth > 0.0f || (offer.takes && offer.worth == 0.0f)) &&
                            candidate.seconds == costs.seconds[candidate.index] && candidate.seconds <= made.bound &&
                            node && candidate.x == node->x && candidate.y == node->y && candidate.z == node->z,
                        w, at);
            bool within = offer.seconds <= stay * (1.0f + 1e-5f) && offer.minutes <= STAY;
            double seconds = 0.0;
            double worth = 0.0;
            for (NodeRoute::NeedCredits const& one : offer.needs)
            {
                Need const& need = needs[one.need];
                within = within && one.credits > 0.0f && one.credits <= static_cast<float>(need.left) && !need.wide;
                worth += static_cast<double>(one.credits) * need.worthPerCredit;
                if (NodeRoute::WorkedAlone(need, NodeRoute::NodesOfNeed(targets, need).atPlaces))
                    seconds += static_cast<double>(one.credits) * need.seconds;
            }
            for (NodeRoute::KindKills const& one : offer.kills)
            {
                float supply = -1.0f;
                for (NodeSupply const& row : targets.SupplyOf(candidate.node))
                    if (row.kind == one.kind && row.entry == one.entry)
                        supply = row.weight * (1.0f + (row.medianRespawn ? stay / row.medianRespawn : 0.0f));
                within = within && one.kills > 0.0f && one.kills <= supply * (1.0f + 1e-5f);
                seconds += static_cast<double>(one.kills) * SecondsPerTarget(one.kind);
            }
            caps.Note(within, w, at + ": " + OfferText(offer));
            once.Note(Near(offer.seconds, seconds) && Near(offer.worth, worth), w, at + ": " + OfferText(offer));
        }
        sorted.Note(ascending, w, text);
        for (Planting::At const& node : p.nodes)
            if (priced(node.id) && !Find(found, node.id))
                alone.Note(!(NodeRoute::OfferAlone(targets, needs, node.id, STAY).worth > 0.0f) ||
                               GENERATED_DEADLY({node.map, node.x, node.y, node.z}, made.level, made.team),
                           w, "node " + std::to_string(node.id) + " is no candidate");

        // The needs: listed at their nodes or unreached; the work
        std::uint32_t listedWork = 0;
        std::uint32_t pricedWork = 0;
        for (std::uint32_t i = 0; i < needs.size(); ++i)
        {
            Need const& need = needs[i];
            std::vector<std::uint32_t> const held = HeldAt(p, need);
            bool const open = need.left && !need.wide;
            bool everywhere = true;
            bool nowhere = true;
            for (Planting::At const& node : p.nodes)
            {
                std::vector<std::uint32_t> const at = offers.NeedsAt(node.id);
                bool const listedHere = std::find(at.begin(), at.end(), i) != at.end();
                bool const holds = std::binary_search(held.begin(), held.end(), node.id) && node.map == MAP_A;
                everywhere = everywhere && listedHere == holds;
                nowhere = nowhere && !listedHere;
                listedWork += open && holds ? 1 : 0;
                pricedWork += open && holds && priced(node.id) ? 1 : 0;
            }
            std::string const which = "need " + std::to_string(i) + " of quest " + std::to_string(need.quest);
            if (open)
                covered.Note(everywhere && inGaps(i) == held.empty(), w, which);
            else
                covered.Note(nowhere && !inGaps(i), w, which);
            if (!need.left)
            {
                bool credited = false;
                for (NodeRoute::Candidate const& candidate : found)
                    credited = credited || CreditsOf(*candidate.offer, i) > 0.0f;
                zeroNeed.Note(!credited && !inGaps(i), w, which);
            }
        }
        work.Note(meter.listed == listedWork && meter.priced == pricedWork && meter.offers <= offers.ListedNodes() &&
                      meter.candidates == found.size(),
                  w,
                  "listed " + std::to_string(meter.listed) + " against " + std::to_string(listedWork) + ", priced " +
                      std::to_string(meter.priced) + " against " + std::to_string(pricedWork));

        // The same input again, and from rows and spawns in another order
        {
            NodeRoute::Offers again(targets, world.graph, quiet);
            again.List(needs);
            std::vector<NodeTargetRow> rows = p.rows;
            std::vector<FieldSpawn> spawns = p.spawns;
            std::shuffle(rows.begin(), rows.end(), gen.random);
            std::shuffle(spawns.begin(), spawns.end(), gen.random);
            NodeTargets const shuffled = TargetsOf(p, rows, spawns);
            NodeRoute::Offers other(shuffled, world.graph, quiet);
            other.List(needs);
            same.Note(error.empty() && CandidatesText(again.Priced(needs, costs)) == text &&
                          CandidatesText(other.Priced(needs, costs)) == text && again.Unreached(needs) == gaps &&
                          other.Unreached(needs) == gaps,
                      w, error + text);
        }

        // A second search from elsewhere: the offers are kept, the value follows the walk
        {
            std::uint32_t const computed = meter.offers;
            std::vector<NodeRoute::Candidate> const second =
                offers.Priced(needs, CostsAt(world.graph, made.other, BOUND_SECONDS));
            bool kept = true;
            for (NodeRoute::Candidate const& candidate : second)
                if (NodeRoute::Candidate const* first = Find(found, candidate.node))
                {
                    float const one = Route::StopValue(first->offer->worth, first->seconds / SECONDS_PER_MINUTE,
                                                       first->offer->minutes);
                    float const two = Route::StopValue(candidate.offer->worth, candidate.seconds / SECONDS_PER_MINUTE,
                                                       candidate.offer->minutes);
                    kept = kept && first->offer == candidate.offer &&
                           (candidate.seconds >= first->seconds ? two <= one : two >= one);
                }
            walkUp.Note(kept && meter.offers >= computed && meter.offers <= offers.ListedNodes(), w, text);
        }

        // One more spawn of a needed kind at a candidate
        if (!found.empty())
        {
            NodeRoute::Candidate const& candidate =
                found[static_cast<std::size_t>(gen.Int(0, static_cast<int>(found.size()) - 1))];
            if (!candidate.offer->kills.empty())
            {
                NodeRoute::KindKills const& kind = candidate.offer->kills.front();
                std::uint32_t respawn = 0;
                for (NodeSupply const& row : targets.SupplyOf(candidate.node))
                    if (row.kind == kind.kind && row.entry == kind.entry)
                        respawn = row.medianRespawn;
                Planting more = p;
                more.Spawn(candidate.node, kind.kind, kind.entry, respawn);
                NodeTargets const larger = TargetsOf(more, more.rows, more.spawns);
                float const worth = NodeRoute::OfferAlone(larger, needs, candidate.node, STAY).worth;
                spawnsUp.Note(worth >= candidate.offer->worth * (1.0f - 1e-4f), w,
                              "node " + std::to_string(candidate.node) + ": " + std::to_string(candidate.offer->worth) +
                                  " to " + std::to_string(worth));
            }
        }

        // A stop's credits taken off one need, as a route does
        if (!found.empty() && !found.front().offer->needs.empty())
        {
            std::vector<Need> later = needs;
            NodeRoute::NeedCredits const taken = found.front().offer->needs.front();
            std::uint32_t const credits =
                std::min(later[taken.need].left, static_cast<std::uint32_t>(std::lround(taken.credits)));
            later[taken.need].left -= std::max<std::uint32_t>(credits, 1);
            std::uint32_t const computed = meter.offers;
            offers.Changed(taken.need);
            std::string const after = CandidatesText(offers.Priced(later, costs));
            NodeRoute::Offers fresh(targets, world.graph, quiet);
            fresh.List(later);
            advance.Note(after == CandidatesText(fresh.Priced(later, costs)) &&
                             meter.offers - computed <= HeldAt(p, needs[taken.need]).size(),
                         w, after);
        }

        // Nothing left of any need
        {
            std::vector<Need> done = needs;
            for (Need& need : done)
                need.left = 0;
            NodeRoute::Offers none(targets, world.graph, quiet);
            none.List(done);
            zeroField.Note(none.Priced(done, costs).empty() && none.Unreached(done).empty() && none.ListedNodes() == 0,
                           w, text);
        }
    }
    std::printf("seed=%u worlds=%zu needs=%zu candidates=%zu unreached=%zu deadly=%zu\n", seed, WORLDS, needCount,
                candidateCount, gapCount, deadlyCount);
    for (Invariant const* inv : {&alone, &caps, &once, &finite, &same, &zeroNeed, &zeroField, &covered, &refuse,
                                 &sorted, &walkUp, &spawnsUp, &work, &advance})
    {
        std::string what = inv->name;
        if (inv->broken)
            what += " (" + std::to_string(inv->broken) + " of " + std::to_string(inv->checked) + ", first in world " +
                    std::to_string(inv->firstWorld) + ": " + inv->firstWhat + ")";
        Check(inv->checked > 0 && !inv->broken, what);
    }
    Check(candidateCount > WORLDS && gapCount > 0 && deadlyCount > 0,
          "the generated worlds hold candidates, unreached needs and deadly nodes");
}

// --- Part 2, NodeRoute.h: the route on nodes

constexpr std::uint32_t WOLF = 320;
constexpr std::uint32_t BOAR = 321;
constexpr std::uint32_t CLERK = 730;
constexpr std::uint32_t ENDER = 731;
constexpr float SLACK = 1.0e-4f;  // relative slack of float comparisons
constexpr float AT_PLACE_SECONDS = NodeRoute::AT_PLACE_YARDS / RUN_SPEED;

bool AtLeast(float a, float b) { return a >= b - SLACK * std::max(1.0f, std::fabs(b)); }

// Square-centred coordinates
float Mid(std::int32_t cell) { return (static_cast<float>(cell) + 0.5f) * FIELD_CELL_YARDS; }

// The real search, counting its calls
struct Counted
{
    TravelGraph const* graph{nullptr};
    std::uint32_t calls{0};
    bool transport{false};  // ships ride (Planting::Vessel)
    // Planner-2 PT4: a search from any place but `bot` gives its seconds times this (a quicker way on from there, so
    // a walk there and on can be shorter than the walk straight on); 1: the graph's own
    float scale{1.0f};
    Place bot{};
    std::uint32_t expanded{0};  // logic cost LG5: the nodes the searches settled, summed
    // Logic cost LG18: the old arm, a wide search that settles every node it reaches (the wanted nodes left out);
    // and the wanted nodes kept (the rest dropped: the look then reads nodes the search did not settle)
    bool wideAll{false};
    std::size_t wantedKept{std::numeric_limits<std::size_t>::max()};

    NodeRoute::Search Search()
    {
        return [this](Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
        {
            ++calls;
            std::span<std::uint32_t const> const asked =
                wideAll ? std::span<std::uint32_t const>() : wanted.first(std::min(wanted.size(), wantedKept));
            if (scale == 1.0f || (from.map == bot.map && from.x == bot.x && from.y == bot.y && from.z == bot.z))
            {
                TravelRoute::NodeCosts same = CostsAt(*graph, from, boundSeconds, transport, asked);
                expanded += same.expandedNodes;
                return same;
            }
            TravelRoute::NodeCosts costs = CostsAt(*graph, from, boundSeconds / scale, transport, asked);
            for (float& seconds : costs.seconds)
                seconds = std::isfinite(seconds) ? seconds * scale : seconds;
            expanded += costs.expandedNodes;
            return costs;
        };
    }
};

NodeRoute::Ask RouteAsk(Place const& at, std::uint8_t level = 10)
{
    NodeRoute::Ask ask;
    ask.mapId = at.map;
    ask.x = at.x;
    ask.y = at.y;
    ask.z = at.z;
    ask.level = level;
    ask.runSpeed = RUN_SPEED;
    return ask;
}

NodeRoute::Plan RouteOf(World const& world, QuestIndex const& index, std::vector<Need> const& needs,
                        NodeRoute::Ask const& ask, NodeTargets const* targets = nullptr)
{
    Counted counted{&world.graph};
    return NodeRoute::Build(world.graph, targets ? *targets : *world.targets, index, needs, ask, counted.Search());
}

std::string RouteText(NodeRoute::Plan const& plan)
{
    std::string text;
    char line[256];
    for (Route::Stop const& stop : plan.stops)
    {
        QuestOrder const& order = stop.order;
        std::snprintf(
            line, sizeof line,
            "n%u %s/%s %llx (%.3f,%.3f,%.3f) walk=%.6f stay=%.6f worth=%.6f rate=%.6f priced=%.6f:", order.node,
            QuestOrderWordName(order.word), QuestOrderEndName(order.end), static_cast<unsigned long long>(order.cell),
            static_cast<double>(order.x), static_cast<double>(order.y), static_cast<double>(order.z),
            static_cast<double>(order.walkMinutes), static_cast<double>(order.minutes), static_cast<double>(stop.worth),
            static_cast<double>(order.worthPerMinute), static_cast<double>(order.pricedMinutes));
        text += line;
        for (QuestOrderNeed const& expected : order.expected)
        {
            std::snprintf(line, sizeof line, "%u.%u.%u,", expected.quest, expected.objective, expected.credits);
            text += line;
        }
        text += "|";
    }
    for (QuestOrderNeed const& gap : plan.unreached)
    {
        std::snprintf(line, sizeof line, "unreached %u.%u.%u|", gap.quest, gap.objective, gap.credits);
        text += line;
    }
    std::snprintf(line, sizeof line, "worth=%.6f minutes=%.6f steps=%u", static_cast<double>(plan.worth),
                  static_cast<double>(plan.minutes), plan.searches + plan.remembered);
    return text + line;
}

bool Expects(QuestOrder const& order, std::uint32_t quest, std::uint32_t objective)
{
    return std::find(order.expected.begin(), order.expected.end(), QuestOrderNeed{quest, objective, 0}) !=
           order.expected.end();
}

bool ExpectsAny(NodeRoute::Plan const& plan, std::uint32_t first, std::uint32_t last)
{
    for (Route::Stop const& stop : plan.stops)
        for (QuestOrderNeed const& need : stop.order.expected)
            if (need.quest >= first && need.quest <= last)
                return true;
    return false;
}

std::optional<std::uint32_t> OpenNeed(std::vector<Need> const& needs, std::uint32_t quest, std::uint32_t objective)
{
    for (std::uint32_t i = 0; i < needs.size(); ++i)
        if (needs[i].quest == quest && needs[i].objective == objective && needs[i].left)
            return i;
    return std::nullopt;
}

bool Holds(std::span<std::uint32_t const> nodes, std::uint32_t node)
{
    return std::binary_search(nodes.begin(), nodes.end(), node);
}

// A memory as RememberedNodes gives it: each list sorted, a node in one list only (one block per node)
void SortMemory(NodeMemory& memory)
{
    for (std::vector<std::uint32_t>* nodes : {&memory.dry, &memory.shut})
    {
        std::sort(nodes->begin(), nodes->end());
        nodes->erase(std::unique(nodes->begin(), nodes->end()), nodes->end());
    }
    std::erase_if(memory.dry, [&memory](std::uint32_t node) { return Holds(memory.shut, node); });
}

QuestPlace PlaceAt(std::uint32_t entry, std::uint32_t map, float x, float y)
{
    QuestPlace place;
    place.mapId = map;
    place.x = x;
    place.y = y;
    place.entry = entry;
    return place;
}

// A hand-built world: the planting, its graph and targets, the quests, the needs and the bot's ask
struct Fixed
{
    Planting p;
    World world;
    QuestIndex index;
    std::vector<Need> needs;
    NodeRoute::Ask ask;
    std::vector<std::pair<std::uint32_t, float>> dial;  // Dial(index), the ask's pricing's (Dialled)
};

void PlantFixed(Fixed& f, std::string const& what) { Check(Plant(f.p, f.world).empty(), what + ": the graph plants"); }

// The index's quests priced by their xpBase (Dial): the ask's pricing, set after the ask
void Dialled(Fixed& f)
{
    f.dial = Dial(f.index);
    f.ask.pricing.unlockBonus = f.dial;
}

NodeRoute::Plan RouteOf(Fixed const& f) { return RouteOf(f.world, f.index, f.needs, f.ask); }

// The choices of the first step, from the bot
std::vector<NodeRoute::Choice> FirstChoices(Fixed const& f, NodeRoute::Offers& offers)
{
    offers.List(f.needs);
    std::vector<NodeRoute::Candidate> const candidates =
        offers.Priced(f.needs, CostsAt(f.world.graph, {f.ask.mapId, f.ask.x, f.ask.y, f.ask.z}, BOUND_SECONDS));
    return NodeRoute::Choices(candidates, f.ask);
}

// Eight wolves at node 1 (square 0, 0), an NPC at node 2 (square 2, 0), eight boars at node 3 (square 7, 0). Quest
// 90 (1000 XP, two wolves) is handed in at the NPC, who gives quest 91 (500 XP, six boars). The bot at node 1
void WolvesAndBoars(Fixed& f, bool wolvesInLog)
{
    Planting& p = f.p;
    p.Node(1, Mid(0), Mid(0));
    p.Node(2, Mid(2), Mid(0));
    p.Node(3, Mid(7), Mid(0));
    p.Link(1, 2);
    p.Link(2, 3);
    p.Spawns(1, WOLF, 8);
    p.Spawn(2, FieldKind::Creature, CLERK);
    p.Spawns(3, BOAR, 8);
    PlantFixed(f, "wolves and boars");
    QuestRecord wolves = MakeQuest(90, 1000, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)});
    wolves.enders = {0};
    QuestRecord boars = MakeQuest(91, 500, {MakeObjective(ObjectiveKind::Kill, BOAR, 6, 0)});
    boars.givers = {0};
    f.index = FixedIndex({wolves, boars});
    f.index.places.push_back(PlaceAt(CLERK, MAP_A, Mid(2), Mid(0)));
    std::vector<QuestSlot> log;
    if (wolvesInLog)
        log.push_back({90, 0, {}});
    f.ask = RouteAsk(p.PlaceOf(1));
    Dialled(f);
    f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
    if (std::optional<Need> take = TakeNeed(f.index, f.index.quests[1], 0, f.ask.pricing, MAP_A))
        f.needs.push_back(std::move(*take));
}

// The wolves' node, then the hand-in and the take at the NPC's, planned with the log as it will be, then the boars the
// take opens: only the horizon and the stop limit end a route. The two wolves are priced by their work, a minute, and
// bound by the stay. Questing-4 QU39: a quest's field work counts its worth (all its work, none done before), its
// hand-in the worth again, a take nothing. The take at the NPC's is a second first stop, so two whole routes are built
// (questing-3 QT28): the one begun at the wolves has earned more when it ends, the other never hands in. Seven steps
// over three places, each place searched once
void FieldThenHandIn()
{
    Fixed f;
    WolvesAndBoars(f, true);
    NodeRoute::Meter meter;
    NodeRoute::Ask ask = f.ask;
    ask.meter = &meter;
    Counted counted{&f.world.graph};
    NodeRoute::Plan const plan =
        NodeRoute::Build(f.world.graph, *f.world.targets, f.index, f.needs, ask, counted.Search());
    // Logic cost LG5: the meter's expanded nodes are the searches' own, and every search asked is counted
    Check(meter.searches >= 1 && meter.searches == counted.calls && meter.expanded > 0 &&
              meter.expanded == counted.expanded && meter.listedRead > 0,
          "route: the meter counts the searches asked, the nodes they settled and the listed nodes read");
    double const walk = 200.0 / 7.0 / 60.0;
    double const far = 500.0 / 7.0 / 60.0;
    Check(plan.stops.size() == 3, "route: wolves, the NPC, then the boars: three orders: " + RouteText(plan));
    if (plan.stops.size() != 3)
        return;
    QuestOrder const& first = plan.stops[0].order;
    QuestOrder const& second = plan.stops[1].order;
    QuestOrder const& third = plan.stops[2].order;
    Check(first.word == QuestOrderWord::Field && first.node == 1 && first.cell == FieldCellKey(MAP_A, 0, 0) &&
              first.x == Mid(0) && first.y == Mid(0) && first.z == 0.0f && first.expected.size() == 1 &&
              first.expected[0] == QuestOrderNeed{90, 0, 0} && first.expected[0].credits == 2 &&
              Near(plan.stops[0].worth, 1000.0) && first.walkMinutes == 0.0f && Near(first.minutes, 5.0) &&
              Near(first.pricedMinutes, 1.0) && Near(first.worthPerMinute, 1000.0) &&
              first.end == QuestOrderEnd::Done && Near(first.allowanceYards, 184.0),
          "route: node 1, two wolves for 1000 (all the quest's work), priced a minute (their work), bound by the 5 "
          "minutes, allowance 184 yd");
    Check(second.word == QuestOrderWord::HandIn && second.node == 2 && second.cell == FieldCellKey(MAP_A, 2, 0) &&
              second.expected.size() == 2 && second.expected[0] == QuestOrderNeed{90, HAND_IN, 0} &&
              second.expected[1] == QuestOrderNeed{91, TAKE, 0} && Near(plan.stops[1].worth, 1000.0) &&
              Near(second.walkMinutes, walk) && Near(second.minutes, 0.5) && Near(second.pricedMinutes, 0.5) &&
              Near(second.worthPerMinute, 2000.0),
          "route: node 2, the hand-in 1000 and the take 0 in two quarter minutes, the search's 200 yd away");
    Check(third.word == QuestOrderWord::Field && third.node == 3 && third.expected.size() == 1 &&
              third.expected[0] == QuestOrderNeed{91, 0, 0} && third.expected[0].credits == 6 &&
              Near(plan.stops[2].worth, 500.0) && Near(third.walkMinutes, far) && Near(third.minutes, 5.0) &&
              Near(third.pricedMinutes, 3.0) && Near(third.worthPerMinute, 500.0 / 3.0),
          "route: node 3, the six boars the take opened, worth less a minute than the route before: no rate ends it");
    Check(Near(plan.worth, 2500.0) && Near(plan.minutes, 4.5 + walk + far) &&
              Near(NodeRoute::WorthPerMinute(plan), 2500.0 / (4.5 + walk + far)) && plan.unreached.empty(),
          "route: 2500 in 4.5 priced minutes and the walks");
    Check(plan.searches == 3 && plan.remembered == 4 && counted.calls == 3 && meter.searches == 3 &&
              meter.remembered == 4 && meter.fieldStops == 2 && plan.failure == TravelRoute::Failure::None,
          "route: seven steps (the first, three of each route), three searches, four read again; the meter counts "
          "the taken route's two field stops: " +
              RouteText(plan));
    float const walking = static_cast<float>(1.0 + walk / 2.0);
    float const handingIn = static_cast<float>(1.25 + walk);
    Check(Near(NodeRoute::WorthAt(plan, 0.5f), 500.0) && Near(NodeRoute::WorthAt(plan, walking), 1000.0) &&
              Near(NodeRoute::WorthAt(plan, handingIn), 1500.0) &&
              Near(NodeRoute::WorthAt(plan, plan.minutes), 2500.0) && NodeRoute::WorthAt(plan, 0.0f) == 0.0f,
          "route: a stay earns evenly over its priced time, a walk nothing");

    NodeRoute::Ask every = ask;
    every.meter = nullptr;
    every.rememberSearches = false;
    Counted all{&f.world.graph};
    NodeRoute::Plan const apart =
        NodeRoute::Build(f.world.graph, *f.world.targets, f.index, f.needs, every, all.Search());
    Check(RouteText(apart) == RouteText(plan) && apart.searches == 7 && apart.remembered == 0 && all.calls == 7,
          "route: the build that remembers no search gives the same plan from seven searches");
}

// A use waits for the item the quest's own drop gives (QuestObjective::needs), so the log lists only the drop. The
// route opens the use once it expects the item, and the hand-in only after the use: wolves, the lever, then the clerk
void FetchThenUse()
{
    constexpr std::uint32_t LEVER = 9100;
    constexpr std::uint32_t KEY = 9101;
    Fixed f;
    Planting& p = f.p;
    p.Node(1, Mid(0), Mid(0));
    p.Node(2, Mid(2), Mid(0));
    p.Node(3, Mid(4), Mid(0));
    p.Link(1, 2);
    p.Link(2, 3);
    p.Spawns(1, WOLF, 8);
    p.Spawn(2, FieldKind::Object, LEVER);
    p.Spawn(3, FieldKind::Creature, CLERK);
    PlantFixed(f, "fetch then use");
    QuestObjective lever = MakeObjective(ObjectiveKind::Object, LEVER, 1, 0);
    lever.needs = POI_FIRST_ITEM;
    QuestObjective key = MakeObjective(ObjectiveKind::Item, KEY, 1, POI_FIRST_ITEM);
    key.sourceKinds = SourceBit(SourceKind::Corpse);
    QuestRecord quest = MakeQuest(95, 1000, {lever, key});
    quest.enders = {0};
    f.index = FixedIndex({quest});
    f.index.places.push_back(PlaceAt(CLERK, MAP_A, Mid(4), Mid(0)));
    SourceGather gather;
    LootRow drop;
    drop.lootId = WOLF;
    drop.item = KEY;
    drop.chance = 100.0f;
    drop.questRequired = true;
    gather.tables[static_cast<std::size_t>(SourceKind::Corpse)].push_back(drop);
    gather.owners.push_back({SourceKind::Corpse, WOLF, WOLF});
    gather.spawns.push_back({WOLF, false, MAP_A, Mid(0), Mid(0), 0.0f});
    f.index.sources = SourceTable::Build(std::move(gather));
    f.ask = RouteAsk(p.PlaceOf(1));
    Dialled(f);
    std::vector<QuestSlot> const log = {{95, 0, {}}};
    f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
    Check(f.needs.size() == 1 && f.needs[0].objective == 1, "fetch: the log lists the drop alone");
    NodeRoute::Plan const plan = RouteOf(f);
    Check(plan.stops.size() == 3 && Expects(plan.stops[0].order, 95, 1) && Expects(plan.stops[1].order, 95, 0) &&
              Expects(plan.stops[2].order, 95, HAND_IN),
          "fetch: the drop, then the use it opens, then the hand-in: " + RouteText(plan));
}

// Questing-3 QT25 (QT.11): a failed order's node A is remembered, and nothing around it. Node A holds wolves and the
// ender of a ready quest, node B 60 yd from A (in A's own square) the same wolves, the bot 170 yd from A on the side
// away from B. Without a memory A is the first stop. A dry: B is the first stop and A gives the hand-in alone; danger
// or unreached (the shut list): A gives no stop at all. The square rule this replaced closed B with A
void RememberedNodes()
{
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 60.0f, 0.0f);
    f.p.Node(3, -170.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(1, 3);
    f.p.Spawns(1, WOLF, 8);
    f.p.Spawn(1, FieldKind::Creature, CLERK);
    f.p.Spawns(2, WOLF, 8);
    PlantFixed(f, "remembered nodes");
    QuestRecord small = MakeQuest(92, 10, {MakeObjective(ObjectiveKind::Kill, WOLF, 1, 0)});
    small.enders = {0};
    f.index = FixedIndex({small, MakeQuest(93, 2000, {MakeObjective(ObjectiveKind::Kill, WOLF, 10, 0)})});
    f.index.places.push_back(PlaceAt(CLERK, MAP_A, 0.0f, 0.0f));
    std::vector<QuestSlot> const log = {{92, QuestPlan::SLOT_COMPLETE, {1, 0, 0, 0}}, {93, 0, {}}};
    f.ask = RouteAsk(f.p.PlaceOf(3));
    Dialled(f);
    f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
    f.ask.firstStops = 1;  // the route of the best single stops: the first stop tells the memory's effect
    std::uint64_t const squareA = FieldCellKeyAt(MAP_A, 0.0f, 0.0f);
    Check(FieldCellKeyAt(MAP_A, 60.0f, 0.0f) == squareA,
          "remembered: B lies in A's square, which the square rule closed with A");
    auto const atNode = [](NodeRoute::Plan const& plan, std::uint32_t node)
    {
        return std::find_if(plan.stops.begin(), plan.stops.end(),
                            [node](Route::Stop const& stop) { return stop.order.node == node; });
    };

    // The first step's choices: each node with whether its offer is a visit alone
    auto const choicesOf = [&f](NodeRoute::Ask const& ask)
    {
        NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(ask));
        offers.List(f.needs);
        std::vector<NodeRoute::Candidate> const candidates =
            offers.Priced(f.needs, CostsAt(f.world.graph, {ask.mapId, ask.x, ask.y, ask.z}, BOUND_SECONDS));
        std::vector<std::pair<std::uint32_t, bool>> nodes;
        for (NodeRoute::Choice const& choice : NodeRoute::Choices(candidates, ask))
            nodes.emplace_back(choice.candidate.node, choice.candidate.offer->visitOnly);
        return nodes;
    };

    NodeRoute::Plan const open = RouteOf(f);
    Check(!open.stops.empty() && open.stops[0].order.node == 1 && open.stops[0].order.word == QuestOrderWord::Field &&
              Expects(open.stops[0].order, 93, 0),
          "remembered: nothing remembered, A is the first stop, with its wolves: " + RouteText(open));

    std::vector<std::uint32_t> const a = {1};
    NodeRoute::Ask dry = f.ask;
    dry.dryNodes = a;
    NodeRoute::Plan const dryPlan = RouteOf(f.world, f.index, f.needs, dry);
    auto const dryA = atNode(dryPlan, 1);
    Check(
        !dryPlan.stops.empty() && dryPlan.stops[0].order.node == 2 &&
            dryPlan.stops[0].order.word == QuestOrderWord::Field && Expects(dryPlan.stops[0].order, 93, 0),
        "remembered: A dry, the node 60 yd from A with the same wolves is the first stop (mutant: the square rule): " +
            RouteText(dryPlan));
    Check(dryA != dryPlan.stops.end() && dryA->order.word == QuestOrderWord::HandIn &&
              dryA->order.expected.size() == 1 && Expects(dryA->order, 92, HAND_IN),
          "remembered: A dry, its hand-in is still a stop, without its field work (mutant: Choices drops dry nodes): " +
              RouteText(dryPlan));
    std::vector<std::pair<std::uint32_t, bool>> const dryChoices = choicesOf(dry);
    NodeRoute::Offer const alone = NodeRoute::OfferAlone(*f.world.targets, f.needs, 1, f.ask.stayMinutes, true);
    Check(
        std::find(dryChoices.begin(), dryChoices.end(), std::pair<std::uint32_t, bool>{1, true}) != dryChoices.end() &&
            alone.visitOnly && alone.needs.size() == 1 && f.needs[alone.needs[0].need].kind == NeedKind::HandIn,
        "remembered: A dry offers its visit alone, as OfferAlone asked for a dry node");

    // Danger and unreached are one list in the route's ask (GoalApply::RememberedNodes); the goal-apply selftest maps
    // the causes
    NodeRoute::Ask shut = f.ask;
    shut.shutNodes = a;
    NodeRoute::Plan const shutPlan = RouteOf(f.world, f.index, f.needs, shut);
    std::vector<std::pair<std::uint32_t, bool>> const shutChoices = choicesOf(shut);
    Check(atNode(shutPlan, 1) == shutPlan.stops.end() && !shutPlan.stops.empty() && shutPlan.stops[0].order.node == 2 &&
              std::none_of(shutChoices.begin(), shutChoices.end(),
                           [](std::pair<std::uint32_t, bool> const& choice) { return choice.first == 1; }),
          "remembered: A shut (danger, unreached): no stop and no choice at A, B first: " + RouteText(shutPlan));

    // The bound of a refused hand-in at a dry node (QT25): each refusal is a give-up (QuestFail no_ender), and a quest
    // given up twice is in givenUp (QuestFail::GivenUp at GIVE_UP_LIMIT), whose hand-in is no need, so A gives no stop
    std::vector<std::uint32_t> const givenUp = {92};
    std::vector<Need> const gaveUpNeeds = Needs(f.index, log, 0, f.ask.pricing, 1, givenUp);
    NodeRoute::Plan const gaveUpPlan = RouteOf(f.world, f.index, gaveUpNeeds, dry);
    Check(
        atNode(gaveUpPlan, 1) == gaveUpPlan.stops.end() && !gaveUpPlan.stops.empty(),
        "remembered: A dry and its quest given up: no stop at A, the visit does not repeat: " + RouteText(gaveUpPlan));
}

// The bot without a quest
void Empty()
{
    Fixed bare;
    WolvesAndBoars(bare, false);
    NodeRoute::Plan const taking = RouteOf(bare);
    Check(bare.needs.size() == 1 && taking.stops.size() == 2 && taking.stops[0].order.word == QuestOrderWord::HandIn &&
              Expects(taking.stops[0].order, 91, TAKE) && taking.stops[1].order.node == 3 &&
              Expects(taking.stops[1].order, 91, 0),
          "route: an empty log and a giver within the bound: a route to the giver, then to the boars the take opens");
    Check(RouteOf(bare.world, bare.index, {}, bare.ask).stops.empty(), "route: no needs, no route");
}

// Register row G344: the bot stands at the ender of a ready quest worth little, a rich node 300 yd away. The plan
// hands in here first, then goes to the wolves
void HandInHere()
{
    Fixed f;
    f.p.Node(1, Mid(0), Mid(0));
    f.p.Node(2, Mid(3), Mid(0));
    f.p.Link(1, 2);
    f.p.Spawn(1, FieldKind::Creature, CLERK);
    f.p.Spawns(2, WOLF, 8);
    PlantFixed(f, "hand-in here");
    QuestRecord small = MakeQuest(92, 10, {MakeObjective(ObjectiveKind::Kill, WOLF, 1, 0)});
    small.enders = {0};
    f.index = FixedIndex({small, MakeQuest(93, 2000, {MakeObjective(ObjectiveKind::Kill, WOLF, 10, 0)})});
    f.index.places.push_back(PlaceAt(CLERK, MAP_A, Mid(0), Mid(0)));
    std::vector<QuestSlot> const log = {{92, QuestPlan::SLOT_COMPLETE, {1, 0, 0, 0}}, {93, 0, {}}};
    f.ask = RouteAsk(f.p.PlaceOf(1));
    Dialled(f);
    f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
    NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
    std::vector<NodeRoute::Choice> const choices = FirstChoices(f, offers);
    Check(!choices.empty() && choices.front().candidate.node == 2 && !choices.front().candidate.offer->visitOnly,
          "route: by worth per minute alone the wolves' node comes before the small hand-in");
    NodeRoute::Plan const plan = RouteOf(f);
    Check(plan.stops.size() >= 2 && plan.stops[0].order.word == QuestOrderWord::HandIn &&
              plan.stops[0].order.node == 1 && Expects(plan.stops[0].order, 92, HAND_IN) &&
              Near(plan.stops[0].worth, 10.0) && Near(plan.stops[0].order.minutes, 0.25) &&
              plan.stops[1].order.word == QuestOrderWord::Field && plan.stops[1].order.node == 2 &&
              Expects(plan.stops[1].order, 93, 0),
          "route: the ready quest is handed in here by the first order, the wolves are the second: " + RouteText(plan));
}

// QS7, round 3's class quest letter: the ender of a ready quest worth little stands 140 yd off, a rich node the other
// way that pays more per minute. The route hands it in first, before it leads away. The bound: an ender 200 yd off,
// beyond the 150 yd at place, is not put first
void HandInBeside()
{
    for (float const off : {140.0f, 200.0f})
    {
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, off, 0.0f);
        f.p.Node(3, -200.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(1, 3);
        f.p.Spawn(2, FieldKind::Creature, CLERK);
        f.p.Spawns(3, WOLF, 8);
        PlantFixed(f, "hand-in beside");
        QuestRecord letter = MakeQuest(96, 80, {});
        letter.enders = {0};
        f.index = FixedIndex({letter, MakeQuest(97, 4000, {MakeObjective(ObjectiveKind::Kill, WOLF, 8, 0)})});
        f.index.places.push_back(PlaceAt(CLERK, MAP_A, off, 0.0f));
        std::vector<QuestSlot> const log = {{96, QuestPlan::SLOT_COMPLETE, {0, 0, 0, 0}}, {97, 0, {}}};
        f.ask = RouteAsk(f.p.PlaceOf(1));
        Dialled(f);
        f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
        NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
        std::vector<NodeRoute::Choice> const choices = FirstChoices(f, offers);
        Check(!choices.empty() && choices.front().candidate.node == 3,
              "route: by worth per minute alone the wolves' node comes before the letter");
        NodeRoute::Plan const plan = RouteOf(f);
        Check(!plan.stops.empty() && Expects(plan.stops[0].order, 96, HAND_IN) == (off < NodeRoute::AT_PLACE_YARDS),
              "route: a ready quest is handed in first at place (140 yd), not 200 yd off: " + RouteText(plan));
    }
}

// The bot at node 1 between node 2 (square 3, 0) and node 3 (square -3, 0), 300 yd each way
void TwoWays(Fixed& f, std::string const& what)
{
    f.p.Node(1, Mid(0), Mid(0));
    f.p.Node(2, Mid(3), Mid(0));
    f.p.Node(3, Mid(-3), Mid(0));
    f.p.Link(1, 2);
    f.p.Link(1, 3);
    PlantFixed(f, what);
    f.ask = RouteAsk(f.p.PlaceOf(1));
}

// Quest 90 is ready and its ender stands one way; quest 91 is given the other way
void HandInOrTake(Fixed& f)
{
    f.p.Spawn(2, FieldKind::Creature, ENDER);
    f.p.Spawn(3, FieldKind::Creature, CLERK);
    TwoWays(f, "items prefer the hand-in");
    QuestGather gather;
    gather.quests = {MakeQuest(90, 100, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)}),
                     MakeQuest(91, 800, {MakeObjective(ObjectiveKind::Kill, BOAR, 6, 0)})};
    gather.places = {PlaceAt(ENDER, MAP_A, Mid(3), Mid(0)), PlaceAt(CLERK, MAP_A, Mid(-3), Mid(0))};
    gather.relations = {{90, ENDER, false, true}, {91, CLERK, false, false}};
    f.index = QuestIndex::Build(gather);
    Dialled(f);
}

// questing-2 QS5 (c): the valley and the next hub. Four quests are held in the valley, at its camp (node 1, where
// squares 0 and 1 of rows 0 and 1 meet), and four at the next hub (node 5 in square 5 of row 0), each of its own
// creature at the quest's level: 3 in the valley, 6 (hubLevel) at the hub. The hub's quests are twice the standard
// size of level 6, so only their colour keeps a level 3 bot from them. With `beside` the bot also holds quest 68 of
// level 6, whose four kills are the valley's first creature. The bot stands at the camp. A valley quest wants 2 kills,
// not the cells' 4: the cells counted each quest's kills in a stay of its own, and the valley's 10 kills with quest
// 68 fill one stay of 5 minutes
constexpr std::uint32_t HUB_CREATURE = 330;  // quest 60 + i kills creature 330 + i
constexpr std::int32_t VALLEY_LEVEL = 3;
constexpr std::int32_t HUB_LEVEL = 6;
constexpr std::int32_t HUB_CELL = 5;
constexpr std::uint32_t HUB_NODE = 5;
constexpr std::uint32_t BESIDE_QUEST = 68;
constexpr std::uint32_t HUB_XP = 1080;  // 2 x LEVEL_XP of level 6

void ValleyAndHub(Fixed& f, std::uint8_t level, bool beside, std::int32_t hubLevel = HUB_LEVEL)
{
    Planting& p = f.p;
    p.Node(1, FIELD_CELL_YARDS, FIELD_CELL_YARDS);
    p.Node(HUB_NODE, Mid(HUB_CELL), Mid(0));
    p.Link(1, HUB_NODE);
    std::vector<QuestRecord> quests;
    std::vector<QuestSlot> log;
    for (std::uint32_t i = 0; i < 8; ++i)
    {
        bool const hub = i >= 4;
        std::int32_t const questLevel = hub ? hubLevel : VALLEY_LEVEL;
        p.Spawns(hub ? HUB_NODE : 1, HUB_CREATURE + i, 8, 60);
        QuestRecord quest = MakeQuest(60 + i, hub ? HUB_XP : 250,
                                      {MakeObjective(ObjectiveKind::Kill, HUB_CREATURE + i, hub ? 4 : 2, 0)});
        quest.level = questLevel;
        quests.push_back(quest);
        log.push_back({quest.id, 0, {}});
    }
    QuestRecord orange = MakeQuest(BESIDE_QUEST, 250, {MakeObjective(ObjectiveKind::Kill, HUB_CREATURE, 4, 0)});
    orange.level = HUB_LEVEL;
    quests.push_back(orange);
    if (beside)
        log.push_back({BESIDE_QUEST, 0, {}});
    PlantFixed(f, "the valley and the hub");
    f.index = FixedIndex(std::move(quests));
    Pricing pricing;
    pricing.level = level;
    f.needs = Needs(f.index, log, 0, pricing, 1);
    f.ask = RouteAsk(p.PlaceOf(1), level);
    f.ask.pricing = pricing;
}

// Exit (QS5) on nodes: round 3's level 3 bot with its four yellow quests in the valley works them first; the hub's
// orange quests are no first stop (only the horizon and the stop limit end a route since questing-3 QT28, so they
// come after), and the orange quest whose kills lie in the valley is done on the way, at a valley stop. The same bot
// at level 7, the valley's quests green and the hub's yellow, moves on: the hub is the best single stop, and the whole
// routes put the four minutes of the kills the bot stands at before it
void ValleyOrHub()
{
    Fixed round3;
    ValleyAndHub(round3, 3, true);
    NodeRoute::Plan const stays = RouteOf(round3);
    std::printf("info: route, level 3 in the valley: %s\n", RouteText(stays).c_str());
    bool allValley = true;
    for (std::uint32_t quest = 60; quest < 64; ++quest)
        allValley = allValley && ExpectsAny(stays, quest, quest);
    bool besideInValley = false;
    for (Route::Stop const& stop : stays.stops)
        besideInValley = besideInValley || (stop.order.node != HUB_NODE && Expects(stop.order, BESIDE_QUEST, 0));
    bool hubFirst = false;
    for (std::uint32_t quest = 64; quest < 68 && !stays.stops.empty(); ++quest)
        hubFirst = hubFirst || Expects(stays.stops.front().order, quest, 0);
    Check(!stays.stops.empty() && stays.stops.front().order.node != HUB_NODE && allValley && !hubFirst,
          "route QS5: the level 3 bot works its four yellow valley quests first, none of the hub's orange ones");
    Check(besideInValley, "route QS5: an orange quest beside the yellow ones is done on the way, at a valley stop");
    Fixed yellowHub;
    ValleyAndHub(yellowHub, 3, true, HUB_LEVEL - 1);
    NodeRoute::Plan const walks = RouteOf(yellowHub);
    std::printf("info: route, level 3, the hub's quests yellow: %s\n", RouteText(walks).c_str());
    Check(ExpectsAny(walks, 64, 67), "route QS5: the control: the hub's quests one level lower (yellow) get a stop");

    Fixed later;
    ValleyAndHub(later, 7, false);
    NodeRoute::Plan const moves = RouteOf(later);
    std::printf("info: route, level 7 in the valley: %s\n", RouteText(moves).c_str());
    NodeRoute::Offers offers(*later.world.targets, later.world.graph, NodeRoute::Detail::OfferAskOf(later.ask));
    std::vector<NodeRoute::Choice> const choices = FirstChoices(later, offers);
    Check(!choices.empty() && choices.front().candidate.node == HUB_NODE && moves.stops.size() == 2 &&
              moves.stops[0].order.node == 1 && Near(moves.stops[0].order.pricedMinutes, 4.0) &&
              moves.stops[1].order.node == HUB_NODE && ExpectsAny(moves, 64, 67),
          "route QS5: with the valley's quests green and the hub's yellow the hub is the best single stop and the bot "
          "moves on to it, after the four minutes of the kills it stands at");
}

// QS5 (d): two equal yellow quests at two nodes equally far, one opening a yellow follow-up: the opener's node comes
// first (the pricing's checks are quest-fields-selftest.cpp's)
void ChainOpener()
{
    Fixed f;
    f.p.Spawns(2, 340, 8, 60);
    f.p.Spawns(3, 341, 8, 60);
    TwoWays(f, "the chain's opener");
    auto const quest = [](std::uint32_t id, std::uint32_t creature, std::int32_t level, std::uint32_t next)
    {
        QuestRecord record = MakeQuest(id, 900, {MakeObjective(ObjectiveKind::Kill, creature, 4, 0)});
        record.level = level;
        record.nextInChain = next;
        return record;
    };
    f.index = FixedIndex({quest(70, 340, 10, 72), quest(71, 341, 10, 0), quest(72, 340, 10, 0)});
    Pricing pricing;
    pricing.level = 10;
    f.ask.pricing = pricing;
    std::vector<QuestSlot> const log = {{70, 0, {}}, {71, 0, {}}};
    f.needs = Needs(f.index, log, 0, pricing, 1);
    NodeRoute::Plan const plan = RouteOf(f);
    std::printf("info: route, the chain's opener and an equal quest: %s\n", RouteText(plan).c_str());
    Check(!plan.stops.empty() && Expects(plan.stops.front().order, 70, 0) && !Expects(plan.stops.front().order, 71, 0),
          "route QS5: a chain's opener beats an equal quest without a follow-up: its node is the first stop");
}

// Questing-4 QU39 (QU.19, QU.30): the pull's planted cases. Yellow quests of the bot's level 10, each worth 1. The bot
// at node 1 (0, 0); node 2 beside it (40 yd, work at hand) or near it (300 yd, beyond the at-hand reach); node 3 two
// minutes off (840 yd)
constexpr std::uint32_t PULL_BEGUN = 81;  // eight boars at node 3
constexpr std::uint32_t PULL_NEAR = 82;   // eight wolves at node 2
constexpr float PULL_FAR_YARDS = 840.0f;
constexpr float PULL_BESIDE_YARDS = 40.0f;
constexpr float PULL_NEAR_YARDS = 300.0f;

QuestRecord PullQuest(std::uint32_t id, std::uint32_t creature)
{
    QuestRecord record = MakeQuest(id, 900, {MakeObjective(ObjectiveKind::Kill, creature, 8, 0)});
    record.level = 10;
    return record;
}

void PullWorld(Fixed& f, std::string const& what, float nearYards)
{
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, nearYards, 0.0f);
    f.p.Node(3, PULL_FAR_YARDS, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(1, 3);
    PlantFixed(f, what);
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.ask.pricing.level = 10;
}

// An empty log beside a giver: the take is the first stop and counts nothing itself; the wolves it opens come next
void PullTakeFirst()
{
    Fixed f;
    f.p.Spawn(2, FieldKind::Creature, CLERK);
    f.p.Spawns(3, WOLF, 8);
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 40.0f, 0.0f);
    f.p.Node(3, 400.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(2, 3);
    PlantFixed(f, "the pull: a take beside the bot");
    QuestRecord wolves = PullQuest(80, WOLF);
    wolves.givers = {0};
    f.index = FixedIndex({wolves});
    f.index.places.push_back(PlaceAt(CLERK, MAP_A, 40.0f, 0.0f));
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.ask.pricing.level = 10;
    if (std::optional<Need> take = TakeNeed(f.index, f.index.quests[0], 0, f.ask.pricing, MAP_A))
        f.needs.push_back(std::move(*take));
    NodeRoute::Plan const plan = RouteOf(f);
    std::printf("info: route QU39, an empty log beside a giver: %s\n", RouteText(plan).c_str());
    Check(plan.stops.size() >= 2 && Expects(plan.stops[0].order, 80, TAKE) && plan.stops[0].order.node == 2 &&
              plan.stops[0].worth == 0.0f && Expects(plan.stops[1].order, 80, 0) && plan.stops[1].order.node == 3,
          "route QU39: an empty log beside a giver: the take is the first stop, counting nothing itself, then the work "
          "it opens: " +
              RouteText(plan));
}

// Questing-4 QU39 (QU.32): an empty log, a giver 300 yd off at node 2 and its quest's eight boars at that node too. The
// stop that takes the quest works them in the same stay: one field order expects the take, then the kills, and counts
// the quest's worth, so the step's choice and the route's sum read one figure. The control: with the boars at node 3
// the take counts nothing and the boars are the next stop
void TakeAtItsNode()
{
    for (bool const atGiver : {true, false})
    {
        Fixed f;
        f.p.Spawn(2, FieldKind::Creature, CLERK);
        f.p.Spawns(atGiver ? 2 : 3, BOAR, 8);
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, 300.0f, 0.0f);
        f.p.Node(3, 700.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(2, 3);
        PlantFixed(f, "a take at its work's node");
        QuestRecord boars = PullQuest(83, BOAR);
        boars.givers = {0};
        f.index = FixedIndex({boars});
        f.index.places.push_back(PlaceAt(CLERK, MAP_A, 300.0f, 0.0f));
        f.ask = RouteAsk(f.p.PlaceOf(1));
        f.ask.pricing.level = 10;
        if (std::optional<Need> take = TakeNeed(f.index, f.index.quests[0], 0, f.ask.pricing, MAP_A))
            f.needs.push_back(std::move(*take));
        NodeRoute::Plan const plan = RouteOf(f);
        std::string const text = RouteText(plan);
        if (atGiver)
        {
            QuestOrder const* first = plan.stops.empty() ? nullptr : &plan.stops[0].order;
            Check(first && first->node == 2 && first->word == QuestOrderWord::Field && first->expected.size() == 2 &&
                      first->expected[0] == QuestOrderNeed{83, TAKE, 0} &&
                      first->expected[1] == QuestOrderNeed{83, 0, 0} && first->expected[1].credits == 8 &&
                      Near(plan.stops[0].worth, 1.0) && Near(plan.worth, 1.0) &&
                      Near(first->worthPerMinute, 1.0 / first->pricedMinutes),
                  "route QU39: an empty log, a giver and its quest's boars at one node: the take's stop works them in "
                  "the same stay, the take first, counting the quest's worth: " +
                      text);
        }
        else
            Check(plan.stops.size() >= 2 && plan.stops[0].order.node == 2 && Expects(plan.stops[0].order, 83, TAKE) &&
                      plan.stops[0].worth == 0.0f && plan.stops[1].order.node == 3 &&
                      Expects(plan.stops[1].order, 83, 0) && Near(plan.stops[1].worth, 1.0) && Near(plan.worth, 1.0),
                  "route QU39: the boars a node beyond the giver: the take counts nothing, the boars are the next "
                  "stop: " +
                      text);
    }
}

// Quest 81 begun (`done` of its 8 boars) two minutes off, quest 82 untouched `nearYards` from the bot. `deadly`: node
// 3's ground is deadly for the bot
void PullBegunWorld(Fixed& f, std::uint16_t done, DeadlyAt const* deadly = nullptr, float nearYards = PULL_BESIDE_YARDS)
{
    f.p.Spawns(2, WOLF, 8);
    f.p.Spawns(3, BOAR, 8);
    PullWorld(f, "the pull: begun far, untouched near", nearYards);
    f.index = FixedIndex({PullQuest(PULL_BEGUN, BOAR), PullQuest(PULL_NEAR, WOLF)});
    f.ask.deadly = deadly;
    std::vector<QuestSlot> const log = {{PULL_BEGUN, 0, {done, 0, 0, 0}}, {PULL_NEAR, 0, {}}};
    f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
}

void PullBegunOrNear()
{
    for (std::uint16_t const done : {std::uint16_t{6}, std::uint16_t{1}})
    {
        Fixed f;
        PullBegunWorld(f, done);
        std::optional<std::uint32_t> const begun = OpenNeed(f.needs, PULL_BEGUN, 0);
        double const pull = 1.0 / 8.0 / std::max((8.0 - done) / 8.0, 0.25);
        Check(begun && Near(f.needs[*begun].worthPerCredit, pull),
              "needs QU39: a credit of a quest at " + std::to_string(done) +
                  " of 8 counts its share of the work over the work left");
        NodeRoute::Plan const whole = RouteOf(f);
        double sum = 0.0;
        for (Route::Stop const& stop : whole.stops)
            sum += stop.worth;
        Check(Near(whole.worth, sum), "route QU39: the route's sum is its stops' counts");
        bool const begunFirst = done == 6;
        std::uint32_t const firstNode = begunFirst ? 3u : 2u;
        std::string const order = begunFirst ? "6 of 8 two minutes off before an untouched quest beside the bot"
                                             : "an untouched quest beside the bot before 1 of 8 two minutes off";
        // The whole routes: the route begun beside the bot earns more at the common time, since the begun quest's
        // route walks back. The untouched quest 40 yd off is work at hand, which stands before a begun quest in the
        // tie's order (plan item 5), so its route is compared and taken at 6 of 8 too. Plan item 6's "the begun one
        // first" holds for the step's own choice (below) and for the whole routes beyond the at-hand reach (after the
        // loop); at hand the two items disagree (QU39-pull.md)
        Check(!whole.stops.empty() && whole.stops[0].order.node == 2 && whole.tie == NodeRoute::TieWord::None,
              "route QU39: at " + std::to_string(done) +
                  " of 8 the whole route begins with the work at hand beside the bot: tie " +
                  NodeRoute::TIE_WORDS[static_cast<std::size_t>(whole.tie)] + ": " + RouteText(whole));
        f.ask.firstStops = 1;
        NodeRoute::Plan const plan = RouteOf(f);
        Check(!plan.stops.empty() && plan.stops[0].order.node == firstNode && Near(plan.stops[0].worth, 1.0),
              "route QU39: " + order + ", each stop counting the quest's worth: " + RouteText(plan));
    }
    // QU.30: 300 yd off the untouched quest is no work at hand and stands after the begun one the step put first, so
    // its route is not compared, though it earns more at the common time: the begun quest stays first, named by the tie
    {
        Fixed near;
        PullBegunWorld(near, 6, nullptr, PULL_NEAR_YARDS);
        NodeRoute::Plan const whole = RouteOf(near);
        Check(!whole.stops.empty() && whole.stops[0].order.node == 3 && Near(whole.stops[0].worth, 1.0) &&
                  whole.tie == NodeRoute::TieWord::Begun,
              "route QU39: 6 of 8 two minutes off before an untouched quest 300 yd off, in the whole routes too: tie " +
                  std::string(NodeRoute::TIE_WORDS[static_cast<std::size_t>(whole.tie)]) + ": " + RouteText(whole));
    }
    // The pull changes a count only: a nearly done quest in a field the bot may not enter is not listed
    DeadlyAt const deadlyFar = [](Place const& place, std::uint8_t, std::uint8_t)
    { return place.x > PULL_FAR_YARDS / 2.0f; };
    Fixed f;
    PullBegunWorld(f, 6, &deadlyFar);
    NodeRoute::Plan const plan = RouteOf(f);
    Check(!plan.stops.empty() && std::none_of(plan.stops.begin(), plan.stops.end(),
                                              [](Route::Stop const& stop) { return stop.order.node == 3; }),
          "route QU39: a nearly done quest on deadly ground is not listed: " + RouteText(plan));
}

// QS5 (d): two equal yellow quests at two nodes equally far, one with a reward item that is an upgrade for the bot:
// its node comes first. Questing-4 QU11: an orange quest's very large upgrade adds the ceiling (5 yellow quests of the
// bot's level) and draws the bot from an equal yellow quest
void UpgradeReward()
{
    Fixed f;
    f.p.Spawns(2, 350, 8, 60);
    f.p.Spawns(3, 351, 8, 60);
    TwoWays(f, "the upgrade");
    auto const quest = [](std::uint32_t id, std::uint32_t creature, std::int32_t level)
    {
        QuestRecord record = MakeQuest(id, 900, {MakeObjective(ObjectiveKind::Kill, creature, 4, 0)});
        record.level = level;
        return record;
    };
    f.index = FixedIndex({quest(85, 351, 10), quest(86, 350, 10), quest(88, 351, 14)});
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const upgrades = {{85, 3000}};
    Pricing pricing;
    pricing.level = 10;
    pricing.upgrades = upgrades;
    f.ask.pricing = pricing;
    std::vector<QuestSlot> const log = {{85, 0, {}}, {86, 0, {}}};
    f.needs = Needs(f.index, log, 0, pricing, 1);
    NodeRoute::Plan const plan = RouteOf(f);
    std::printf("info: route, a quest with an upgrade and an equal one: %s\n", RouteText(plan).c_str());
    Check(!plan.stops.empty() && Expects(plan.stops.front().order, 85, 0) && !Expects(plan.stops.front().order, 86, 0),
          "route QS5: a quest with an upgrade beats an equal one without: its node is the first stop");
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const hugeUpgrades = {{88, 10000000}};
    Pricing huge;
    huge.level = 10;
    huge.upgrades = hugeUpgrades;
    f.ask.pricing = huge;
    std::vector<QuestSlot> const dare = {{86, 0, {}}, {88, 0, {}}};
    f.needs = Needs(f.index, dare, 0, huge, 1);
    NodeRoute::Plan const bounded = RouteOf(f);
    std::printf("info: route, a yellow quest and an orange one with a very large upgrade: %s\n",
                RouteText(bounded).c_str());
    Check(!bounded.stops.empty() && Expects(bounded.stops.front().order, 88, 0) &&
              !Expects(bounded.stops.front().order, 86, 0),
          "route QU11: an orange quest's very large upgrade, at the ceiling, draws the bot from an equal yellow quest");
}

// Questing-3 QT24: seven field nodes around the bot, each a quest's; one quest with an upgrade, one with a follow-up,
// one green class quest (QU38: its bonus keeps it among the five). The print's listing of the first step: five
// choices in value order, each worth the sum of its quests' parts, its value the stop's, the first stop marked; the
// route the same with and without the listing
void ListedChoices()
{
    Fixed f;
    f.p.Node(1, Mid(0), Mid(0));
    std::array<std::pair<std::int32_t, std::int32_t>, 7> const cells = {
        {{2, 0}, {-2, 0}, {0, 3}, {0, -3}, {4, 1}, {-4, -1}, {1, 5}}};
    std::vector<QuestRecord> quests;
    std::vector<QuestSlot> log;
    for (std::uint32_t i = 0; i < cells.size(); ++i)
    {
        std::uint32_t const node = 2 + i;
        std::uint32_t const creature = 370 + i;
        f.p.Node(node, Mid(cells[i].first), Mid(cells[i].second));
        f.p.Link(1, node);
        f.p.Spawns(node, creature, 8, 60);
        QuestRecord quest = MakeQuest(170 + i, 300 + 100 * i, {MakeObjective(ObjectiveKind::Kill, creature, 4, 0)});
        quest.level = 10;
        quests.push_back(quest);
        log.push_back({quest.id, 0, {}});
    }
    quests[2].nextInChain = 180;
    quests[3].level = 7;
    quests.push_back(MakeQuest(180, 900, {MakeObjective(ObjectiveKind::Kill, 390, 4, 0)}));
    quests.back().level = 10;
    PlantFixed(f, "the listed choices");
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.index = FixedIndex(quests);
    std::vector<std::pair<std::uint32_t, std::uint32_t>> const upgrades = {{174, 4000}};
    std::vector<std::pair<std::uint32_t, float>> const classBonus = {{173, ClassQuests::CLASS_BONUS_QUESTS}};
    Pricing pricing;
    pricing.level = 10;
    pricing.upgrades = upgrades;
    pricing.unlockBonus = classBonus;
    f.ask.pricing = pricing;
    f.needs = Needs(f.index, log, 0, pricing, 1);
    NodeRoute::Plan const plain = RouteOf(f);
    NodeRoute::Meter meter;
    std::vector<NodeRoute::ListedChoice> listed;
    meter.choices = &listed;
    f.ask.meter = &meter;
    NodeRoute::Plan const plan = RouteOf(f);
    std::printf("info: route, the listed choices: %s\n", RouteText(plan).c_str());
    Check(RouteText(plan) == RouteText(plain), "route QT24: the listing leaves the route as it is");
    Check(listed.size() == NodeRoute::LISTED_CHOICES, "route QT24: seven choices, five listed");
    std::size_t taken = 0;
    bool ordered = true;
    bool adds = true;
    bool priced = true;
    std::set<std::string> terms;
    float best = 0.0f;
    for (NodeRoute::ListedChoice const& one : listed)
        best = std::max(best, one.value);
    for (std::size_t i = 0; i < listed.size(); ++i)
    {
        NodeRoute::ListedChoice const& one = listed[i];
        std::printf("info:   node %u value %.4f worth %.4f walk %.3f stay %.3f%s\n", one.node,
                    static_cast<double>(one.value), static_cast<double>(one.worth),
                    static_cast<double>(one.walkMinutes), static_cast<double>(one.stayMinutes),
                    one.taken ? " taken" : "");
        // QT34: the choices within the tie's margin of the best come first, in the tie's order
        if (i && listed[i - 1].value < one.value && listed[i - 1].value < (1.0f - NodeRoute::TIE_MARGIN) * best)
            ordered = false;
        if (one.taken)
            taken += !plan.stops.empty() && plan.stops.front().order.node == one.node ? 1 : 2;
        priced = priced && one.value == Route::StopValue(one.worth, one.walkMinutes, one.stayMinutes) &&
                 one.kind == NodeRoute::ChoiceKind::Field;
        float shares = 0.0f;
        float parts = 0.0f;
        for (NodeRoute::QuestPart const& part : one.quests)
        {
            shares += part.worth;
            parts += part.count + part.followUp + part.item;
            if (part.count > 0.0f)
                terms.insert("count");
            if (part.followUp > 0.0f)
                terms.insert("follow-up");
            if (part.item > 0.0f)
                terms.insert("item");
            if (part.colourShare < 1.0f)
                terms.insert("colour");
        }
        float const tolerance = 1e-4f * std::max(1.0f, one.worth);
        adds = adds && !one.quests.empty() && std::fabs(shares - one.worth) <= tolerance &&
               std::fabs(parts - one.worth) <= tolerance;
    }
    std::string named;
    for (std::string const& term : terms)
        named += " " + term;
    Check(ordered,
          "route QT24: the listed choices come in value order, those within the tie's margin of the best first");
    Check(taken == 1, "route QT24: one listed choice is marked taken, the route's first stop");
    Check(priced, "route QT24: each listed value is the stop's value of its worth, walk and stay; all are fields");
    Check(adds, "route QT24: each listed worth is its quests' shares and the sum of their parts");
    Check(terms.size() == 4, "route QT24: the listing shows count, follow-up, item and colour terms:" + named);
}

// A far node within the bound routes: node 2 lies 5,000 yd from the bot (11.9 minutes), node 3 15,000 yd beyond it
// (35.7 minutes, beyond the bound from either), node 9 on another map. Quest 83's creature spawns nowhere: it is the
// gap `unreached`, once for its two needs of one objective; the needs at node 3 and on the other map are no gap
void FarNodeAndUnreached()
{
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 5000.0f, 0.0f);
    f.p.Node(3, 20000.0f, 0.0f);
    f.p.Node(9, 0.0f, 0.0f, 0.0f, MAP_B);
    f.p.Node(10, 200.0f, 0.0f, 0.0f, MAP_B);
    f.p.Link(1, 2);
    f.p.Link(2, 3);
    f.p.Link(9, 10);
    f.p.Spawns(2, 610, 6);
    f.p.Spawns(3, 611, 6);
    f.p.Spawns(9, 612, 6);
    PlantFixed(f, "far nodes");
    f.needs = {KillNeed(80, 610, 2, 10.0f), KillNeed(81, 611, 2, 10.0f), KillNeed(82, 612, 2, 10.0f),
               KillNeed(83, 613, 2, 10.0f), KillNeed(83, 613, 1, 10.0f)};
    f.ask = RouteAsk(f.p.PlaceOf(1));
    NodeRoute::Plan const plan = RouteOf(f);
    Check(plan.stops.size() == 1 && plan.stops[0].order.node == 2 && Expects(plan.stops[0].order, 80, 0) &&
              Near(plan.stops[0].order.walkMinutes, 5000.0 / 7.0 / 60.0) && plan.searches == 2,
          "route: a far node within the bound routes, the one beyond it is no stop: " + RouteText(plan));
    Check(plan.unreached.size() == 1 && plan.unreached[0].quest == 83 && plan.unreached[0].objective == 0 &&
              plan.unreached[0].credits == 2,
          "route: `unreached` once for a quest and objective no node holds; beyond the bound and another map are no "
          "gap: " +
              RouteText(plan));
    // QS24d: the needs left out are the open ones in no order and no gap: a node holds them, or they are wide
    f.needs.push_back(KillNeed(84, 610, 1, 10.0f));
    f.needs.back().wide = true;
    std::vector<QuestOrder> const orders = {plan.stops[0].order};
    std::vector<NodeRoute::LeftOut> const out =
        NodeRoute::LeftOutNeeds(*f.world.targets, f.world.graph, f.needs, orders, f.ask.mapId);
    Check(out.size() == 3 && out[0].need == 1 && out[0].mapNodes == 1 && !out[0].wide && out[1].need == 2 &&
              out[1].mapNodes == 0 && !out[1].wide && out[2].need == 5 && out[2].wide,
          "route: left out are the need beyond the bound, the one on another map and the wide one, not the routed or "
          "the unreached");
}

// A member of two nodes, taken once: one spawn of creature 620 is held by nodes 2 and 3, two kills wanted; node 3 also
// holds the creatures of a need worth little. Both nodes offer the two kills; node 2 is the nearer and the first stop,
// and node 3, a stop because the horizon alone ends this route, offers only the other need then
void MemberTakenOnce()
{
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 200.0f, 0.0f);
    f.p.Node(3, 400.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(2, 3);
    std::uint32_t const guid = f.p.Spawn(2, FieldKind::Creature, 620, 60);
    f.p.Row(3, static_cast<std::uint8_t>(FieldKind::Creature), guid);
    f.p.Spawns(3, 621, 8);
    PlantFixed(f, "a member of two nodes");
    f.needs = {KillNeed(84, 620, 2, 30.0f), KillNeed(85, 621, 3, 1.0f)};
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.ask.firstStops = 1;
    NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
    std::vector<NodeRoute::Choice> const choices = FirstChoices(f, offers);
    bool atTwo = false;
    bool atThree = false;
    for (NodeRoute::Choice const& choice : choices)
    {
        atTwo = atTwo || (choice.candidate.node == 2 && Near(CreditsOf(*choice.candidate.offer, 0), 2.0));
        atThree = atThree || (choice.candidate.node == 3 && Near(CreditsOf(*choice.candidate.offer, 0), 2.0));
    }
    Check(atTwo && atThree, "route: a member of two nodes is offered at both");
    NodeRoute::Plan const plan = RouteOf(f);
    std::uint32_t taken = 0;
    std::uint32_t credits = 0;
    for (Route::Stop const& stop : plan.stops)
        for (QuestOrderNeed const& need : stop.order.expected)
            if (need.quest == 84)
            {
                ++taken;
                credits += need.credits;
            }
    Check(plan.stops.size() == 2 && plan.stops[0].order.node == 2 && plan.stops[1].order.node == 3 && taken == 1 &&
              credits == 2 && Expects(plan.stops[1].order, 85, 0) && plan.stops[1].order.expected.size() == 1,
          "route: a member of two nodes is taken once, at the first stop: " + RouteText(plan));
}

// Two nodes of the same offer at the same walk, either way round: the lower node id is the stop
void TieByNode()
{
    for (float const side : {200.0f, -200.0f})
    {
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, side, 0.0f);
        f.p.Node(3, -side, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(1, 3);
        f.p.Spawns(2, 630, 8);
        f.p.Spawns(3, 630, 8);
        PlantFixed(f, "a tie");
        f.needs = {KillNeed(86, 630, 20, 10.0f)};
        f.ask = RouteAsk(f.p.PlaceOf(1));
        NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
        std::vector<NodeRoute::Choice> const choices = FirstChoices(f, offers);
        NodeRoute::Plan const plan = RouteOf(f);
        Check(choices.size() == 2 && choices[0].value == choices[1].value && choices[0].candidate.node == 2 &&
                  !plan.stops.empty() && plan.stops[0].order.node == 2,
              "route: of two nodes worth the same per minute the lower node id is the stop: " + RouteText(plan));
    }
}

// --- Questing-3 QT34 (QT.23): the tie at the first stop's choice and the whole routes' comparison

// The first step's value at the node, or 0
float ValueAt(Fixed const& f, std::uint32_t node)
{
    NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
    for (NodeRoute::Choice const& choice : FirstChoices(f, offers))
        if (choice.candidate.node == node)
            return choice.value;
    return 0.0f;
}

// Planner PN3: the NPC of a quest's visit need in the index, standing at `at`
void PlaceVisit(Fixed& f, std::uint32_t quest, NeedKind kind, std::uint32_t entry, Place const& at)
{
    for (QuestRecord& record : f.index.quests)
        if (record.id == quest)
            (kind == NeedKind::HandIn ? record.enders : record.givers)
                .push_back(static_cast<std::uint32_t>(f.index.places.size()));
    f.index.places.push_back(PlaceAt(entry, at.map, at.x, at.y));
}

// The bot at node 1; node 2 `near` yd one way, node 3 `far` yd the other. Node 2 holds eight wolves (quest 101) or,
// with `handIn`, the clerk who ends the ready quest 103; node 3 eight boars (quest 102). Node 3's worth is set so that
// its value per minute is `ratio` times node 2's. Built from one first stop, unless `whole`
// visit3: node 3 is a take at the ender instead of the boar field
void TieWorld(Fixed& f, float near2, float far3, bool handIn, float ratio, bool whole = false, bool visit3 = false)
{
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, -near2, 0.0f);
    f.p.Node(3, far3, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(1, 3);
    if (handIn)
        f.p.Spawn(2, FieldKind::Creature, CLERK);
    else
        f.p.Spawns(2, WOLF, 8);
    if (visit3)
        f.p.Spawn(3, FieldKind::Creature, ENDER);
    else
        f.p.Spawns(3, BOAR, 8);
    PlantFixed(f, "a tie");
    f.index = FixedIndex({MakeQuest(101, 100, {}), MakeQuest(102, 100, {}), MakeQuest(103, 100, {})});
    f.needs = {handIn ? VisitNeed(103, NeedKind::HandIn, CLERK, 10.0f) : KillNeed(101, WOLF, 8, 10.0f),
               visit3 ? VisitNeed(102, NeedKind::Take, ENDER, 10.0f) : KillNeed(102, BOAR, 8, 10.0f)};
    if (handIn)
        PlaceVisit(f, 103, NeedKind::HandIn, CLERK, f.p.PlaceOf(2));
    if (visit3)
        PlaceVisit(f, 102, NeedKind::Take, ENDER, f.p.PlaceOf(3));
    f.ask = RouteAsk(f.p.PlaceOf(1));
    if (!whole)
        f.ask.firstStops = 1;
    else
        f.ask.maxStops = 1;  // the routes are their first stops: what each has earned at the common time is plain
    f.needs[1].worthPerCredit *= ratio * ValueAt(f, 2) / ValueAt(f, 3);
}

// Planner-7 PX9: the nodes' areas as the live index gives them (NodeZones): each planted spawn a quest place in its
// node's area
constexpr std::uint32_t OWN_AREA = 9;
constexpr std::uint32_t OTHER_AREA = 87;
constexpr std::uint32_t MINE_AREA = 57;  // planner-9 PR7: the map's area inside OWN_AREA, no node's vote
NodeZones AreasOf(Fixed const& f, std::vector<std::pair<std::uint32_t, std::uint32_t>> const& areaOfNode)
{
    QuestIndex index;
    for (NodeTargetRow const& row : f.p.rows)
        for (auto const& [node, area] : areaOfNode)
            if (row.node == node)
            {
                QuestPlace place;
                place.spawn = f.p.spawns[row.key - 1].guid;
                place.areaId = area;
                index.places.push_back(place);
            }
    return NodeZones::Build(f.world.graph, *f.world.targets, index);
}

std::string TieText(NodeRoute::Plan const& plan)
{
    return "tie " + std::string(NodeRoute::TIE_WORDS[static_cast<std::size_t>(plan.tie)]) + ": " + RouteText(plan);
}

std::vector<NodeRoute::Plan> WholeRoutes(World const& world, QuestIndex const& index, std::vector<Need> const& needs,
                                         NodeRoute::Ask const& ask,
                                         std::vector<std::pair<float, std::uint32_t>>* byValue = nullptr,
                                         std::vector<UnderWay>* stops = nullptr,
                                         std::vector<NodeRoute::TieKey>* keys = nullptr);
float Earned(NodeRoute::Plan const& plan, float minutes);
std::uint32_t FirstNode(NodeRoute::Plan const& plan);

// The tie's keys in their order, each against a richer node within the margin: work at hand (the wolves 100 yd off,
// the boars 400 yd), the yellow hand-in (the clerk 400 yd off against the boars at 300 yd: before the shorter walk),
// the shorter walk (the wolves 300 yd off, the boars 400 yd); beyond the margin the larger figure wins, and so it does
// at margin 0. Questing-3 QT37 (QT.25): the stop under way is before the shorter walk and the larger figure (the wolves
// 400 yd off, the boars 300 yd), before a yellow hand-in (the boars under way against the richer clerk), after work at
// hand; beyond the margin and at margin 0 it holds nothing, nor does a stop the bot's memory closed (dry or shut) or
// another word at its node
void TieKeys()
{
    struct Case
    {
        char const* what;
        float near2;
        float far3;
        bool handIn;
        float ratio;
        float margin;
        std::uint32_t first;
        NodeRoute::TieWord word;
        UnderWay underWay{};
        bool dry{false};
        bool shut{false};
        bool begun{false};           // questing-4 QU39: node 3's quest has credits
        std::uint32_t serviceAt{0};  // questing-4 QU50 (QU.38): the node a wanted need's service stands beside; 0: none
        bool field3{false};          // planner PN3: the service stands 20 yd from node 3, which stays a field
        std::uint32_t ownAt{0};      // planner-7 PX9: the node in OWN_AREA, the other in OTHER_AREA; 0: no areas
        std::uint32_t botArea{OWN_AREA};
    };
    float const within = 1.1f;
    UnderWay const toWolves{QuestOrderWord::Field, 2};
    UnderWay const toBoars{QuestOrderWord::Field, 3};
    std::vector<std::uint32_t> const wolvesClosed{2};
    float const beyond = 1.0f / (1.0f - NodeRoute::TIE_MARGIN) + 0.1f;
    for (Case const& c : {
             Case{"work at hand", 100.0f, 400.0f, false, within, NodeRoute::TIE_MARGIN, 2, NodeRoute::TieWord::AtHand},
             Case{"a yellow hand-in", 400.0f, 300.0f, true, within, NodeRoute::TIE_MARGIN, 2,
                  NodeRoute::TieWord::Yellow},
             Case{"the shorter walk", 300.0f, 400.0f, false, within, NodeRoute::TIE_MARGIN, 2,
                  NodeRoute::TieWord::Walk},
             Case{"beyond the margin", 100.0f, 400.0f, false, beyond, NodeRoute::TIE_MARGIN, 3,
                  NodeRoute::TieWord::None},
             Case{"margin 0", 100.0f, 400.0f, false, within, 0.0f, 3, NodeRoute::TieWord::None},
             Case{"under way before the shorter walk", 400.0f, 300.0f, false, within, NodeRoute::TIE_MARGIN, 2,
                  NodeRoute::TieWord::UnderWay, toWolves},
             Case{"a begun quest before a yellow hand-in",
                  400.0f,
                  300.0f,
                  true,
                  1.0f / within,
                  NodeRoute::TIE_MARGIN,
                  3,
                  NodeRoute::TieWord::Begun,
                  {},
                  false,
                  false,
                  true},
             Case{"under way before a begun quest", 400.0f, 300.0f, false, within, NodeRoute::TIE_MARGIN, 2,
                  NodeRoute::TieWord::UnderWay, toWolves, false, false, true},
             Case{"under way before a yellow hand-in", 400.0f, 300.0f, true, 1.0f / within, NodeRoute::TIE_MARGIN, 3,
                  NodeRoute::TieWord::UnderWay, toBoars},
             Case{"work at hand before the stop under way", 100.0f, 400.0f, false, within, NodeRoute::TIE_MARGIN, 2,
                  NodeRoute::TieWord::AtHand, toBoars},
             Case{"under way beyond the margin", 400.0f, 300.0f, false, beyond, NodeRoute::TIE_MARGIN, 3,
                  NodeRoute::TieWord::None, toWolves},
             Case{"under way at margin 0", 400.0f, 300.0f, false, within, 0.0f, 3, NodeRoute::TieWord::None, toWolves},
             Case{"under way to a dry node", 400.0f, 300.0f, false, within, NodeRoute::TIE_MARGIN, 3,
                  NodeRoute::TieWord::None, toWolves, true},
             Case{"under way to a shut node", 400.0f, 300.0f, false, within, NodeRoute::TIE_MARGIN, 3,
                  NodeRoute::TieWord::None, toWolves, false, true},
             Case{"under way to a hand-in at the field's node",
                  400.0f,
                  300.0f,
                  false,
                  within,
                  NodeRoute::TIE_MARGIN,
                  3,
                  NodeRoute::TieWord::None,
                  {QuestOrderWord::HandIn, 2}},
             // Questing-4 QU50 (QU.38): a service beside the stop puts it after work at hand, the stop under way and a
             // begun quest, and before a yellow hand-in and the shorter walk; only within the margin. Planner PN3: only
             // a visit stop has the key
             Case{"a service beside the stop before a yellow hand-in",
                  400.0f,
                  300.0f,
                  true,
                  1.0f / within,
                  NodeRoute::TIE_MARGIN,
                  3,
                  NodeRoute::TieWord::Need,
                  {},
                  false,
                  false,
                  false,
                  3},
             Case{"a service beside the stop before the shorter walk",
                  300.0f,
                  400.0f,
                  false,
                  1.0f / within,
                  NodeRoute::TIE_MARGIN,
                  3,
                  NodeRoute::TieWord::Need,
                  {},
                  false,
                  false,
                  false,
                  3},
             Case{"a begun quest before a service",
                  400.0f,
                  300.0f,
                  true,
                  1.0f / within,
                  NodeRoute::TIE_MARGIN,
                  3,
                  NodeRoute::TieWord::Begun,
                  {},
                  false,
                  false,
                  true,
                  2},
             Case{"a service beside a stop 21 % worse",
                  400.0f,
                  300.0f,
                  false,
                  0.79f,
                  NodeRoute::TIE_MARGIN,
                  2,
                  NodeRoute::TieWord::None,
                  {},
                  false,
                  false,
                  false,
                  3},
             Case{"a service beside a field stop gets no key",
                  300.0f,
                  400.0f,
                  false,
                  within,
                  NodeRoute::TIE_MARGIN,
                  2,
                  NodeRoute::TieWord::Walk,
                  {},
                  false,
                  false,
                  false,
                  3,
                  true},
             // Planner-7 PX9 (PX.4): mutant, the figure after the needed service in TieBefore: the second is red
             Case{.what = "own area before a yellow hand-in",
                  .near2 = 400.0f,
                  .far3 = 300.0f,
                  .handIn = true,
                  .ratio = 1.0f / within,
                  .margin = NodeRoute::TIE_MARGIN,
                  .first = 3,
                  .word = NodeRoute::TieWord::OwnArea,
                  .ownAt = 3},
             Case{.what = "own area before a service",
                  .near2 = 400.0f,
                  .far3 = 300.0f,
                  .handIn = true,
                  .ratio = 1.0f / within,
                  .margin = NodeRoute::TIE_MARGIN,
                  .first = 3,
                  .word = NodeRoute::TieWord::OwnArea,
                  .serviceAt = 2,
                  .ownAt = 3},
             Case{.what = "a begun quest before the own area",
                  .near2 = 400.0f,
                  .far3 = 300.0f,
                  .handIn = true,
                  .ratio = 1.0f / within,
                  .margin = NodeRoute::TIE_MARGIN,
                  .first = 3,
                  .word = NodeRoute::TieWord::Begun,
                  .begun = true,
                  .ownAt = 2},
             Case{.what = "own area 21 % worse",
                  .near2 = 400.0f,
                  .far3 = 300.0f,
                  .handIn = true,
                  .ratio = 0.79f,
                  .margin = NodeRoute::TIE_MARGIN,
                  .first = 2,
                  .word = NodeRoute::TieWord::None,
                  .ownAt = 3},
             Case{.what = "a bot whose area is not known gets no key",
                  .near2 = 400.0f,
                  .far3 = 300.0f,
                  .handIn = true,
                  .ratio = 1.0f / within,
                  .margin = NodeRoute::TIE_MARGIN,
                  .first = 2,
                  .word = NodeRoute::TieWord::None,
                  .ownAt = 3,
                  .botArea = 0},
         })
    {
        Fixed f;
        TieWorld(f, c.near2, c.far3, c.handIn, c.ratio, false, c.serviceAt == 3 && !c.field3);
        if (c.begun)  // its count stays the one the ratio set: the tie reads only that it has credits
        {
            f.needs[1].workPerCredit = 1.0f / 8.0f;
            f.needs[1].workLeft = 0.5f;
        }
        f.ask.tieMargin = c.margin;
        f.ask.underWay = c.underWay;
        std::vector<WorldTravel::WantedService> services;
        if (c.serviceAt)
        {
            Place const at = f.p.PlaceOf(c.serviceAt);
            services.push_back(
                {WorldTravel::ErrandKind::Sell, {at.map, at.x + (c.field3 ? 20.0f : 10.0f), at.y, at.z}});
            f.ask.services = services;
        }
        NodeZones const areas =
            AreasOf(f, {{2, c.ownAt == 2 ? OWN_AREA : OTHER_AREA}, {3, c.ownAt == 3 ? OWN_AREA : OTHER_AREA}});
        if (c.ownAt)
        {
            f.ask.area = c.botArea;
            f.ask.areas = &areas;
        }
        std::string const what = std::string("route: the tie, ") + c.what + ": ";
        Check(Near(ValueAt(f, 3), c.ratio * ValueAt(f, 2)),
              what + "node 3 is worth " + std::to_string(c.ratio) + " x node 2 per minute (" +
                  std::to_string(ValueAt(f, 3)) + " and " + std::to_string(ValueAt(f, 2)) + ")");
        // Questing-3 QT37: the bot's memory closes node 2 after its value is read
        if (c.dry)
            f.ask.dryNodes = wolvesClosed;
        if (c.shut)
            f.ask.shutNodes = wolvesClosed;
        NodeRoute::Meter meter;
        std::vector<NodeRoute::ListedChoice> listed;
        meter.choices = &listed;
        f.ask.meter = &meter;
        NodeRoute::Plan const plan = RouteOf(f);
        Check(!plan.stops.empty() && plan.stops.front().order.node == c.first && plan.tie == c.word &&
                  meter.tied[static_cast<std::size_t>(c.word)] == 1 && !listed.empty() &&
                  listed.front().node == c.first && listed.front().taken,
              what + "the first stop is node " + std::to_string(c.first) + ", listed first, " +
                  NodeRoute::TIE_WORDS[static_cast<std::size_t>(c.word)] + ": " + TieText(plan));
        // Planner-8 PQ7: the plan says whether its first stop is work in the bot's own area
        Check(plan.ownArea == (c.ownAt && c.botArea && c.first == c.ownAt), what + "ownArea of the first stop");
    }

    // The whole routes: node 3's route has earned more when node 2's ends, within the margin; work at hand takes node
    // 2's, which the larger figure would not
    Fixed f;
    TieWorld(f, 100.0f, 400.0f, false, 1.2f, true);
    std::vector<NodeRoute::Plan> const routes = WholeRoutes(f.world, f.index, f.needs, f.ask);
    bool const closeCall =
        routes.size() == 2 && routes[0].stops.size() == 1 && routes[1].stops.size() == 1 &&
        routes[0].stops[0].order.node == 2 && routes[0].minutes < routes[1].minutes &&
        Earned(routes[1], routes[0].minutes) > Earned(routes[0], routes[0].minutes) &&
        Earned(routes[0], routes[0].minutes) >= (1.0f - NodeRoute::TIE_MARGIN) * Earned(routes[1], routes[0].minutes);
    Check(closeCall, "route: the tie's whole routes: node 3's has earned more at the common time, within the margin");
    NodeRoute::Meter meter;
    NodeRoute::ComparedRoutes compared;
    meter.compared = &compared;
    f.ask.meter = &meter;
    NodeRoute::Plan const plan = RouteOf(f);
    Check(!plan.stops.empty() && plan.stops.front().order.node == 2 && plan.tie == NodeRoute::TieWord::AtHand &&
              meter.tied[static_cast<std::size_t>(NodeRoute::TieWord::AtHand)] == 1 && compared.routes.size() == 2 &&
              compared.routes[0].taken,
          "route: of the whole routes within the margin work at hand is taken before the one that earned more: " +
              TieText(plan));
    f.ask.tieMargin = 0.0f;
    f.ask.meter = nullptr;
    NodeRoute::Plan const larger = RouteOf(f);
    Check(!larger.stops.empty() && larger.stops.front().order.node == 3 && larger.tie == NodeRoute::TieWord::None,
          "route: at margin 0 the whole route that earned more is taken: " + TieText(larger));

    // Questing-3 QT37: the whole routes' comparison keeps the stop under way too, where it is the longer walk and the
    // smaller figure: the wolves 400 yd off, the boars 300 yd and richer
    Fixed far;
    TieWorld(far, 400.0f, 300.0f, false, within, true);
    NodeRoute::Plan const plain = RouteOf(far);
    far.ask.underWay = toWolves;
    NodeRoute::Meter farMeter;
    NodeRoute::ComparedRoutes farCompared;
    farMeter.compared = &farCompared;
    far.ask.meter = &farMeter;
    NodeRoute::Plan const keptOn = RouteOf(far);
    Check(!plain.stops.empty() && plain.stops.front().order.node == 3 && !keptOn.stops.empty() &&
              keptOn.stops.front().order.node == 2 && keptOn.tie == NodeRoute::TieWord::UnderWay &&
              farCompared.routes.size() == 2,
          "route: of the whole routes within the margin the one begun at the stop under way is taken, the longer walk "
          "and the smaller figure (mutant: no key in TieBefore): " +
              TieText(plain) + " / " + TieText(keptOn));
}

// Planner-7 PX9 (PX.4): the two plans with which a new character left the start valley (area 9) with its class letter,
// by the walks in seconds and the values the replay of quest-objectives/letter printed (2026-12-24). Mutant of both:
// the figure after the needed service in TieBefore leaves the second red
void OwnAreaPlans()
{
    struct Visit
    {
        std::uint32_t node;
        std::uint32_t quest;
        NeedKind kind;
        float walkSeconds;
        float value;
        std::uint32_t area;
    };
    auto const plant = [](Fixed& f, std::vector<Visit> const& visits, bool field)
    {
        std::vector<QuestRecord> quests;
        f.p.Node(1, 0.0f, 0.0f);
        for (Visit const& visit : visits)  // the other area lies the other way
        {
            f.p.Node(visit.node, visit.walkSeconds * RUN_SPEED * (visit.area == OWN_AREA ? 1.0f : -1.0f), 0.0f);
            f.p.Link(1, visit.node);
            f.p.Spawn(visit.node, FieldKind::Creature, visit.quest);  // the NPC's entry: its quest's id
            quests.push_back(MakeQuest(visit.quest, 100, {}));
            f.needs.push_back(VisitNeed(visit.quest, visit.kind, visit.quest, 10.0f));
        }
        if (field)
        {
            f.p.Node(9, 700.0f, 0.0f);
            for (Visit const& visit : visits)
                f.p.Link(visit.node, 9);
            f.p.Spawns(9, BOAR, 8);
            quests.push_back(MakeQuest(102, 100, {}));
            f.needs.push_back(KillNeed(102, BOAR, 8, 10.0f));
        }
        PlantFixed(f, "the own area's plans");
        std::sort(quests.begin(), quests.end(),
                  [](QuestRecord const& a, QuestRecord const& b) { return a.id < b.id; });  // as the index finds them
        f.index = FixedIndex(quests);
        for (Visit const& visit : visits)
            PlaceVisit(f, visit.quest, visit.kind, visit.quest, f.p.PlaceOf(visit.node));
        f.ask = RouteAsk(f.p.PlaceOf(1));
        for (std::size_t i = 0; i < visits.size(); ++i)
            f.needs[i].worthPerCredit *= visits[i].value / ValueAt(f, visits[i].node);
        if (field)
            f.needs.back().worthPerCredit *= 0.5f / ValueAt(f, 9);
        f.ask.area = OWN_AREA;
    };

    // The take of quest 2158 is the nearest stop; the two hand-ins in the valley earn more within the margin, and every
    // route goes on to all of them. The walk decided
    {
        Fixed f;
        plant(f,
              {{2, 2158, NeedKind::Take, 23.69f, 0.547f, OWN_AREA},
               {3, 3102, NeedKind::HandIn, 25.24f, 0.806f, OWN_AREA},
               {4, 3903, NeedKind::HandIn, 32.52f, 0.786f, OWN_AREA}},
              true);
        NodeRoute::Plan const before = RouteOf(f);
        NodeZones const areas = AreasOf(f, {{2, OWN_AREA}, {3, OWN_AREA}, {4, OWN_AREA}, {9, OTHER_AREA}});
        f.ask.areas = &areas;
        NodeRoute::Plan const plan = RouteOf(f);
        Check(FirstNode(before) == 2 && before.tie == NodeRoute::TieWord::Walk,
              "route: without areas the take is first, the shorter walk: " + TieText(before));
        Check(FirstNode(plan) == 3, "route: a hand-in in the own area is before a nearer take there: " + TieText(plan));

        // planner-9 PR7: in a mine the map answers another area than the nodes' votes; the start node's counts
        f.ask.area = MINE_AREA;
        GoalRoute::SetOwnArea(f.ask, f.world.graph);
        NodeRoute::Plan const mine = RouteOf(f);
        Check(f.ask.area == OWN_AREA && FirstNode(mine) == 3,
              "route: at a mine's node the work there is in the own area: " + TieText(mine));
        NodeRoute::Ask next = RouteAsk(f.p.PlaceOf(9));
        next.areas = &areas;
        next.area = MINE_AREA;
        GoalRoute::SetOwnArea(next, f.world.graph);
        Check(next.area == OTHER_AREA, "route: a bot in the next area has that node's area as its own");
    }
    // With 2158 taken its hand-in and a wanted service stand outside the valley at three nodes, enough to fill the
    // first stops compared (FIRST_STOPS); the valley's hand-ins earn more. The needed service decided
    {
        Fixed f;
        plant(f,
              {{2, 3102, NeedKind::HandIn, 49.92f, 0.743f, OWN_AREA},
               {3, 3903, NeedKind::HandIn, 57.29f, 0.727f, OWN_AREA},
               {4, 2158, NeedKind::HandIn, 70.88f, 0.674f, OTHER_AREA},
               {5, 60, NeedKind::HandIn, 73.02f, 0.660f, OTHER_AREA},
               {6, 61, NeedKind::HandIn, 73.21f, 0.658f, OTHER_AREA}},
              false);
        std::vector<WorldTravel::WantedService> const services{
            {WorldTravel::ErrandKind::Sell, {MAP_A, -72.0f * RUN_SPEED, 0.0f, 0.0f}}};
        f.ask.services = services;
        f.ask.maxStops = 1;
        NodeRoute::Plan const before = RouteOf(f);
        NodeZones const areas =
            AreasOf(f, {{2, OWN_AREA}, {3, OWN_AREA}, {4, OTHER_AREA}, {5, OTHER_AREA}, {6, OTHER_AREA}});
        f.ask.areas = &areas;
        NodeRoute::Plan const plan = RouteOf(f);
        Check(FirstNode(before) >= 4, "route: without areas a stop at a wanted service is first: " + TieText(before));
        Check(FirstNode(plan) == 2,
              "route: a hand-in in the own area is before one at a wanted service outside it: " + TieText(plan));
    }
}

// Groups-guilds WS17b (WS.48): the group's held stop is the first stop while a choice lists its node, with no tie:
// before work at hand (the wolves 100 yd off), before the larger figure beyond the margin, whatever word is held, and
// of the whole routes too. A node no choice lists (the start without work, a dry node) holds nothing: the route of
// before
void HeldFirst()
{
    struct Case
    {
        char const* what;
        float near2;
        float far3;
        float ratio;
        bool whole;
        UnderWay held;
        std::uint32_t first;  // 0: the route without the held stop
        bool dry;
    };
    float const within = 1.1f;
    float const beyond = 1.0f / (1.0f - NodeRoute::TIE_MARGIN) + 0.1f;
    std::vector<std::uint32_t> const wolvesDry{2};
    for (Case const& c : {
             Case{"before work at hand", 100.0f, 400.0f, within, false, {QuestOrderWord::Field, 3}, 3, false},
             Case{"before the larger figure", 400.0f, 300.0f, beyond, false, {QuestOrderWord::Field, 2}, 2, false},
             Case{"a hand-in held at a field node",
                  100.0f,
                  400.0f,
                  within,
                  false,
                  {QuestOrderWord::HandIn, 3},
                  3,
                  false},
             Case{"of the whole routes", 100.0f, 400.0f, 1.2f, true, {QuestOrderWord::Field, 3}, 3, false},
             Case{"at the start without work", 100.0f, 400.0f, within, false, {QuestOrderWord::Field, 1}, 0, false},
             Case{"at a dry node", 400.0f, 300.0f, beyond, false, {QuestOrderWord::Field, 2}, 0, true},
         })
    {
        Fixed f;
        TieWorld(f, c.near2, c.far3, false, c.ratio, c.whole);
        if (c.dry)
            f.ask.dryNodes = wolvesDry;
        NodeRoute::Plan const plain = RouteOf(f);
        f.ask.held = c.held;
        NodeRoute::Meter meter;
        std::vector<NodeRoute::ListedChoice> listed;
        meter.choices = &listed;
        f.ask.meter = &meter;
        NodeRoute::Plan const plan = RouteOf(f);
        std::string const what = std::string("route: the held stop, ") + c.what + ": ";
        if (c.first)
            Check(!plan.stops.empty() && plan.stops.front().order.node == c.first &&
                      plan.tie == NodeRoute::TieWord::None &&
                      std::any_of(listed.begin(), listed.end(), [&c](NodeRoute::ListedChoice const& choice)
                                  { return choice.node == c.first && choice.taken; }),
                  what + "the first stop is node " + std::to_string(c.first) +
                      " (mutant: HeldChoice after AtHand): " + TieText(plain) + " / " + TieText(plan));
        else
            Check(RouteText(plan) == RouteText(plain) && plan.tie == plain.tie,
                  what + "the route of before: " + TieText(plain) + " / " + TieText(plan));
    }
}

// Questing-4 QU50 (QU.38): of two equal hand-ins, the clerk 300 yd west and the ender 350 yd east, the shorter walk
// is the first stop; with a vendor beside the ender's node that one is, by the word of the need
void ServiceHandIns()
{
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, -300.0f, 0.0f);
    f.p.Node(3, 350.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(1, 3);
    f.p.Spawn(2, FieldKind::Creature, CLERK);
    f.p.Spawn(3, FieldKind::Creature, ENDER);
    PlantFixed(f, "two hand-ins");
    f.index = FixedIndex({MakeQuest(103, 100, {}), MakeQuest(104, 100, {})});
    f.needs = {VisitNeed(103, NeedKind::HandIn, CLERK, 10.0f), VisitNeed(104, NeedKind::HandIn, ENDER, 10.0f)};
    PlaceVisit(f, 103, NeedKind::HandIn, CLERK, f.p.PlaceOf(2));
    PlaceVisit(f, 104, NeedKind::HandIn, ENDER, f.p.PlaceOf(3));
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.ask.firstStops = 1;
    f.ask.tieMargin = NodeRoute::TIE_MARGIN;
    Check(ValueAt(f, 3) < ValueAt(f, 2) && ValueAt(f, 3) >= (1.0f - NodeRoute::TIE_MARGIN) * ValueAt(f, 2),
          "route: two hand-ins: the ender's is worth less per minute, within the tie's margin");
    NodeRoute::Plan const plain = RouteOf(f);
    Check(!plain.stops.empty() && plain.stops.front().order.node == 2,
          "route: of two equal hand-ins without a service the shorter walk is the first stop: " + TieText(plain));
    Place const at = f.p.PlaceOf(3);
    std::vector<WorldTravel::WantedService> const services{
        {WorldTravel::ErrandKind::Sell, {at.map, at.x + 10.0f, at.y, at.z}, 11},
        {WorldTravel::ErrandKind::Repair, {at.map, at.x + 5.0f, at.y, at.z}, 12}};
    f.ask.services = services;
    NodeRoute::Meter meter;
    f.ask.meter = &meter;
    NodeRoute::Plan const served = RouteOf(f);
    Check(!served.stops.empty() && served.stops.front().order.node == 3 && served.tie == NodeRoute::TieWord::Need &&
              meter.tied[static_cast<std::size_t>(NodeRoute::TieWord::Need)] == 1,
          "route: of two equal hand-ins the one beside a vendor is the first stop, by the need: " + TieText(served));
    Check(!plain.tieService && served.tieService && served.tieService->Entry == 12 &&
              served.tieService->Kind == WorldTravel::ErrandKind::Repair &&
              std::abs(served.tieServiceYards - 5.0f) < 0.1f,
          "route: a tie by the need keeps the nearest of the two services and its yards, a tie by the walk none");
}

// A failed search gives an empty plan, and so does none
void FailedSearch()
{
    Fixed f;
    WolvesAndBoars(f, true);
    NodeRoute::Search const failing = [](Place const&, float, std::span<std::uint32_t const>)
    {
        TravelRoute::NodeCosts costs;
        costs.failure = TravelRoute::Failure::GraphNotReady;
        return costs;
    };
    NodeRoute::Plan const plan = NodeRoute::Build(f.world.graph, *f.world.targets, f.index, f.needs, f.ask, failing);
    Check(plan.stops.empty() && plan.unreached.empty() && plan.searches == 1 &&
              plan.failure == TravelRoute::Failure::GraphNotReady,
          "route: a failed search gives an empty plan");
    Check(NodeRoute::Build(f.world.graph, *f.world.targets, f.index, f.needs, f.ask, NodeRoute::Search{}).stops.empty(),
          "route: no search function, an empty plan");
    // QS24b review, finding 1 (QS24c): the second search fails. The first stop, which its own search priced, stays.
    // One route with a search per step, so the second search is the second step's
    NodeRoute::Ask stepwise = f.ask;
    stepwise.firstStops = 1;
    stepwise.rememberSearches = false;
    Counted counted{&f.world.graph};
    NodeRoute::Search const inner = counted.Search();
    std::uint32_t calls = 0;
    NodeRoute::Search const laterFails =
        [&inner, &calls](Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
    {
        if (++calls == 2)
        {
            TravelRoute::NodeCosts costs;
            costs.failure = TravelRoute::Failure::NoStartNode;
            return costs;
        }
        return inner(from, boundSeconds, wanted);
    };
    NodeRoute::Plan const later =
        NodeRoute::Build(f.world.graph, *f.world.targets, f.index, f.needs, stepwise, laterFails);
    Check(later.stops.size() == 1 && later.stops[0].order.node == 1 && Expects(later.stops[0].order, 90, 0) &&
              Near(later.worth, 1000.0) && later.searches == 2 && calls == 2 &&
              later.failure == TravelRoute::Failure::NoStartNode && later.unreached.empty(),
          "route: a search failing at the second step ends the route with the first stop: " + RouteText(later));
    // Two routes (QT28): the wolves' reads the bot's search again and is cut short at the NPC's by the failed one,
    // which the route begun at the NPC's then reads; the taken route names the failure
    calls = 0;
    NodeRoute::Plan const both = NodeRoute::Build(f.world.graph, *f.world.targets, f.index, f.needs, f.ask, laterFails);
    Check(both.stops.size() == 2 && both.stops[0].order.node == 1 && both.stops[1].order.node == 2 && calls == 2 &&
              both.searches == 2 && both.remembered == 2 && both.failure == TravelRoute::Failure::NoStartNode,
          "route: a failed search is asked once, ends each route that reaches its place and is named: " +
              RouteText(both));
}

// QS24c: a test order at a point goes to the node nearest it that holds an open need of the log, within the reach.
// The wolves (in the log) stand at node 1 (50, 50); the boars at node 3 are no need. None beyond the reach, at a node
// that holds nothing needed, on another map or once the need is done
void TestOrderNode()
{
    Fixed f;
    WolvesAndBoars(f, true);
    constexpr float REACH = 100.0f;
    auto const nearest = [&f](std::vector<Need> const& needs, std::uint32_t map, float x, float y)
    { return NodeRoute::NearestNeedNode(*f.world.targets, f.world.graph, needs, map, x, y, REACH); };
    std::optional<NodeRoute::NodePoint> const wolves = nearest(f.needs, MAP_A, Mid(0) + 10.0f, Mid(0) + 10.0f);
    Check(wolves && wolves->node == 1 && Near(wolves->x, Mid(0)) && Near(wolves->y, Mid(0)) && Near(wolves->z, 0.0),
          "test order: the node of the wolves near the point, at its point and height");
    std::vector<Need> done = f.needs;
    for (Need& need : done)
        need.left = need.quest == 90 ? 0 : need.left;
    Check(!nearest(f.needs, MAP_A, Mid(7) - 10.0f, Mid(0)) && !nearest(f.needs, MAP_A, Mid(0), Mid(0) + 110.0f) &&
              !nearest(f.needs, MAP_B, Mid(0) + 10.0f, Mid(0) + 10.0f) &&
              !nearest(done, MAP_A, Mid(0) + 10.0f, Mid(0) + 10.0f),
          "test order: no node for the boars no need asks, beyond the reach, on another map or with the need done");
}

// Questing-3 QT28 (PLAN 3.6 point 3): a field stop is priced by the time until its last credit, the work's seconds or
// the wait for the respawns it counts on, at least the floor and at most the stay, which still bounds the order.
// Node 1: two spawns that respawn in 120 s; node 2: two that respawn in 280 s. A kill takes 30 s
void PricedByWork()
{
    constexpr std::uint32_t QUICK = 640;
    constexpr std::uint32_t SLOW = 641;
    Planting p = Line(2);
    p.Spawns(1, QUICK, 2, 120);
    p.Spawns(2, SLOW, 2, 280);
    World world;
    Check(Plant(p, world).empty(), "priced: the graph plants");
    auto const offer = [&world](std::uint32_t node, std::uint32_t entry, std::uint32_t left, float stay = STAY)
    {
        std::vector<Need> const needs = {KillNeed(87, entry, left, 10.0f)};
        return NodeRoute::OfferAlone(*world.targets, needs, node, stay);
    };
    NodeRoute::Offer const standing = offer(1, QUICK, 2);
    Check(Near(CreditsOf(standing, 0), 2.0) && Near(standing.seconds, 60.0) && Near(standing.pricedMinutes, 1.0) &&
              Near(standing.minutes, 5.0),
          "priced: two kills of two that stand: their work, a minute; the stay stays the order's bound: " +
              OfferText(standing));
    NodeRoute::Offer const waiting = offer(1, QUICK, 4);
    Check(Near(CreditsOf(waiting, 0), 4.0) && Near(waiting.seconds, 120.0) && Near(waiting.pricedMinutes, 3.0) &&
              Near(waiting.minutes, 5.0),
          "priced: four kills of two that stand: the first kill's respawn (120 s), then a kill each: 3 minutes, not "
          "the work's 2 (mutant: the work's seconds alone): " +
              OfferText(waiting));
    NodeRoute::Offer const most = offer(1, QUICK, 7);
    Check(Near(CreditsOf(most, 0), 7.0) && Near(most.pricedMinutes, 5.0),
          "priced: all seven the stay gives: three waves of 120 s and a kill, 390 s, over the stay: the stay, 5 "
          "minutes: " +
              OfferText(most));
    NodeRoute::Offer const capped = offer(2, SLOW, 4);
    Check(Near(CreditsOf(capped, 0), 4.0) && capped.pricedMinutes == capped.minutes && Near(capped.minutes, 5.0),
          "priced: a wait beyond the stay (280 s and two kills) is priced at the stay, never over the bound");
    NodeRoute::Offer const brief = offer(1, QUICK, 2, 0.2f);
    Check(brief.worth > 0.0f && brief.pricedMinutes == 0.2f && brief.minutes == 0.2f,
          "priced: a stay under the floor (12 s) bounds its own price");
    NodeRoute::Offer const part = offer(1, QUICK, 2, 0.4f);
    Check(part.worth > 0.0f && Near(part.pricedMinutes, 0.4) && part.pricedMinutes >= Route::STAY_FLOOR_MINUTES,
          "priced: a stay its work fills is priced whole");

    // Planner-4 PW7: seven kills at one spawn that respawns in 300 s wait six respawns and kill the last one (6 * 300 +
    // 30 = 1830 s, not 300 + 6 * 30 = 480 s); a node of four such spawns takes 300 + 3 * 30 = 390 s and is preferred
    constexpr std::uint32_t LONE = 642;
    constexpr std::uint32_t PACK = 643;
    Planting q = Line(2);
    q.Spawns(1, LONE, 1, 300);
    q.Spawns(2, PACK, 4, 300);
    World lone;
    Check(Plant(q, lone).empty(), "priced waves: the graph plants");
    auto const wave = [&lone](std::uint32_t node, std::uint32_t entry)
    {
        std::vector<Need> const needs = {KillNeed(87, entry, 7, 10.0f)};
        return NodeRoute::OfferAlone(*lone.targets, needs, node, 60.0f);
    };
    NodeRoute::Offer const one = wave(1, LONE);
    NodeRoute::Offer const four = wave(2, PACK);
    Check(Near(CreditsOf(one, 0), 7.0) && Near(one.pricedMinutes, 30.5) && Near(CreditsOf(four, 0), 7.0) &&
              Near(four.pricedMinutes, 6.5) && four.worth / four.pricedMinutes > one.worth / one.pricedMinutes,
          "priced waves: seven kills at one spawn cost six respawns and a kill (30.5 minutes, mutant: respawn and six "
          "kills, 8), at four spawns 6.5 minutes, the node with more spawns is worth more a minute (mutant: the old "
          "expression): " +
              OfferText(one) + " / " + OfferText(four));
    // Two members share the kills: the last wave takes the half seconds too, 300 + 3 * 15 = 345 s
    std::vector<Need> shared = {KillNeed(87, PACK, 7, 10.0f)};
    shared[0].members = 3;
    shared[0].seconds /= 2.0f;
    NodeRoute::Offer const pair = NodeRoute::OfferAlone(*lone.targets, shared, 2, 60.0f);
    Check(Near(CreditsOf(pair, 0), 7.0) && Near(pair.pricedMinutes, 5.75),
          "priced waves: a kill two members share takes half the seconds in the last wave too: 5.75 minutes, not " +
              std::to_string(pair.pricedMinutes));
}

// Planner PN34 (PN.50): a look that sees its node empty stamps the order's need nodes in sight at the same moment, so
// the held node and its neighbours are of one age and the held one wins on its shorter walk. A neighbour seen empty a
// minute before the held node, and not stamped anew, has the older emptiness and wins: the traces' two-node swap.
// Node 1 is held, node 2 lies 10 yd off, node 3 9000 yd off (past any route); node 4 (20 yd) holds nothing needed
void SeenEmptyNeighbours()
{
    constexpr std::uint32_t PAIR_ENTRY = 644;
    constexpr std::uint32_t HELD_MS = 100000;
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 10.0f, 0.0f);
    f.p.Node(3, 9000.0f, 0.0f);
    f.p.Node(4, 20.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(2, 4);
    f.p.Link(4, 3);
    f.p.Spawns(1, PAIR_ENTRY, 2, 120);
    f.p.Spawns(2, PAIR_ENTRY, 2, 120);
    f.p.Spawns(3, PAIR_ENTRY, 2, 120);
    PlantFixed(f, "seen empty neighbours");
    f.needs = {KillNeed(92, PAIR_ENTRY, 2, 10.0f)};
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.ask.firstStops = 1;

    auto const all = [](float, float, float) { return true; };
    auto const sight = [&f](std::uint32_t map, float reach, auto const& visible)
    { return NodeRoute::NeedNodesInSight(*f.world.targets, f.world.graph, f.needs, map, 0.0f, 0.0f, reach, visible); };
    using Ids = std::vector<std::uint32_t>;
    Check(sight(MAP_A, 100.0f, all) == Ids{1, 2} && sight(MAP_A, 9500.0f, all) == Ids{1, 2, 3} &&
              sight(MAP_A, 100.0f, [](float x, float, float) { return x < 5.0f; }) == Ids{1} &&
              sight(MAP_B, 100.0f, all).empty(),
          "seen empty neighbours: the need's nodes on the map within the reach and in sight, nearest first (mutant: "
          "no line of sight)");

    auto const first = [&f](GoalApply::BotGoals const& goals)
    {
        NodeMemory const memory = GoalApply::RememberedNodes(goals, 0, HELD_MS, HELD_MS);
        NodeRoute::Ask ask = f.ask;
        ask.emptiedNodes = memory.emptied;
        NodeRoute::Plan const plan = RouteOf(f.world, f.index, f.needs, ask);
        return plan.stops.empty() ? 0u : plan.stops[0].order.node;
    };
    GoalApply::BotGoals heldOnly;
    GoalApply::NoteEmpty(heldOnly, 2, HELD_MS - 60000);
    GoalApply::NoteEmpty(heldOnly, 1, HELD_MS);
    GoalApply::BotGoals stamped = heldOnly;
    GoalApply::NoteSeenEmpty(stamped, 1, sight(MAP_A, 100.0f, all), HELD_MS);
    Check(first(heldOnly) == 2 && first(stamped) == 1,
          "seen empty neighbours: with the held node alone stamped the neighbour seen a minute before wins; stamped "
          "together the held one does (mutant: the held node alone)");
}

// Questing-3 QT28 (PLAN 3.6 point 4, QT.12): a node seen empty offers what has respawned when the bot arrives and is
// priced by the wait for its last credit; after the respawn time it is full again. Node 2: four spawns that respawn in
// 240 s (one a minute), 420 yd (a minute's walk) from the bot at node 1, where two kills are a minute's work
void SeenEmpty()
{
    constexpr std::uint32_t NEAR_ENTRY = 643;
    constexpr std::uint32_t FAR_ENTRY = 642;
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 420.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Spawns(1, NEAR_ENTRY, 2);
    f.p.Spawns(2, FAR_ENTRY, 4, 240);
    PlantFixed(f, "seen empty");
    auto const offer = [&f](std::uint32_t left, std::optional<float> emptiedFor)
    {
        std::vector<Need> const needs = {KillNeed(89, FAR_ENTRY, left, 10.0f)};
        return NodeRoute::OfferAlone(*f.world.targets, needs, 2, STAY, false, emptiedFor);
    };
    NodeRoute::Offer const full = offer(6, std::nullopt);
    NodeRoute::Offer const empty = offer(6, 0.0f);
    Check(Near(CreditsOf(full, 0), 6.0) && Near(full.pricedMinutes, 5.0) && Near(CreditsOf(empty, 0), 5.0) &&
              Near(empty.worth, 50.0) && Near(empty.pricedMinutes, 5.0),
          "seen empty: just emptied, the node gives the five that respawn in the stay, not the full node's six: " +
              OfferText(empty));
    Check(OfferText(offer(6, 240.0f)) == OfferText(full) && offer(6, 240.0f).pricedMinutes == full.pricedMinutes &&
              OfferText(offer(6, 1000.0f)) == OfferText(full) && offer(6, 1000.0f).pricedMinutes == full.pricedMinutes,
          "seen empty: after its respawn time the node is full again, offer and price");
    Check(Near(offer(2, std::nullopt).pricedMinutes, 1.0) && Near(CreditsOf(offer(2, 0.0f), 0), 2.0) &&
              Near(offer(2, 0.0f).pricedMinutes, 2.0) && Near(offer(2, 120.0f).pricedMinutes, 1.0),
          "seen empty: two kills are a minute's work at the full node, a wait of two minutes just emptied (mutant: "
          "waiting has no price), and their work again once two stand");

    f.needs = {KillNeed(88, NEAR_ENTRY, 2, 100.0f), KillNeed(89, FAR_ENTRY, 4, 10.0f)};
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.ask.firstStops = 1;
    NodeRoute::Plan const open = RouteOf(f);
    Check(open.stops.size() == 2 && open.stops[0].order.node == 1 && Near(open.stops[0].order.pricedMinutes, 1.0) &&
              open.stops[1].order.node == 2 && Near(open.stops[1].order.walkMinutes, 1.0) &&
              Near(open.stops[1].order.pricedMinutes, 2.0),
          "seen empty: nothing seen, the far node's four kills are two minutes' work: " + RouteText(open));

    std::vector<EmptiedNode> const justNow = {{2, 0.0f}};
    NodeRoute::Ask seen = f.ask;
    seen.emptiedNodes = justNow;
    NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(seen));
    std::vector<NodeRoute::Candidate> const candidates = Listed(f.world, f.needs, f.p.PlaceOf(1), offers);
    NodeRoute::Candidate const* const far = Find(candidates, 2);
    Check(far && Near(CreditsOf(*far->offer, 1), 4.0) && Near(far->offer->pricedMinutes, 3.0),
          "seen empty: from the bot the far node is reached a minute after it was seen empty: one stands, the wait "
          "for three more is three minutes");
    NodeRoute::Plan const waited = RouteOf(f.world, f.index, f.needs, seen);
    Check(waited.stops.size() == 2 && waited.stops[0].order.node == 1 && waited.stops[1].order.node == 2 &&
              waited.stops[1].order.expected[0].credits == 4 && Near(waited.stops[1].order.pricedMinutes, 2.0) &&
              Near(waited.stops[1].order.minutes, 5.0),
          "seen empty: after the minute at node 1 two stand on arrival and the stop is priced at two minutes: the "
          "offer is each search's own (mutant: the first search's offer kept as fresh): " +
              RouteText(waited));

    std::vector<EmptiedNode> const longAgo = {{2, 240.0f}};
    NodeRoute::Ask old = f.ask;
    old.emptiedNodes = longAgo;
    Check(RouteText(RouteOf(f.world, f.index, f.needs, old)) == RouteText(open),
          "seen empty: seen empty a respawn time ago, the route is that of the full node");
}

// Questing-4 QU23a (QU.37, PLAN 3.7 rule 5): a field's supply is shared with the other bots ordered to its node, the
// bot's share by bots per spawn of the kinds the stop needs there (NodeRoute::CrowdShare): 1 up to a quarter, 0.6 at a
// half, 0.5 at one, 0.17 at one and a half, 0.12 from two, linear between. The stay gets longer and the stop counts for
// less; no crowd, no change. A kill takes 30 s. QU23b round 3 (QU.47): the share is the bot's rate (QU40's credits per
// bot minute), so a kill in a crowd takes 30 s over the share, and the share binds where the bot's time bounds the stay
// too
void CrowdedField()
{
    constexpr std::uint32_t SLOW_FIELD = 644;     // eight spawns at node 2 that respawn in 1200 s
    constexpr std::uint32_t EVEN_FIELD = 645;     // eight spawns at nodes 2 and 3 of the two fields, 480 s
    constexpr std::uint32_t EMPTIED_FIELD = 646;  // four spawns at node 4 that respawn in 240 s
    constexpr float LONG_STAY = 180.0f;           // minutes, above every price of the table
    // Bots per spawn over eight spawns and the share the table gives
    std::vector<std::pair<std::uint32_t, float>> const table = {
        {0, 1.0f}, {2, 1.0f}, {3, 0.8f}, {4, 0.6f}, {8, 0.5f}, {10, 0.335f}, {12, 0.17f}, {16, 0.12f}, {24, 0.12f}};
    for (auto const& [bots, share] : table)
        Check(Near(NodeRoute::CrowdShare(bots, 8), share),
              "crowd: " + std::to_string(bots) + " bots at eight spawns give the share " + std::to_string(share) +
                  ", not " + std::to_string(NodeRoute::CrowdShare(bots, 8)));
    Check(NodeRoute::CrowdShare(5, 0) == 1.0f, "crowd: a stop with no spawns is shared with nobody");

    Planting p = Line(4);
    p.Spawns(2, SLOW_FIELD, 8, 1200);
    p.Spawns(4, EMPTIED_FIELD, 4, 240);
    World world;
    Check(Plant(p, world).empty(), "crowd: the graph plants");
    auto const offer = [&world](std::uint32_t node, std::uint32_t entry, std::uint32_t left, float stay,
                                std::uint32_t bots, std::optional<float> emptiedFor = std::nullopt)
    {
        std::vector<Need> const needs = {KillNeed(96, entry, left, 10.0f)};
        return NodeRoute::OfferAlone(*world.targets, needs, node, stay, false, emptiedFor, bots);
    };
    for (auto const& [bots, share] : table)
    {
        std::string const at = std::to_string(bots) + " bots at eight spawns: ";
        // The supply: ten kills in the stay alone (eight stand, two respawn), the bot's share of them in a crowd
        NodeRoute::Offer const counts = offer(2, SLOW_FIELD, 40, STAY, bots);
        Check(Near(CreditsOf(counts, 0), 10.0 * share) && Near(counts.worth, 100.0 * share) &&
                  Near(counts.pricedMinutes, STAY),
              "crowd: " + at + "the stop counts the share of its ten kills: " + OfferText(counts));
        // The price: eight kills are four minutes' work alone and take as long over the share in a crowd, where the
        // bot's share of the eight stands and it waits for the rest, which come back over the respawn time at its
        // share; the longer of the two (a three-hour stay shows the wait unbounded)
        NodeRoute::Offer const eight = offer(2, SLOW_FIELD, 8, LONG_STAY, bots);
        double const wait = share < 1.0f ? (8.0 - 8.0 * share) * 1200.0 / (8.0 * share) : 0.0;
        double const minutes = std::max(240.0 / share, wait) / 60.0;
        Check(Near(CreditsOf(eight, 0), 8.0) && Near(eight.pricedMinutes, minutes),
              "crowd: " + at + "eight kills are priced at " + std::to_string(minutes) +
                  " minutes: " + OfferText(eight) + " priced " + std::to_string(eight.pricedMinutes));
    }
    Check(
        OfferText(offer(2, SLOW_FIELD, 40, STAY, 2)) == OfferText(offer(2, SLOW_FIELD, 40, STAY, 0)) &&
            offer(2, SLOW_FIELD, 8, LONG_STAY, 2).pricedMinutes == offer(2, SLOW_FIELD, 8, LONG_STAY, 0).pricedMinutes,
        "crowd: up to a quarter bot per spawn the offer is that of an empty field");
    Check(
        offer(2, SLOW_FIELD, 8, LONG_STAY, 16).pricedMinutes > offer(2, SLOW_FIELD, 8, LONG_STAY, 12).pricedMinutes &&
            offer(2, SLOW_FIELD, 8, LONG_STAY, 12).pricedMinutes >
                offer(2, SLOW_FIELD, 8, LONG_STAY, 8).pricedMinutes &&
            offer(2, SLOW_FIELD, 8, LONG_STAY, 8).pricedMinutes > offer(2, SLOW_FIELD, 8, LONG_STAY, 4).pricedMinutes &&
            offer(2, SLOW_FIELD, 8, LONG_STAY, 4).pricedMinutes > offer(2, SLOW_FIELD, 8, LONG_STAY, 3).pricedMinutes,
        "crowd: from three bots at eight spawns the stay grows with the crowd");

    // A node seen empty: what respawns is shared too. Four bots at four spawns (one per spawn) take half of the five
    // that come back in the stay, and two kills wait four minutes, not two
    Check(Near(CreditsOf(offer(4, EMPTIED_FIELD, 6, STAY, 4, 0.0f), 0), 2.5) &&
              Near(CreditsOf(offer(4, EMPTIED_FIELD, 6, STAY, 0, 0.0f), 0), 5.0) &&
              Near(offer(4, EMPTIED_FIELD, 2, STAY, 4, 0.0f).pricedMinutes, 4.0) &&
              Near(offer(4, EMPTIED_FIELD, 2, STAY, 0, 0.0f).pricedMinutes, 2.0),
          "crowd: just emptied, one bot per spawn halves what respawns, and the wait for two kills is four minutes: " +
              OfferText(offer(4, EMPTIED_FIELD, 6, STAY, 4, 0.0f)));
    Check(Near(offer(4, EMPTIED_FIELD, 2, STAY, 4, 240.0f).pricedMinutes, 2.0),
          "crowd: a respawn time after it was emptied, the bot's share of the four (two) stands: two kills at half "
          "the rate, two minutes' work");

    // A need an earlier stop finished gives a later stop no room: two bots at the two spawns still needed are one per
    // spawn, however many spawns of the finished kind stand beside them
    {
        constexpr std::uint32_t DONE_FIELD = 647;
        constexpr std::uint32_t OPEN_FIELD = 648;
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, 200.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Spawns(2, DONE_FIELD, 12, 300);
        f.p.Spawns(2, OPEN_FIELD, 2, 300);
        PlantFixed(f, "crowd: a finished need");
        f.needs = {KillNeed(98, DONE_FIELD, 5, 10.0f), KillNeed(99, OPEN_FIELD, 2, 10.0f)};
        f.ask = RouteAsk(f.p.PlaceOf(1));
        std::vector<NodeCrowd> const crowd = {{2, 2}};
        f.ask.crowd = crowd;
        NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
        Listed(f.world, f.needs, f.p.PlaceOf(1), offers);
        f.needs[0].left = 0;
        offers.Changed(0);
        std::vector<NodeRoute::Candidate> const later =
            offers.Priced(f.needs, CostsAt(f.world.graph, f.p.PlaceOf(1), BOUND_SECONDS));
        NodeRoute::Candidate const* const field = Find(later, 2);
        NodeRoute::Offer const alone =
            NodeRoute::OfferAlone(*f.world.targets, f.needs, 2, STAY, false, std::nullopt, 2);
        Check(field && field->offer->spawns == 2 && alone.spawns == 2 &&
                  field->offer->pricedMinutes == alone.pricedMinutes,
              "crowd: a finished need's spawns do not count at a later stop: " +
                  (field ? std::to_string(field->offer->spawns) + " spawns, " +
                               std::to_string(field->offer->pricedMinutes) + " minutes"
                         : std::string("no offer")));
    }

    // Two equal untouched fields 300 yd either side of the bot: the empty one is the first stop. A listed offer is
    // the one OfferAlone gives with the same crowd
    for (std::uint32_t const crowded : {2u, 3u})
    {
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, -300.0f, 0.0f);
        f.p.Node(3, 300.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(1, 3);
        f.p.Spawns(2, EVEN_FIELD, 8, 480);
        f.p.Spawns(3, EVEN_FIELD, 8, 480);
        PlantFixed(f, "crowd: two fields");
        f.needs = {KillNeed(97, EVEN_FIELD, 8, 10.0f)};
        f.ask = RouteAsk(f.p.PlaceOf(1));
        std::uint32_t const empty = crowded == 2 ? 3u : 2u;
        NodeRoute::Plan const open = RouteOf(f);
        Check(!open.stops.empty() && open.stops[0].order.node == 2,
              "crowd: no crowd, of two equal fields the lower node id is the stop: " + RouteText(open));
        std::vector<NodeCrowd> const crowd = {{crowded, 8}};
        f.ask.crowd = crowd;
        NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
        std::vector<NodeRoute::Candidate> const candidates = Listed(f.world, f.needs, f.p.PlaceOf(1), offers);
        NodeRoute::Candidate const* const full = Find(candidates, crowded);
        Check(full &&
                  OfferText(*full->offer) == OfferText(NodeRoute::OfferAlone(*f.world.targets, f.needs, crowded, STAY,
                                                                             false, std::nullopt, 8)) &&
                  Near(CreditsOf(*full->offer, 0), 5.0) && Near(full->offer->pricedMinutes, 5.0),
              "crowd: the listed offer at the crowded field is OfferAlone's: of the 6.5 its share gives (half of the "
              "eight stand, 2.5 respawn) the bot kills five at half the rate, five minutes: " +
                  (full ? OfferText(*full->offer) : std::string("none")));
        NodeRoute::Plan const plan = RouteOf(f);
        Check(!plan.stops.empty() && plan.stops[0].order.node == empty,
              "crowd: eight bots at node " + std::to_string(crowded) + "'s eight spawns, node " +
                  std::to_string(empty) + " is the first stop: " + TieText(plan));
    }

    // Two bots per spawn: the crowded field 200 yd away loses to an equal empty one 300 yd the other way
    {
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, -200.0f, 0.0f);
        f.p.Node(3, 300.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(1, 3);
        f.p.Spawns(2, EVEN_FIELD, 8, 480);
        f.p.Spawns(3, EVEN_FIELD, 8, 480);
        PlantFixed(f, "crowd: a nearer full field");
        f.needs = {KillNeed(99, EVEN_FIELD, 8, 10.0f)};
        f.ask = RouteAsk(f.p.PlaceOf(1));
        NodeRoute::Plan const open = RouteOf(f);
        Check(!open.stops.empty() && open.stops[0].order.node == 2,
              "crowd: no crowd, the nearer field is the first stop: " + RouteText(open));
        std::vector<NodeCrowd> const crowd = {{2, 16}};
        f.ask.crowd = crowd;
        NodeRoute::Plan const plan = RouteOf(f);
        Check(!plan.stops.empty() && plan.stops[0].order.node == 3,
              "crowd: two bots per spawn 200 yd away, the free field 300 yd away is the first stop: " + TieText(plan));
    }

    // QU23b round 3 (QU.47), lab13's kobold field: eleven spawns that respawn in 180 s give a lone bot more than its
    // stay can kill (ten of 29), so the bot's time bounds the stop. Seven other bots there (0.64 per spawn) leave it
    // the share of its ten in the same five minutes, and an equal free field 300 yd the other way is the first stop
    {
        constexpr std::uint32_t FAST_FIELD = 647;  // eleven spawns at nodes 2 and 3, 180 s
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, -300.0f, 0.0f);
        f.p.Node(3, 300.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(1, 3);
        f.p.Spawns(2, FAST_FIELD, 11, 180);
        f.p.Spawns(3, FAST_FIELD, 11, 180);
        PlantFixed(f, "crowd: two fast fields");
        f.needs = {KillNeed(98, FAST_FIELD, 20, 10.0f)};
        f.ask = RouteAsk(f.p.PlaceOf(1));
        float const share = NodeRoute::CrowdShare(7, 11);
        NodeRoute::Offer const alone =
            NodeRoute::OfferAlone(*f.world.targets, f.needs, 2, STAY, false, std::nullopt, 0);
        NodeRoute::Offer const shared =
            NodeRoute::OfferAlone(*f.world.targets, f.needs, 2, STAY, false, std::nullopt, 7);
        Check(Near(CreditsOf(alone, 0), 10.0) && Near(CreditsOf(shared, 0), 10.0 * share) &&
                  Near(shared.pricedMinutes, STAY),
              "crowd: seven bots at eleven fast spawns leave the bot " + std::to_string(share) +
                  " of the ten kills its stay holds alone: " + OfferText(alone) + " / " + OfferText(shared));
        std::vector<NodeCrowd> const crowd = {{2, 7}};
        f.ask.crowd = crowd;
        NodeRoute::Plan const plan = RouteOf(f);
        Check(!plan.stops.empty() && plan.stops[0].order.node == 3,
              "crowd: seven bots at node 2's eleven fast spawns, the free node 3 is the first stop: " + TieText(plan));
    }

    // A begun quest's field (2 of 8 boars) at one bot per spawn still comes before an untouched one at equal walk
    // (the wolves): its six kills wait for the share that respawns and are priced as the untouched eight, and the
    // begun quest stands first in the tie. The control: untouched, the crowded field is the second stop
    for (std::uint16_t const done : {std::uint16_t{2}, std::uint16_t{0}})
    {
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, -300.0f, 0.0f);
        f.p.Node(3, 300.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(1, 3);
        f.p.Spawns(2, WOLF, 8, 480);
        f.p.Spawns(3, BOAR, 8, 480);
        PlantFixed(f, "crowd: a begun quest");
        f.ask = RouteAsk(f.p.PlaceOf(1));
        f.ask.pricing.level = 10;
        f.index = FixedIndex({PullQuest(PULL_BEGUN, BOAR), PullQuest(PULL_NEAR, WOLF)});
        std::vector<QuestSlot> const log = {{PULL_BEGUN, 0, {done, 0, 0, 0}}, {PULL_NEAR, 0, {}}};
        f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
        std::vector<NodeCrowd> const crowd = {{3, 8}};
        f.ask.crowd = crowd;
        NodeRoute::Plan const plan = RouteOf(f);
        std::uint32_t const first = done ? 3u : 2u;
        Check(!plan.stops.empty() && plan.stops[0].order.node == first,
              "crowd: the boars " + std::to_string(done) + " of 8 at one bot per spawn, the first stop is node " +
                  std::to_string(first) + ": " + TieText(plan));
        // Questing-4 QU23b: the order names the crowd and the spawns its stop was priced at (its `node` row)
        std::uint32_t const bots = done ? 8u : 0u;
        Check(
            !plan.stops.empty() && plan.stops[0].order.crowdBots == bots && plan.stops[0].order.spawns == 8,
            "crowd: the first order carries the " + std::to_string(bots) + " other bots and the 8 spawns of its stop");
    }
}

// Questing-4 QU23b (QU.37): the count the world thread's pass makes and the route's ask reads. A bot counts at the node
// of its running field order (from the order's start, its walk included); a hand-in, a way, an order at no node and
// no order count nothing. The ask's crowd is sorted by node and leaves the bot's own order out, never below 0
void CrowdCount()
{
    using GoalApply::BotGoals;
    using GoalApply::FieldOrderNode;
    BotGoals goals;
    Check(FieldOrderNode(goals) == 0, "crowd count: no running order counts at no node");
    QuestOrder order;
    order.word = QuestOrderWord::Field;
    order.node = 7;
    goals.route.running = order;
    Check(FieldOrderNode(goals) == 7, "crowd count: a running field order counts at its node");
    goals.route.running->word = QuestOrderWord::HandIn;
    Check(FieldOrderNode(goals) == 0, "crowd count: a hand-in order counts nowhere");
    goals.route.running->word = QuestOrderWord::Way;
    Check(FieldOrderNode(goals) == 0, "crowd count: a way counts nowhere");
    goals.route.running->word = QuestOrderWord::Field;
    goals.route.running->node = 0;
    Check(FieldOrderNode(goals) == 0, "crowd count: a field order at no node counts nowhere");

    std::unordered_map<std::uint32_t, std::uint32_t> const fieldBots = {{30, 2}, {5, 10}, {12, 1}, {9, 0}};
    std::vector<NodeCrowd> const others = {{5, 10}, {12, 1}, {30, 2}};
    Check(GoalRoute::CrowdOf(fieldBots, 0) == others, "crowd count: a bot with no order reads every count, by node");
    Check(GoalRoute::CrowdOf(fieldBots, 99) == others,
          "crowd count: an order at a node nobody counted changes nothing");
    std::vector<NodeCrowd> const withoutOwn = {{5, 9}, {12, 1}, {30, 2}};
    Check(GoalRoute::CrowdOf(fieldBots, 5) == withoutOwn, "crowd count: the bot's own order is left out of its node");
    std::vector<NodeCrowd> const alone = {{5, 10}, {30, 2}};
    Check(GoalRoute::CrowdOf(fieldBots, 12) == alone, "crowd count: alone at its node the bot sees no crowd there");
    Check(GoalRoute::CrowdOf({}, 5).empty(), "crowd count: no snapshot count, no crowd");
}

// Round 4's state (questing-3 QT28, PLAN 3.6 point 1): the bot stands at the last two kills of a quest whose ender is
// 200 yd on; a richer stop 400 yd the other way is worth more per minute of its own walk and stay. The whole routes:
// the kills (a minute), the hand-in, then the richer stop has earned more when it ends than the route that begins at
// the richer stop and comes back. One first stop gives the best single stop. Questing-4 QU39: the last two kills count
// the quest's whole worth (the pull), 1000 in their minute, so the richer quest is worth 8000 (was 3000): the better
// single stop beyond the tie's margin, and after the kills worth less a minute than the hand-in they open
void LastKillsFirst()
{
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 200.0f, 0.0f);
    f.p.Node(3, -400.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(1, 3);
    f.p.Spawns(1, WOLF, 8);
    f.p.Spawn(2, FieldKind::Creature, CLERK);
    f.p.Spawns(3, BOAR, 12);
    PlantFixed(f, "the last kills");
    QuestRecord last = MakeQuest(94, 1000, {MakeObjective(ObjectiveKind::Kill, WOLF, 8, 0)});
    last.enders = {0};
    f.index = FixedIndex({last, MakeQuest(95, 8000, {MakeObjective(ObjectiveKind::Kill, BOAR, 10, 0)})});
    f.index.places.push_back(PlaceAt(CLERK, MAP_A, 200.0f, 0.0f));
    std::vector<QuestSlot> const log = {{94, 0, {6, 0, 0, 0}}, {95, 0, {}}};
    f.ask = RouteAsk(f.p.PlaceOf(1));
    Dialled(f);
    f.needs = Needs(f.index, log, 0, f.ask.pricing, 1);
    NodeRoute::Offers offers(*f.world.targets, f.world.graph, NodeRoute::Detail::OfferAskOf(f.ask));
    std::vector<NodeRoute::Choice> const choices = FirstChoices(f, offers);
    Check(choices.size() == 2 && choices[0].candidate.node == 3 && choices[1].candidate.node == 1 &&
              Near(choices[1].candidate.offer->pricedMinutes, 1.0) && Near(choices[1].value, 1000.0),
          "last kills: by its own worth per minute the richer stop comes before the two kills (1000 in their minute)");
    NodeRoute::Ask one = f.ask;
    one.firstStops = 1;
    NodeRoute::Plan const single = RouteOf(f.world, f.index, f.needs, one);
    Check(!single.stops.empty() && single.stops[0].order.node == 3,
          "last kills: one first stop gives the best single stop, the richer one: " + RouteText(single));
    NodeRoute::Plan const plan = RouteOf(f);
    Check(plan.stops.size() == 3 && plan.stops[0].order.node == 1 && Expects(plan.stops[0].order, 94, 0) &&
              plan.stops[0].order.expected[0].credits == 2 && Near(plan.stops[0].order.pricedMinutes, 1.0) &&
              Near(plan.stops[0].order.minutes, 5.0) && plan.stops[1].order.node == 2 &&
              plan.stops[1].order.word == QuestOrderWord::HandIn && Expects(plan.stops[1].order, 94, HAND_IN) &&
              plan.stops[2].order.node == 3 && Expects(plan.stops[2].order, 95, 0),
          "last kills: the two kills first, the hand-in they open next, then the richer stop (mutant: the first "
          "stop by its own worth per minute): " +
              RouteText(plan));
    float const common = std::min(plan.minutes, single.minutes);
    Check(plan.minutes < single.minutes && NodeRoute::WorthAt(plan, common) > NodeRoute::WorthAt(single, common) &&
              Near(NodeRoute::WorthAt(plan, common), plan.worth),
          "last kills: when the shorter route ends it has earned its whole worth, more than the other by then");
}

// The whole routes NodeRoute::Build compares, begun here one by one at the first stops in the order Build takes them
// (the tie's within the ask's margin); none when a hand-in at place settles the first stop. With byValue the first
// step's choices by value and node, in value order
std::vector<NodeRoute::Plan> WholeRoutes(World const& world, QuestIndex const& index, std::vector<Need> const& needs,
                                         NodeRoute::Ask const& ask,
                                         std::vector<std::pair<float, std::uint32_t>>* byValue,
                                         std::vector<UnderWay>* stops, std::vector<NodeRoute::TieKey>* keys)
{
    Counted counted{&world.graph};
    NodeRoute::Search const search = counted.Search();
    NodeRoute::Detail::Searches searches(search, ask);
    Route::Ask const advance = NodeRoute::Detail::RouteAskOf(ask);
    NodeRoute::Detail::Walk base{{},
                                 Route::Log{needs},
                                 NodeRoute::Offers(*world.targets, world.graph, NodeRoute::Detail::OfferAskOf(ask)),
                                 {},
                                 Place{ask.mapId, ask.x, ask.y, ask.z},
                                 Route::Log{NodeRoute::Detail::AheadNeeds(index, advance, needs)},
                                 NodeRoute::Offers(*world.targets, world.graph, NodeRoute::Detail::OfferAskOf(ask))};
    base.offers.List(base.log.needs);
    base.aheadOffers.ShareGround(base.offers);
    base.aheadOffers.List(base.ahead.needs);
    TravelRoute::Failure failure = TravelRoute::Failure::None;
    std::vector<NodeRoute::Choice> choices = NodeRoute::Detail::Look(base, searches, ask, failure);
    for (NodeRoute::Choice const& choice : choices)
    {
        if (byValue)
            byValue->emplace_back(choice.value, choice.candidate.node);
        if (stops)
            stops->push_back({choice.candidate.offer->visitOnly ? QuestOrderWord::HandIn : QuestOrderWord::Field,
                              choice.candidate.node});
    }
    std::vector<NodeRoute::Plan> routes;
    if (NodeRoute::AtHand(choices, base.log.needs, ask))
        return routes;
    NodeRoute::Tie(choices, base.log.needs, index, ask);
    for (std::size_t i = 0; i < choices.size() && i < Route::FIRST_STOPS; ++i)
    {
        if (keys)
            keys->push_back(NodeRoute::TieKeyOf(choices[i], base.log.needs, index, ask));
        NodeRoute::Detail::Walk walk = base;
        NodeRoute::Detail::Take(walk, choices[i], index, advance, ask);
        NodeRoute::Detail::Extend(walk, searches, index, advance, ask);
        routes.push_back(std::move(walk.plan));
    }
    return routes;
}

// The harness's own count of what a route has earned after the minutes
float Earned(NodeRoute::Plan const& plan, float minutes)
{
    float worth = 0.0f;
    float begun = 0.0f;
    for (Route::Stop const& stop : plan.stops)
    {
        begun += stop.order.walkMinutes;
        float const ended = begun + stop.order.pricedMinutes;
        if (minutes >= ended)
            worth += stop.worth;
        else if (minutes > begun)
            worth += stop.worth * (minutes - begun) / stop.order.pricedMinutes;
        begun = ended;
    }
    return worth;
}

bool SameStops(NodeRoute::Plan const& a, NodeRoute::Plan const& b)
{
    bool same = a.stops.size() == b.stops.size() && a.worth == b.worth && a.minutes == b.minutes;
    for (std::size_t k = 0; same && k < a.stops.size(); ++k)
        same = a.stops[k].order.node == b.stops[k].order.node &&
               a.stops[k].order.expected == b.stops[k].order.expected &&
               a.stops[k].order.walkMinutes == b.stops[k].order.walkMinutes &&
               a.stops[k].order.pricedMinutes == b.stops[k].order.pricedMinutes && a.stops[k].worth == b.stops[k].worth;
    return same;
}

// Logic cost LG18: the whole plan, its far routes and their hand-ins, stop for stop and price for price
bool SamePlan(NodeRoute::Plan const& a, NodeRoute::Plan const& b)
{
    bool same = SameStops(a, b) && a.unreached == b.unreached && a.failure == b.failure && a.tie == b.tie &&
                a.tieServiceYards == b.tieServiceYards && a.tieService.has_value() == b.tieService.has_value() &&
                a.searches == b.searches && a.remembered == b.remembered && a.handInSearches == b.handInSearches &&
                a.farRoutes.size() == b.farRoutes.size() && a.handInStops.size() == b.handInStops.size() &&
                a.handIns.size() == b.handIns.size();
    for (std::size_t k = 0; same && k < a.farRoutes.size(); ++k)
        same = SamePlan(a.farRoutes[k], b.farRoutes[k]);
    for (std::size_t k = 0; same && k < a.handInStops.size(); ++k)
        same = a.handInStops[k].node == b.handInStops[k].node &&
               a.handInStops[k].expected == b.handInStops[k].expected &&
               a.handInStops[k].walkMinutes == b.handInStops[k].walkMinutes &&
               a.handInStops[k].pricedMinutes == b.handInStops[k].pricedMinutes;
    for (std::size_t k = 0; same && k < a.handIns.size(); ++k)
        same = a.handIns[k].quest == b.handIns[k].quest && a.handIns[k].node == b.handIns[k].node &&
               a.handIns[k].worth == b.handIns[k].worth && a.handIns[k].minutes == b.handIns[k].minutes &&
               a.handIns[k].taken == b.handIns[k].taken && a.handIns[k].unpriced == b.handIns[k].unpriced;
    return same;
}

// --- Generated routes: quests, a log and the takes over a grid of nodes that hold the spawns within reach

constexpr std::size_t ROUTE_WORLDS = 500;
constexpr std::uint32_t ROUTE_SALT = 0x5EEDA0D3u;
constexpr std::int32_t CELL_LOW = -6;  // the homes' squares; the grid has one more on each side
constexpr std::int32_t CELL_HIGH = 5;
constexpr std::uint32_t FIRST_ITEM = 2000;
constexpr std::uint32_t ITEMS = 8;
constexpr std::uint32_t FIRST_QUEST = 10;
constexpr std::uint8_t HUMAN = 1;  // a race of each side
constexpr std::uint8_t ORC = 2;
constexpr float HOLD_YARDS = 100.0f;  // a node holds the spawns within this many straight yards (the reach)

struct Home
{
    std::uint32_t mapId{MAP_A};
    std::int32_t cellX{0};
    std::int32_t cellY{0};
    std::uint8_t level{1};
};

struct Routed
{
    Planting p;
    QuestIndex index;
    std::vector<QuestSlot> log;
    std::vector<Need> needs;  // the log's, then the takes
    NodeMemory memory;        // the bot's remembered nodes
    NodeRoute::Ask ask;       // without the memory: AskOf adds it
};

// The generated routes' ask at margin 0, whose choices the invariants state by the larger figure; the tie's invariant
// (tied) asks the route's margin
NodeRoute::Ask AskOf(Routed const& r)
{
    NodeRoute::Ask ask = r.ask;
    ask.dryNodes = r.memory.dry;
    ask.shutNodes = r.memory.shut;
    ask.tieMargin = 0.0f;
    return ask;
}

std::uint32_t GridId(std::uint32_t map, std::int32_t cx, std::int32_t cy)
{
    return 1 + map * 1000 + static_cast<std::uint32_t>(cx - CELL_LOW + 1) * 20 +
           static_cast<std::uint32_t>(cy - CELL_LOW + 1);
}

// The spawn joins the planting, held by the nearest node of its map within reach and at times by the next one too
void AddHeld(Routed& r, Gen& gen, FieldSpawn spawn)
{
    Planting& p = r.p;
    spawn.guid = static_cast<std::uint32_t>(p.spawns.size()) + 1;
    p.spawns.push_back(spawn);
    std::vector<std::pair<float, std::uint32_t>> holders;
    for (Planting::At const& node : p.nodes)
        if (node.map == spawn.mapId)
        {
            float const yards = std::hypot(node.x - spawn.x, node.y - spawn.y);
            if (yards <= HOLD_YARDS)
                holders.emplace_back(yards, node.id);
        }
    std::sort(holders.begin(), holders.end());
    for (std::size_t i = 0; i < holders.size() && i < 2; ++i)
        if (!i || gen.Chance(0.5f))
            p.Row(holders[i].second, static_cast<std::uint8_t>(spawn.kind), spawn.guid);
}

FieldSpawn SpawnAt(FieldKind kind, std::uint32_t entry, std::uint32_t map, float x, float y, std::uint32_t respawn)
{
    FieldSpawn spawn;
    spawn.kind = kind;
    spawn.entry = entry;
    spawn.mapId = map;
    spawn.x = x;
    spawn.y = y;
    spawn.respawnSecs = respawn;
    return spawn;
}

LootRow MakeLoot(std::uint32_t lootId, std::uint32_t item, float percent)
{
    LootRow row;
    row.lootId = lootId;
    row.item = item;
    row.chance = percent;
    return row;
}

// A made-up world on nodes: creatures and objects around their homes, friendly NPCs at theirs,
// quests with givers and enders at the NPCs, a log (empty in some worlds), the takes the rules allow, a bot (in some
// worlds at the ender of a ready quest), remembered nodes (dry or shut) in some, deadly ground in some, and the
// route's tuning values at their defaults or varied
Routed GenerateRoute(Gen& gen)
{
    Routed r;
    Planting& p = r.p;
    std::set<std::uint32_t> ids;
    for (std::uint32_t const map : {MAP_A, MAP_B})
        for (std::int32_t cx = CELL_LOW - 1; cx <= CELL_HIGH + 1; ++cx)
            for (std::int32_t cy = CELL_LOW - 1; cy <= CELL_HIGH + 1; ++cy)
                if (gen.Chance(0.6f))
                {
                    p.Node(GridId(map, cx, cy), Mid(cx) + gen.Real(-30.0f, 30.0f), Mid(cy) + gen.Real(-30.0f, 30.0f),
                           gen.Chance(0.15f) ? 40.0f : 0.0f, map);
                    ids.insert(GridId(map, cx, cy));
                }
    for (std::uint32_t const map : {MAP_A, MAP_B})
        for (std::int32_t cx = CELL_LOW - 1; cx <= CELL_HIGH + 1; ++cx)
            for (std::int32_t cy = CELL_LOW - 1; cy <= CELL_HIGH + 1; ++cy)
            {
                std::uint32_t const id = GridId(map, cx, cy);
                if (!ids.count(id))
                    continue;
                for (std::uint32_t const other : {GridId(map, cx + 1, cy), GridId(map, cx, cy + 1)})
                    if (ids.count(other) && gen.Chance(0.9f))
                        p.Link(id, other);
            }

    std::uint8_t const team = static_cast<std::uint8_t>(gen.Int(0, 1));
    std::uint8_t const level = static_cast<std::uint8_t>(gen.Int(1, 60));
    std::vector<Home> creatureHomes(CREATURES);
    std::vector<Home> objectHomes(OBJECTS);
    std::vector<Home> npcHomes(NPCS);
    auto const home = [&gen, level](Home& h)
    {
        h.mapId = gen.Chance(0.85f) ? MAP_A : MAP_B;
        h.cellX = gen.Int(CELL_LOW, CELL_HIGH);
        h.cellY = gen.Int(CELL_LOW, CELL_HIGH);
        h.level = static_cast<std::uint8_t>(gen.Int(std::max(1, level - 8), level + 7));
    };
    for (Home& h : creatureHomes)
        home(h);
    for (Home& h : objectHomes)
        home(h);
    for (Home& h : npcHomes)
        home(h);
    int const spawnCount = gen.Int(30, 160);
    for (int i = 0; i < spawnCount; ++i)
    {
        int const roll = gen.Int(0, 99);
        FieldKind kind = FieldKind::Creature;
        std::uint32_t entry = 0;
        Home const* h = nullptr;
        if (roll < 70)
        {
            std::uint32_t const at = static_cast<std::uint32_t>(gen.Int(0, CREATURES - 1));
            entry = FIRST_CREATURE + at;
            h = &creatureHomes[at];
        }
        else if (roll < 85)
        {
            std::uint32_t const at = static_cast<std::uint32_t>(gen.Int(0, OBJECTS - 1));
            kind = FieldKind::Object;
            entry = FIRST_OBJECT + at;
            h = &objectHomes[at];
        }
        else
        {
            std::uint32_t const at = static_cast<std::uint32_t>(gen.Int(0, NPCS - 1));
            entry = FIRST_NPC + at;
            h = &npcHomes[at];
        }
        float const x = (static_cast<float>(h->cellX + gen.Int(-1, 1)) + gen.Real(0.01f, 0.99f)) * FIELD_CELL_YARDS;
        float const y = (static_cast<float>(h->cellY + gen.Int(-1, 1)) + gen.Real(0.01f, 0.99f)) * FIELD_CELL_YARDS;
        FieldSpawn spawn =
            SpawnAt(kind, entry, h->mapId, x, y, gen.Chance(0.1f) ? 0 : static_cast<std::uint32_t>(gen.Int(30, 900)));
        spawn.share = gen.Chance(0.8f) ? 1.0f : 0.5f;
        AddHeld(r, gen, spawn);
    }
    for (std::uint32_t at = 0; at < NPCS; ++at)
        if (gen.Chance(0.8f))
        {
            Home const& h = npcHomes[at];
            FieldSpawn spawn =
                SpawnAt(FieldKind::Creature, FIRST_NPC + at, h.mapId, Mid(h.cellX) + gen.Real(-40.0f, 40.0f),
                        Mid(h.cellY) + gen.Real(-40.0f, 40.0f), 300);
            spawn.share = gen.Chance(0.9f) ? 1.0f : 0.3f;
            AddHeld(r, gen, spawn);
        }

    SourceGather gather;
    std::set<std::pair<std::uint32_t, std::uint32_t>> used;
    std::set<std::pair<SourceKind, std::uint32_t>> owners;
    for (std::uint32_t item = FIRST_ITEM; item < FIRST_ITEM + ITEMS; ++item)
        for (int s = gen.Int(1, 2); s > 0; --s)
        {
            SourceKind const kind = gen.Chance(0.8f) ? SourceKind::Corpse : SourceKind::Object;
            std::uint32_t const owner =
                kind == SourceKind::Object ? gen.Pick(FIRST_OBJECT, OBJECTS) : gen.Pick(FIRST_CREATURE, CREATURES);
            if (!used.insert({owner, item}).second)
                continue;
            gather.tables[static_cast<std::size_t>(kind)].push_back(MakeLoot(owner, item, gen.Real(3.0f, 100.0f)));
            if (owners.insert({kind, owner}).second)
            {
                gather.owners.push_back({kind, owner, owner});
                SourceSpawn spawn;
                spawn.entry = owner;
                spawn.isObject = kind == SourceKind::Object;
                gather.spawns.push_back(spawn);
            }
        }
    r.index.sources = SourceTable::Build(gather);

    bool const emptyLog = gen.Chance(0.15f);
    int const questCount = gen.Int(1, 8);
    for (int q = 0; q < questCount; ++q)
    {
        QuestRecord quest;
        quest.id = FIRST_QUEST + static_cast<std::uint32_t>(q) * 3;
        quest.xpBase = gen.Chance(0.05f) ? 0 : static_cast<std::uint32_t>(gen.Int(1, 2000));
        quest.copperReward = gen.Int(-200, 5000);
        std::int32_t slots = 0;
        for (int j = gen.Chance(0.1f) ? 0 : gen.Int(1, 3); j > 0; --j)
        {
            int const roll = gen.Int(0, 9);
            std::uint32_t const at = static_cast<std::uint32_t>(quest.objectives.size());
            if (roll < 4)
                quest.objectives.push_back(MakeObjective(ObjectiveKind::Kill, gen.Pick(FIRST_CREATURE, CREATURES),
                                                         static_cast<std::uint32_t>(gen.Int(1, 12)), slots++));
            else if (roll < 6)
            {
                QuestObjective objective =
                    MakeObjective(ObjectiveKind::Item, gen.Pick(FIRST_ITEM, ITEMS),
                                  static_cast<std::uint32_t>(gen.Int(1, 8)), POI_FIRST_ITEM + static_cast<int>(at));
                objective.sourceKinds = SourceKindsOf(r.index.SourcesOf(objective.target));
                quest.objectives.push_back(objective);
            }
            else if (roll < 8)
                quest.objectives.push_back(MakeObjective(ObjectiveKind::Object, gen.Pick(FIRST_OBJECT, OBJECTS),
                                                         static_cast<std::uint32_t>(gen.Int(1, 6)), slots++));
            else if (roll < 9)
                quest.objectives.push_back(MakeObjective(ObjectiveKind::Explore, 4000 + at, 1, POI_NONE));
            else
                quest.objectives.push_back(MakeObjective(ObjectiveKind::Turnin, 0, 0, POI_TURNIN));
        }
        for (int e = gen.Int(0, 2); e > 0; --e)
        {
            std::uint32_t const at = static_cast<std::uint32_t>(gen.Int(0, NPCS - 1));
            quest.enders.push_back(static_cast<std::uint32_t>(r.index.places.size()));
            r.index.places.push_back(
                PlaceAt(FIRST_NPC + at, npcHomes[at].mapId, Mid(npcHomes[at].cellX), Mid(npcHomes[at].cellY)));
        }
        for (int g = gen.Int(0, 2); g > 0; --g)
        {
            std::uint32_t const at = static_cast<std::uint32_t>(gen.Int(0, NPCS - 1));
            QuestPlace place =
                PlaceAt(FIRST_NPC + at, npcHomes[at].mapId, Mid(npcHomes[at].cellX), Mid(npcHomes[at].cellY));
            place.hostileTo = gen.Chance(0.05f) ? static_cast<std::uint8_t>(1u << team) : std::uint8_t{0};
            quest.givers.push_back(static_cast<std::uint32_t>(r.index.places.size()));
            r.index.places.push_back(place);
        }
        quest.minLevel = static_cast<std::uint32_t>(std::max(1, level - gen.Int(-1, 6)));
        quest.level = gen.Chance(0.1f) ? -1 : std::max(1, level + gen.Int(-6, 4));
        if (gen.Chance(0.05f))
            quest.flags |= QuestFlag::ELITE;
        if (gen.Chance(0.1f))
            quest.exclusiveGroup = gen.Int(1, 3);
        if (gen.Chance(0.1f))
            quest.prev = static_cast<std::int32_t>(FIRST_QUEST + 3 * gen.Int(0, 7));
        if (!emptyLog && gen.Chance(0.6f))
        {
            QuestSlot slot;
            slot.quest = quest.id;
            slot.state = gen.Chance(0.25f) ? QuestPlan::SLOT_COMPLETE : 0;
            for (std::uint16_t& counter : slot.counters)
                counter = static_cast<std::uint16_t>(gen.Int(0, 14));
            r.log.push_back(slot);
        }
        r.index.quests.push_back(std::move(quest));
    }
    Pricing const pricing{};
    r.needs = Needs(r.index, r.log, team, pricing, 5);

    // The bot: anywhere, or at the spawn of a ready quest's ender (register row G344)
    NodeRoute::Ask& ask = r.ask;
    ask.mapId = gen.Chance(0.85f) ? MAP_A : MAP_B;
    ask.x = (static_cast<float>(gen.Int(CELL_LOW, CELL_HIGH)) + gen.Real(0.0f, 1.0f)) * FIELD_CELL_YARDS;
    ask.y = (static_cast<float>(gen.Int(CELL_LOW, CELL_HIGH)) + gen.Real(0.0f, 1.0f)) * FIELD_CELL_YARDS;
    if (gen.Chance(0.35f))
    {
        std::vector<FieldSpawn const*> enders;
        for (Need const& need : r.needs)
            if (need.kind == NeedKind::HandIn)
                for (NeedSource const& source : need.sources)
                    for (FieldSpawn const& spawn : p.spawns)
                        if (spawn.kind == source.kind && spawn.entry == source.entry)
                            enders.push_back(&spawn);
        if (!enders.empty())
        {
            FieldSpawn const& at = *enders[static_cast<std::size_t>(gen.Int(0, static_cast<int>(enders.size()) - 1))];
            ask.mapId = at.mapId;
            ask.x = at.x;
            ask.y = at.y;
        }
    }
    ask.level = level;
    ask.team = team;
    ask.runSpeed = gen.Chance(0.5f) ? 0.0f : RUN_SPEED;  // the search's speed either way
    ask.groupSize = gen.Chance(0.2f) ? 2 : 0;
    ask.stayMinutes = gen.Chance(0.7f) ? Route::STAY_MINUTES : gen.Real(1.0f, 10.0f);
    ask.horizonMinutes = gen.Chance(0.7f) ? Route::HORIZON_MINUTES : gen.Real(2.0f, 60.0f);
    ask.maxStops = gen.Chance(0.6f) ? Route::MAX_STOPS : static_cast<std::size_t>(gen.Int(1, 6));
    ask.boundMinutes = gen.Chance(0.75f) ? NodeRoute::BOUND_MINUTES : gen.Real(0.5f, 8.0f);
    ask.deadly = gen.Chance(0.3f) ? &GENERATED_DEADLY : nullptr;

    // The takes: the quests the rules allow the bot, at their givers on its map
    std::vector<std::uint32_t> inLog;
    for (QuestSlot const& slot : r.log)
        inLog.push_back(slot.quest);
    std::sort(inLog.begin(), inLog.end());
    std::vector<std::uint32_t> rewarded;
    std::vector<std::uint32_t> candidates;
    for (QuestRecord const& quest : r.index.quests)
    {
        candidates.push_back(quest.id);
        if (!std::binary_search(inLog.begin(), inLog.end(), quest.id) && gen.Chance(0.2f))
            rewarded.push_back(quest.id);
    }
    std::vector<std::uint32_t> const answer =
        TakeFixture::Answer(r.index, team ? ORC : HUMAN, 1, level, rewarded, inLog);
    Take::Facts facts;
    facts.race = team ? ORC : HUMAN;
    facts.level = level;
    facts.rewarded = rewarded;
    facts.inLog = inLog;
    facts.takeable = answer;
    for (Need& take : TakeNeeds(r.index, facts, ask.mapId, candidates, pricing))
        r.needs.push_back(std::move(take));

    if (gen.Chance(0.4f) && !r.p.nodes.empty())
    {
        for (int c = gen.Int(1, 4); c > 0; --c)
        {
            std::uint32_t const node = r.p.nodes[gen.Int(0, static_cast<int>(r.p.nodes.size()) - 1)].id;
            (gen.Chance(0.5f) ? r.memory.dry : r.memory.shut).push_back(node);
        }
        SortMemory(r.memory);
    }
    return r;
}

// Questing-4 QU39 (QU.32), the harness's own reading of a stay at a node: its offer alone over the log; when it takes
// quests, alone over the log's needs and the needs the takes open (Route's Opened, each quest's) in one stay, which is
// the stay when it gives an opened need a credit. `after`: the log as the stay leaves it (Route::Advance)
struct HarnessStay
{
    NodeRoute::Offer offer;
    std::vector<Need> needs;            // the offer's: the log's, then those the takes open
    std::vector<std::uint32_t> quests;  // the quests it takes
    std::vector<Need> after;
};

HarnessStay StayOf(World const& world, QuestIndex const& index, Route::Ask const& advance, NodeRoute::Ask const& ask,
                   std::vector<Need> const& log, std::uint32_t node)
{
    HarnessStay stay;
    bool const dry = Holds(ask.dryNodes, node);
    stay.needs = log;
    stay.offer = NodeRoute::OfferAlone(*world.targets, log, node, ask.stayMinutes, dry);
    for (NodeRoute::NeedCredits const& one : stay.offer.needs)
        if (log[one.need].kind == NeedKind::Take)
            stay.quests.push_back(log[one.need].quest);
    if (!stay.quests.empty())
    {
        std::vector<Need> joined = log;
        for (std::uint32_t const quest : stay.quests)
        {
            std::vector<Need> const opened = Route::Detail::Opened(index, advance, quest);
            joined.insert(joined.end(), opened.begin(), opened.end());
        }
        NodeRoute::Offer const both = NodeRoute::OfferAlone(*world.targets, joined, node, ask.stayMinutes, dry);
        if (std::any_of(both.needs.begin(), both.needs.end(),
                        [&log](NodeRoute::NeedCredits const& one) { return one.need >= log.size(); }))
        {
            stay.offer = both;
            stay.needs = std::move(joined);
        }
    }
    QuestOrder order;
    for (NodeRoute::NeedCredits const& one : stay.offer.needs)
    {
        Need const& need = stay.needs[one.need];
        order.expected.push_back({need.quest, need.objective, Route::Detail::Taken(need, one.credits)});
    }
    Route::Log after{log};
    Route::Advance(index, advance, after, order);
    stay.after = std::move(after.needs);
    return stay;
}

// Questing-4 QU39, the harness's own reading of a take (NodeRoute::Detail::LookAhead): a stay that takes quests, asked
// with the best next stop of the work they open (`ahead`, priced at each node alone) at another node of its map that
// the route has not used, counting what the stay leaves (its `after` log's count left and pull), the walk between the
// longer of the straight line at run speed and the search's walk beyond it, within the bound; 0: none
float AheadValue(World const& world, Planting const& p, NodeRoute::Ask const& ask, HarnessStay const& stay,
                 std::vector<Need> const& ahead, std::uint32_t giver, TravelRoute::NodeCosts const& costs,
                 std::set<std::uint32_t> const& used)
{
    Planting::At const* at = p.Find(giver);
    std::uint32_t const giverIndex = world.graph.IndexOfId(giver);
    if (stay.quests.empty() || !at || giverIndex >= costs.seconds.size())
        return 0.0f;
    float const giverSeconds = costs.seconds[giverIndex];
    float const speed = ask.runSpeed > 0.0f ? ask.runSpeed : QuestPlan::DEFAULT_RUN_SPEED;
    float const bound = ask.boundMinutes * SECONDS_PER_MINUTE;
    float best = 0.0f;
    for (Planting::At const& field : p.nodes)
    {
        std::uint32_t const index = world.graph.IndexOfId(field.id);
        if (field.id == giver || field.map != at->map || used.count(field.id) || index >= costs.seconds.size() ||
            !(costs.seconds[index] < TravelRoute::UNREACHED) || Holds(ask.shutNodes, field.id) ||
            Deadly(ask.deadly, {field.map, field.x, field.y, field.z}, ask.level, ask.team))
            continue;
        float const between =
            std::max(std::hypot(field.x - at->x, field.y - at->y) / speed, costs.seconds[index] - giverSeconds);
        if (between > bound)
            continue;
        NodeRoute::Offer const next =
            NodeRoute::OfferAlone(*world.targets, ahead, field.id, ask.stayMinutes, Holds(ask.dryNodes, field.id));
        float count = 0.0f;
        for (NodeRoute::NeedCredits const& one : next.needs)
        {
            Need const& need = ahead[one.need];
            if (std::find(stay.quests.begin(), stay.quests.end(), need.quest) == stay.quests.end())
                continue;
            auto const left = std::find_if(stay.after.begin(), stay.after.end(), [&need](Need const& known)
                                           { return known.quest == need.quest && known.objective == need.objective; });
            if (left != stay.after.end())
                count += std::min(one.credits, static_cast<float>(left->left)) * left->worthPerCredit;
        }
        if (!(count > 0.0f))
            continue;
        float const minutes = between / SECONDS_PER_MINUTE + next.pricedMinutes;
        best = std::max(best, Route::StopValue(stay.offer.worth + count, giverSeconds / SECONDS_PER_MINUTE,
                                               stay.offer.pricedMinutes + minutes));
    }
    return best;
}

void GeneratedRoutes(std::uint32_t seed)
{
    Gen gen{std::mt19937(seed ^ ROUTE_SALT)};
    Invariant work{
        "route: every order is work the node offers (open needs with credits there, a worth or a take, a stay), at "
        "the node's point and height, its square as cell"};
    Invariant shut{"route: no order at a shut node, and none but hand-ins and takes at a dry one"};
    Invariant same{"route: the same input gives the same route (twice, and from the targets' rows in another order)"};
    Invariant reach{"route: a node within the bound with an offer gives a route, and none gives none"};
    Invariant giver{
        "route: an empty log with a quest to take in reach gets a route whose first order takes at a giver"};
    Invariant atHand{"route: a hand-in at place from the bot (150 yd at run speed) is in the first order"};
    Invariant longer{"route: a longer walk to a stop never raises the route's worth per minute or the stop's value"};
    Invariant closing{"route: remembering a stop's node or another, dry or shut, leaves no order there it keeps out"};
    Invariant nodes{"route: no node is a stop twice"};
    Invariant ends{"route: it ends at the horizon, at the stop limit or with no node left that offers anything"};
    Invariant bounds{
        "route: stops begin before the horizon, at most the limit; each walk is the search's seconds from "
        "the stop before, within the bound"};
    Invariant searches{
        "route: a step for each stop at least and at most the first and the routes' own; the searches asked are the "
        "steps not read again"};
    Invariant best{
        "route: each stop after the first is the node of the most worth per minute of walk and priced stay from "
        "where the bot then is (a take's with the work it opens one stop ahead), ties by node id; the first is the "
        "best that hands in at place when there is one, "
        "else one of the best three"};
    Invariant sums{
        "route: the route's worth and minutes are its stops' sums; rate and stay as stated; the priced stay is the "
        "node's own, at least the floor and at most the stay that bounds the order"};
    Invariant memo{"route: the build that remembers no search gives the same route, from a search per step"};
    Invariant farSame{"route: with the far lane on (2 far places) the near route is today's, stop by stop"};
    Invariant wideSame{
        "route (logic cost LG18): the wide search ended at its listed nodes gives the plan of the whole one (the old "
        "arm), stop for stop and price for price, far routes and hand-ins too, and the look reads no node it left "
        "unsettled"};
    Invariant threadSame{
        "route (logic cost LG19): the far build on four threads at once (each search's working memory its thread's "
        "own) gives the plan built on one thread, stop for stop and price for price"};
    std::uint64_t wideExpandedCut = 0;    // the far builds' settled nodes, the wide search ended at its listed nodes
    std::uint64_t wideExpandedWhole = 0;  // and the whole one's (the old arm)
    std::uint64_t wideCut = 0;            // far builds whose wide search ended before the whole one
    std::uint64_t unsearchedReads = 0;    // the look's reads of nodes left unsettled, the search asked for one node
    Invariant farRoutes{
        "route: a far route begins at a far node (another map or beyond the bound), its later stops lie on that map "
        "within the bound, each begun before the trip plus the horizon, and no two begin at one node"};
    // Planner-2 PT4 (PT.1): a far move's hand-ins before its trip (NodeRoute::Detail::FarHandIns)
    Invariant farStopsNear{
        "far hand-ins: with the move's rate the near route and every far route are as without it; only the picked "
        "far route has hand-ins"};
    Invariant farStopsNone{"far hand-ins: without a move or without a ready quest no far route has a hand-in"};
    Invariant farStopsPay{
        "far hand-ins: each stop taken pays at its turn: its hand-ins' worth is at least the rate times the minutes it "
        "adds from the stop before (the walk there and on less the walk straight on, never below none, plus the "
        "visit), as its rows say"};
    Invariant farStopsLeft{
        "far hand-ins: from the last stop no ender's hand-ins left pay, unless the bound on searches left one of its "
        "enders unpriced; every ready quest at an ender is taken or left"};
    Invariant farStopsEnd{
        "far hand-ins: the stops and the enders' searches are at most the bound, and the searches asked are the "
        "routes' and the enders'"};
    Invariant farStopsRate{"far hand-ins: an enormous rate takes no stop, a tiny one every ender priced in reach"};
    Invariant single{"route: built from one first stop, the first stop is the best single stop"};
    Invariant whole{
        "route: among the routes begun at the best three first stops it is the one that has earned the most when the "
        "shortest ends"};
    Invariant kept{
        "route: a print's meter keeps the routes compared, each by its first stop and its worth at the common "
        "time, and the one taken; one route where no comparison was made"};
    Invariant gaps{"route: `unreached` is each open need no node holds, once per quest and objective, never expected"};
    Invariant tied{
        "route: at the tie's margin the first stop is one of the best three by value or within the margin of the "
        "best; the route is one of those begun at the first stops in the tie's order and has earned within the margin "
        "of the most at the common time; the tie is named where it took another than the most or brought it in"};
    Invariant underWay{
        "route: with a stop under way (one of the choices after the best by value) the first stop is that stop, or "
        "work "
        "at hand cut the first stops to one or is among them, or the stop is none of the first stops (beyond the "
        "margin of the best and the three by value), or its route earned less than the margin allows of the most at "
        "the common time, or no route earned anything by then (no tie without a best: NodeRoute's `best > 0`); at "
        "margin 0 the route is the one without the key"};
    Invariant underWayClosed{
        "route: a stop under way the bot's memory closed (a field order at a dry node, any order "
        "at a shut one) changes no route"};
    std::size_t underWayKept = 0;
    std::size_t tiedFirst = 0;
    std::size_t routes = 0;
    std::size_t stops = 0;
    std::size_t several = 0;
    std::size_t projected = 0;
    std::size_t joinedStays = 0;
    std::size_t fieldOrders = 0;
    std::size_t handInOrders = 0;
    std::size_t gapCount = 0;
    std::size_t handsNear = 0;
    std::size_t skipped = 0;
    std::size_t compared = 0;
    std::size_t otherFirst = 0;
    std::size_t farRouted = 0;
    std::size_t farPicked = 0;  // PT4: far builds with a move's rate
    std::size_t farTaken = 0;
    std::size_t farLeft = 0;
    std::size_t farUnpriced = 0;
    std::size_t shorter = 0;  // PT4: stops whose walk there and on is shorter than the walk straight on
    for (std::size_t w = 0; w < ROUTE_WORLDS; ++w)
    {
        Routed const r = GenerateRoute(gen);
        World world;
        if (!Plant(r.p, world).empty())
        {
            ++skipped;
            continue;
        }
        NodeRoute::Ask const ask = AskOf(r);
        float const bound = ask.boundMinutes * SECONDS_PER_MINUTE;
        Counted counted{&world.graph};
        NodeRoute::Plan const plan =
            NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, ask, counted.Search());
        std::string const text = RouteText(plan);
        routes += plan.stops.empty() ? 0 : 1;
        stops += plan.stops.size();
        several += plan.stops.size() > 1 ? 1 : 0;
        gapCount += plan.unreached.size();
        std::size_t const steps = plan.searches + plan.remembered;
        searches.Note(plan.searches == counted.calls && steps <= 1 + Route::FIRST_STOPS * (ask.maxStops - 1) &&
                          steps >= std::max<std::size_t>(plan.stops.size(), 1),
                      w, text);

        std::vector<NodeTargetRow> const reversed(r.p.rows.rbegin(), r.p.rows.rend());
        NodeTargets const again = TargetsOf(r.p, reversed, r.p.spawns);
        same.Note(RouteText(RouteOf(world, r.index, r.needs, ask)) == text &&
                      RouteText(RouteOf(world, r.index, r.needs, ask, &again)) == text,
                  w, "another route");

        // Questing-3 QT2: the far lane leaves the near route as it is; its routes begin at far nodes
        NodeRoute::Ask farAsk = ask;
        farAsk.farPlaces = 2;
        NodeRoute::Plan const withFar = RouteOf(world, r.index, r.needs, farAsk);
        {
            // Logic cost LG18: the old arm beside the new one; then a search asked for one listed node, whose look
            // reads the others unsettled: the offers count them (a logic error) and price none
            NodeRoute::Meter cutMeter;
            NodeRoute::Meter wholeMeter;
            NodeRoute::Ask cutAsk = farAsk;
            cutAsk.meter = &cutMeter;
            NodeRoute::Ask wholeAsk = farAsk;
            wholeAsk.meter = &wholeMeter;
            Counted cutCounted{&world.graph};
            Counted wholeCounted{&world.graph};
            wholeCounted.wideAll = true;
            NodeRoute::Plan const cutPlan =
                NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, cutAsk, cutCounted.Search());
            NodeRoute::Plan const wholePlan =
                NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, wholeAsk, wholeCounted.Search());
            wideSame.Note(SamePlan(cutPlan, wholePlan) && SamePlan(withFar, wholePlan) && cutMeter.unsearched == 0 &&
                              wholeMeter.unsearched == 0,
                          w, RouteText(cutPlan) + " against " + RouteText(wholePlan));
            wideExpandedCut += cutCounted.expanded;
            wideExpandedWhole += wholeCounted.expanded;
            wideCut += cutCounted.expanded < wholeCounted.expanded ? 1 : 0;
            // Logic cost LG19: the same build on four threads at once (each search's working memory its thread's
            // own, TravelRoute::SearchMemory) gives this thread's plan
            if (w % 10 == 0)
            {
                NodeRoute::Ask threadAsk = farAsk;
                threadAsk.meter = nullptr;
                std::array<std::optional<NodeRoute::Plan>, 4> built;
                std::vector<std::thread> threads;
                for (std::size_t t = 0; t < built.size(); ++t)
                    threads.emplace_back(
                        [&, t]
                        {
                            Counted own{&world.graph};
                            built[t] = NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, threadAsk,
                                                        own.Search());
                        });
                for (std::thread& thread : threads)
                    thread.join();
                bool alike = true;
                for (std::optional<NodeRoute::Plan> const& plan : built)
                    alike = alike && plan && SamePlan(*plan, cutPlan);
                threadSame.Note(alike, w, RouteText(cutPlan));
            }
            NodeRoute::Meter oneMeter;
            NodeRoute::Ask oneAsk = farAsk;
            oneAsk.meter = &oneMeter;
            Counted oneCounted{&world.graph};
            oneCounted.wantedKept = 1;
            NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, oneAsk, oneCounted.Search());
            unsearchedReads += oneMeter.unsearched;
        }
        farSame.Note(RouteText(withFar) == text && withFar.tie == plan.tie && plan.farRoutes.empty(), w,
                     RouteText(withFar));
        farRouted += withFar.farRoutes.size();
        bool farOk = withFar.farRoutes.size() <= farAsk.farPlaces;
        std::set<std::uint32_t> farFirsts;
        for (NodeRoute::Plan const& far : withFar.farRoutes)
        {
            farOk = farOk && !far.stops.empty() && far.stops.size() <= ask.maxStops;
            if (!farOk)
                break;
            QuestOrder const& head = far.stops.front().order;
            float const trip = head.walkMinutes;
            farOk = farOk && farFirsts.insert(head.node).second &&
                    (head.mapId != ask.mapId || trip * SECONDS_PER_MINUTE > bound);
            float begun = 0.0f;
            for (std::size_t k = 0; k < far.stops.size(); ++k)
            {
                QuestOrder const& order = far.stops[k].order;
                if (k)
                    farOk = farOk && order.mapId == head.mapId && order.walkMinutes * SECONDS_PER_MINUTE <= bound &&
                            begun < trip + ask.horizonMinutes;
                begun += order.walkMinutes + order.pricedMinutes;
            }
        }
        farRoutes.Note(farOk, w, RouteText(withFar));

        // The route, replayed with the log as the plan expects it to be (below), and what the log's takes open
        Route::Ask advance;
        advance.team = ask.team;
        advance.pricing = ask.pricing;
        advance.groupSize = ask.groupSize;
        advance.givenUp = ask.givenUp;

        // Planner-2 PT4 (PT.1): the picked far route's hand-ins before its trip at the far route's own rate after
        // arrival, a tiny one, an enormous one and no move; replayed with the harness's unbounded searches. At the
        // route's bound and at a quarter of it, which makes more places far
        Place const botAt{ask.mapId, ask.x, ask.y, ask.z};
        for (auto const& [share, scale] : {std::pair{1.0f, 1.0f}, std::pair{0.25f, 1.0f}, std::pair{0.25f, 0.4f}})
        {
            NodeRoute::Ask shareAsk = farAsk;
            shareAsk.boundMinutes = ask.boundMinutes * share;
            Counted plainCounted{&world.graph, 0, false, scale, botAt};
            NodeRoute::Plan const withFar =
                NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, shareAsk, plainCounted.Search());
            Counted plainWhole{&world.graph, 0, false, scale, botAt};
            plainWhole.wideAll = true;
            wideSame.Note(SamePlan(withFar, NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, shareAsk,
                                                             plainWhole.Search())),
                          w, "at a share of the bound: " + RouteText(withFar));
            wideExpandedCut += plainCounted.expanded;
            wideExpandedWhole += plainWhole.expanded;
            if (withFar.farRoutes.empty())
                continue;
            std::string const text = RouteText(withFar);
            std::size_t const pick = w % withFar.farRoutes.size();
            QuestOrder const& head = withFar.farRoutes[pick].stops.front().order;
            std::uint32_t const farIndex = world.graph.IndexOfId(head.node);
            float const trip = head.walkMinutes;
            float const stayed = withFar.farRoutes[pick].minutes - trip;
            float const own =
                stayed > 0.0f && withFar.farRoutes[pick].worth > 0.0f ? withFar.farRoutes[pick].worth / stayed : 1.0f;
            bool const anyHandIn = std::any_of(r.needs.begin(), r.needs.end(),
                                               [](Need const& need) { return need.kind == NeedKind::HandIn; });
            std::map<std::uint32_t, TravelRoute::NodeCosts> searchedAt;  // by node id; 0: the bot
            float const onScale = scale;
            auto const costsOf = [&searchedAt, &world, onScale](std::uint32_t node,
                                                                Place const& at) -> TravelRoute::NodeCosts const&
            {
                auto found = searchedAt.find(node);
                if (found == searchedAt.end())
                {
                    TravelRoute::NodeCosts costs = CostsAt(world.graph, at, TravelRoute::UNREACHED);
                    for (float& seconds : costs.seconds)
                        seconds = node && std::isfinite(seconds) ? seconds * onScale : seconds;
                    found = searchedAt.emplace(node, std::move(costs)).first;
                }
                return found->second;
            };
            auto const secondsOf = [](TravelRoute::NodeCosts const& costs, std::uint32_t index)
            { return index < costs.seconds.size() ? costs.seconds[index] : TravelRoute::UNREACHED; };
            float const floorStay = std::min(Route::STAY_FLOOR_MINUTES, ask.stayMinutes);
            // The harness's enders: each node of the bot's map the bot reaches, neither shut, deadly nor the far
            // place, with the hand-in credits of its stay alone (also of quests the far route hands in after the place)
            struct Ender
            {
                std::uint32_t node{0};
                std::uint32_t index{0};
                Place at;
                std::vector<NodeRoute::NeedCredits> handIns;
            };
            std::vector<Ender> enders;
            TravelRoute::NodeCosts const& wide = costsOf(0, botAt);
            for (Planting::At const& node : r.p.nodes)
            {
                std::uint32_t const index = world.graph.IndexOfId(node.id);
                if (node.map != ask.mapId || node.id == head.node ||
                    !(secondsOf(wide, index) < TravelRoute::UNREACHED) || Holds(ask.shutNodes, node.id) ||
                    Deadly(ask.deadly, {node.map, node.x, node.y, node.z}, ask.level, ask.team))
                    continue;
                NodeRoute::Offer const offer = NodeRoute::OfferAlone(*world.targets, r.needs, node.id, ask.stayMinutes,
                                                                     Holds(ask.dryNodes, node.id));
                Ender ender{node.id, index, {node.map, node.x, node.y, node.z}, {}};
                for (NodeRoute::NeedCredits const& one : offer.needs)
                    if (one.need < r.needs.size() && r.needs[one.need].kind == NeedKind::HandIn && one.credits > 0.0f)
                        ender.handIns.push_back(one);
                if (!ender.handIns.empty())
                    enders.push_back(std::move(ender));
            }
            for (float const perMinute : {own, 1.0e-4f, 1.0e6f, 0.0f})
            {
                NodeRoute::FarRater const rater =
                    [pick, perMinute](std::span<NodeRoute::Plan const> routes) -> std::optional<NodeRoute::FarRate>
                {
                    if (!(perMinute > 0.0f) || pick >= routes.size())
                        return std::nullopt;
                    return NodeRoute::FarRate{pick, perMinute};
                };
                NodeRoute::Ask stopAsk = shareAsk;
                stopAsk.farRate = &rater;
                Counted stopCounted{&world.graph, 0, false, scale, botAt};
                NodeRoute::Plan const withStops =
                    NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, stopAsk, stopCounted.Search());
                bool alike = RouteText(withStops) == text && withStops.tie == withFar.tie &&
                             withStops.farRoutes.size() == withFar.farRoutes.size();
                for (std::size_t k = 0; alike && k < withStops.farRoutes.size(); ++k)
                    alike = RouteText(withStops.farRoutes[k]) == RouteText(withFar.farRoutes[k]) &&
                            (k == pick ||
                             (withStops.farRoutes[k].handIns.empty() && withStops.farRoutes[k].handInStops.empty()));
                farStopsNear.Note(alike, w, "rate " + std::to_string(perMinute));
                if (!alike)
                    continue;
                NodeRoute::Plan const& far = withStops.farRoutes[pick];
                if (!(perMinute > 0.0f) || !anyHandIn)
                    farStopsNone.Note(far.handIns.empty() && far.handInStops.empty() && !far.handInSearches, w,
                                      std::to_string(far.handIns.size()) + " hand-ins");
                if (!(perMinute > 0.0f))
                    continue;
                ++farPicked;
                farStopsEnd.Note(far.handInStops.size() <= NodeRoute::MAX_FAR_HAND_IN_SEARCHES &&
                                     far.handInSearches <= NodeRoute::MAX_FAR_HAND_IN_SEARCHES &&
                                     stopCounted.calls == plainCounted.calls + far.handInSearches,
                                 w,
                                 std::to_string(far.handInStops.size()) + " stops, " +
                                     std::to_string(far.handInSearches) + " searches");
                // Each stop replayed from the one before
                Place from = botAt;
                std::uint32_t fromNode = 0;
                std::set<std::uint32_t> takenQuests;
                std::size_t entry = 0;
                bool paid = true;
                std::string why;
                for (QuestOrder const& order : far.handInStops)
                {
                    TravelRoute::NodeCosts const& fromCosts = costsOf(fromNode, from);
                    Place const at{order.mapId, order.x, order.y, order.z};
                    float const to = secondsOf(fromCosts, world.graph.IndexOfId(order.node));
                    float const on = secondsOf(costsOf(order.node, at), farIndex);
                    float const straight = secondsOf(fromCosts, farIndex);
                    float const added = std::max(to + on - straight, 0.0f) / SECONDS_PER_MINUTE + order.pricedMinutes;
                    float worth = 0.0f;
                    for (QuestOrderNeed const& one : order.expected)
                    {
                        auto const need = std::find_if(r.needs.begin(), r.needs.end(), [&one](Need const& n)
                                                       { return n.quest == one.quest && n.kind == NeedKind::HandIn; });
                        worth += need == r.needs.end() ? 0.0f : need->worthPerCredit * static_cast<float>(one.credits);
                        takenQuests.insert(one.quest);
                        paid = paid && entry < far.handIns.size() && far.handIns[entry].taken &&
                               far.handIns[entry].quest == one.quest && far.handIns[entry].node == order.node &&
                               std::fabs(far.handIns[entry].minutes - added) <= 1e-3f * std::max(added, 1.0f) &&
                               far.handIns[entry].minutes >= order.pricedMinutes - 1e-6f;
                        shorter += to + on < straight ? 1 : 0;
                        ++entry;
                    }
                    paid = paid && order.word == QuestOrderWord::HandIn && std::isfinite(added) &&
                           order.pricedMinutes >= floorStay - 1e-6f && worth >= perMinute * added * (1.0f - 1e-3f) &&
                           std::fabs(order.walkMinutes - to / SECONDS_PER_MINUTE) <=
                               1e-3f * std::max(order.walkMinutes, 1.0f);
                    if (!paid && why.empty())
                        why = "stop " + std::to_string(order.node) + " worth " + std::to_string(worth) + " adds " +
                              std::to_string(added) + " at " + std::to_string(perMinute);
                    from = at;
                    fromNode = order.node;
                }
                farStopsPay.Note(paid, w, why);
                farTaken += far.handInStops.size();
                // From the last stop: no ender's hand-ins left pay, unless one of the quest's enders went unpriced
                TravelRoute::NodeCosts const& last = costsOf(fromNode, from);
                std::set<std::uint32_t> listed;
                for (FarHandIn const& one : far.handIns)
                {
                    listed.insert(one.quest);
                    farLeft += one.taken ? 0 : 1;
                    farUnpriced += one.unpriced ? 1 : 0;
                }
                bool leftOk = true;
                bool everyOk = true;
                for (Ender const& ender : enders)
                {
                    float worth = 0.0f;
                    float seconds = 0.0f;
                    bool any = false;
                    bool unpriced = false;
                    for (NodeRoute::NeedCredits const& one : ender.handIns)
                    {
                        Need const& need = r.needs[one.need];
                        if (takenQuests.count(need.quest))
                            continue;
                        any = true;
                        worth += one.credits * need.worthPerCredit;
                        seconds += one.credits * need.seconds;
                        leftOk = leftOk && listed.count(need.quest);
                        unpriced =
                            unpriced || std::any_of(far.handIns.begin(), far.handIns.end(), [&need](FarHandIn const& h)
                                                    { return h.quest == need.quest && h.unpriced; });
                    }
                    float const to = secondsOf(last, ender.index);
                    float const on = secondsOf(costsOf(ender.node, ender.at), farIndex);
                    if (!any || !std::isfinite(to) || !std::isfinite(on))
                        continue;
                    float const stay = std::min(ask.stayMinutes, std::max(floorStay, seconds / SECONDS_PER_MINUTE));
                    float const added = std::max(to + on - secondsOf(last, farIndex), 0.0f) / SECONDS_PER_MINUTE + stay;
                    bool const pays = worth > perMinute * added * (1.0f + 1e-3f);
                    leftOk = leftOk && (!pays || unpriced);
                    everyOk = everyOk && (unpriced || perMinute > 1.0e-3f);
                }
                farStopsLeft.Note(leftOk, w, std::to_string(far.handIns.size()) + " hand-ins");
                if (perMinute > 1.0e5f)
                    farStopsRate.Note(far.handInStops.empty(), w, "a stop at an enormous rate");
                else if (perMinute < 1.0e-3f)
                    farStopsRate.Note(everyOk, w, "an ender left at a tiny rate");
            }
        }

        // Reach, the giver and the ender at place: asked of each node offered alone with the harness's own rules
        TravelRoute::NodeCosts const fromBot = CostsAt(world.graph, {ask.mapId, ask.x, ask.y, ask.z}, bound);
        std::vector<Need> const startAhead = NodeRoute::Detail::AheadNeeds(r.index, advance, r.needs);
        bool inReach = false;
        bool handNear = false;
        for (Planting::At const& node : r.p.nodes)
        {
            std::uint32_t const index = world.graph.IndexOfId(node.id);
            if (node.map != ask.mapId || index >= fromBot.seconds.size())
                continue;
            float const seconds = fromBot.seconds[index];
            if (!(seconds < TravelRoute::UNREACHED) || seconds > bound || Holds(ask.shutNodes, node.id) ||
                Deadly(ask.deadly, {node.map, node.x, node.y, node.z}, ask.level, ask.team))
                continue;
            HarnessStay const stay = StayOf(world, r.index, advance, ask, r.needs, node.id);
            if (!(stay.offer.worth > 0.0f) &&
                !(stay.offer.takes && AheadValue(world, r.p, ask, stay, startAhead, node.id, fromBot, {}) > 0.0f))
                continue;
            inReach = true;
            handNear =
                handNear ||
                (seconds <= AT_PLACE_SECONDS &&
                 std::any_of(stay.offer.needs.begin(), stay.offer.needs.end(), [&r](NodeRoute::NeedCredits const& one)
                             { return one.need < r.needs.size() && r.needs[one.need].kind == NeedKind::HandIn; }));
        }
        reach.Note(inReach == !plan.stops.empty(), w, inReach ? "an empty route" : "a route from nothing");
        if (r.log.empty() && inReach)
        {
            // Questing-4 QU39 (QU.32): a field order when the take's stay works what it opens there
            QuestOrder const* first = plan.stops.empty() ? nullptr : &plan.stops.front().order;
            giver.Note(first && std::any_of(first->expected.begin(), first->expected.end(),
                                            [](QuestOrderNeed const& need) { return need.objective == TAKE; }),
                       w, "no take first");
        }
        if (handNear)
        {
            ++handsNear;
            QuestOrder const* first = plan.stops.empty() ? nullptr : &plan.stops.front().order;
            atHand.Note(first &&
                            std::any_of(first->expected.begin(), first->expected.end(),
                                        [](QuestOrderNeed const& need) { return need.objective == HAND_IN; }) &&
                            first->walkMinutes * SECONDS_PER_MINUTE <= AT_PLACE_SECONDS * (1.0f + SLACK),
                        w, "no hand-in first");
        }

        Route::Log log{r.needs};
        Place at{ask.mapId, ask.x, ask.y, ask.z};
        float worth = 0.0f;
        float minutes = 0.0f;
        std::uint32_t bestFirst = 0;
        std::set<std::uint32_t> seen;
        for (std::size_t k = 0; k < plan.stops.size(); ++k)
        {
            Route::Stop const& stop = plan.stops[k];
            QuestOrder const& order = stop.order;
            std::string const where = "stop " + std::to_string(k);
            (order.word == QuestOrderWord::Field ? fieldOrders : handInOrders) += 1;
            Planting::At const* node = r.p.Find(order.node);
            HarnessStay const here = StayOf(world, r.index, advance, ask, log.needs, order.node);
            NodeRoute::Offer const& offer = here.offer;
            joinedStays += here.needs.size() > log.needs.size() ? 1 : 0;
            bool isWork = node && node->map == ask.mapId && order.x == node->x && order.y == node->y &&
                          order.z == node->z && order.word != QuestOrderWord::Way && order.end == QuestOrderEnd::Done &&
                          !order.expected.empty() && (stop.worth > 0.0f || offer.takes) && order.minutes > 0.0f &&
                          order.mapId == ask.mapId && order.cell == FieldCellKeyAt(order.mapId, order.x, order.y) &&
                          Near(stop.worth, offer.worth) && Near(order.pricedMinutes, offer.pricedMinutes);
            bool atNpc = true;
            bool later = false;
            for (QuestOrderNeed const& expected : order.expected)
            {
                std::optional<std::uint32_t> const open = OpenNeed(here.needs, expected.quest, expected.objective);
                isWork = isWork && open && expected.credits <= here.needs[*open].left && CreditsOf(offer, *open) > 0.0f;
                atNpc = atNpc && (expected.objective == HAND_IN || expected.objective == TAKE);
                later = later || (open && *open >= r.needs.size());
            }
            projected += later ? 1 : 0;
            work.Note(isWork && (order.word == QuestOrderWord::HandIn) == atNpc, w, where);
            shut.Note(!GoalApply::Remembered(r.memory, order) && (!Holds(ask.dryNodes, order.node) || atNpc), w, where);
            nodes.Note(seen.insert(order.node).second, w, where);
            TravelRoute::NodeCosts const costs = CostsAt(world.graph, at, bound);
            std::uint32_t const index = node ? world.graph.IndexOfId(node->id) : TravelGraph::NO_NODE;
            float const seconds = index < costs.seconds.size() ? costs.seconds[index] : TravelRoute::UNREACHED;
            bounds.Note(minutes < ask.horizonMinutes && k < ask.maxStops && seconds <= bound &&
                            Near(order.walkMinutes, static_cast<double>(seconds) / SECONDS_PER_MINUTE),
                        w, where);
            // The harness's own choices: every node the route has not used, asked alone with the log as it then is
            std::vector<Need> const ahead = NodeRoute::Detail::AheadNeeds(r.index, advance, log.needs);
            std::set<std::uint32_t> usedBefore = seen;
            usedBefore.erase(order.node);
            std::vector<std::pair<float, std::uint32_t>> rivals;  // the value and the node
            std::uint32_t inHand = 0;
            float inHandValue = 0.0f;
            for (Planting::At const& rival : r.p.nodes)
            {
                std::uint32_t const rivalIndex = world.graph.IndexOfId(rival.id);
                if (rival.map != ask.mapId || rivalIndex >= costs.seconds.size() ||
                    (rival.id != order.node && seen.count(rival.id)))
                    continue;
                float const rivalSeconds = costs.seconds[rivalIndex];
                if (!(rivalSeconds < TravelRoute::UNREACHED) || rivalSeconds > bound ||
                    Holds(ask.shutNodes, rival.id) ||
                    Deadly(ask.deadly, {rival.map, rival.x, rival.y, rival.z}, ask.level, ask.team))
                    continue;
                HarnessStay const rivalStay = StayOf(world, r.index, advance, ask, log.needs, rival.id);
                NodeRoute::Offer const& rivalOffer = rivalStay.offer;
                float const value = std::max(
                    Route::StopValue(rivalOffer.worth, rivalSeconds / SECONDS_PER_MINUTE, rivalOffer.pricedMinutes),
                    rivalOffer.takes ? AheadValue(world, r.p, ask, rivalStay, ahead, rival.id, costs, usedBefore)
                                     : 0.0f);
                if (!(value > 0.0f))
                    continue;
                rivals.emplace_back(value, rival.id);
                bool const handsIn = std::any_of(
                    rivalOffer.needs.begin(), rivalOffer.needs.end(), [&log](NodeRoute::NeedCredits const& one)
                    { return one.need < log.needs.size() && log.needs[one.need].kind == NeedKind::HandIn; });
                if (!k && handsIn && rivalSeconds <= AT_PLACE_SECONDS &&
                    (!inHand || value > inHandValue || (value == inHandValue && rival.id < inHand)))
                {
                    inHand = rival.id;
                    inHandValue = value;
                }
            }
            std::sort(rivals.begin(), rivals.end(),
                      [](std::pair<float, std::uint32_t> const& a, std::pair<float, std::uint32_t> const& b)
                      { return a.first != b.first ? a.first > b.first : a.second < b.second; });
            std::uint32_t const top = inHand ? inHand : rivals.empty() ? 0 : rivals.front().second;
            bool chosen = top == order.node;
            for (std::size_t i = 1; !k && !inHand && i < rivals.size() && i < Route::FIRST_STOPS; ++i)
                chosen = chosen || rivals[i].second == order.node;
            best.Note(chosen, w, where + ": the harness's best is node " + std::to_string(top) + ": " + text);
            if (!k)
                bestFirst = top;
            worth += stop.worth;
            minutes += order.walkMinutes + order.pricedMinutes;
            float const floor = std::min(Route::STAY_FLOOR_MINUTES, ask.stayMinutes);
            bool const stay = order.minutes <= ask.stayMinutes && order.pricedMinutes >= floor &&
                              order.pricedMinutes <= order.minutes &&
                              (atNpc ? order.pricedMinutes == order.minutes : order.minutes == ask.stayMinutes);
            sums.Note(stay && Near(order.worthPerMinute, stop.worth / order.pricedMinutes) &&
                          order.allowanceYards == ask.allowanceYards &&
                          Near(Route::StopValue(stop.worth, order.walkMinutes, order.pricedMinutes),
                               stop.worth / (order.walkMinutes + order.pricedMinutes)),
                      w, where);

            NodeRoute::Plan farther = plan;
            float const extra = gen.Real(0.05f, 5.0f);
            farther.stops[k].order.walkMinutes += extra;
            NodeRoute::Price(farther);
            longer.Note(NodeRoute::WorthPerMinute(farther) <= NodeRoute::WorthPerMinute(plan) &&
                            Route::StopValue(stop.worth, order.walkMinutes + extra, order.pricedMinutes) <=
                                Route::StopValue(stop.worth, order.walkMinutes, order.pricedMinutes),
                        w, where);

            Route::Advance(r.index, advance, log, order);
            at = {ask.mapId, order.x, order.y, order.z};
        }
        sums.Note(Near(plan.worth, worth) && Near(plan.minutes, minutes) &&
                      Near(NodeRoute::WorthPerMinute(plan), minutes > 0.0f ? worth / minutes : 0.0f),
                  w, "the totals");

        // The end: before the horizon and the stop limit only when no node the route has not used offers anything
        bool offered = false;
        if (plan.stops.size() < ask.maxStops && minutes < ask.horizonMinutes)
        {
            TravelRoute::NodeCosts const costs = CostsAt(world.graph, at, bound);
            std::vector<Need> const endAhead = NodeRoute::Detail::AheadNeeds(r.index, advance, log.needs);
            for (Planting::At const& rival : r.p.nodes)
            {
                std::uint32_t const rivalIndex = world.graph.IndexOfId(rival.id);
                if (rival.map != ask.mapId || rivalIndex >= costs.seconds.size() || seen.count(rival.id))
                    continue;
                float const rivalSeconds = costs.seconds[rivalIndex];
                if (!(rivalSeconds < TravelRoute::UNREACHED) || rivalSeconds > bound ||
                    Holds(ask.shutNodes, rival.id) ||
                    Deadly(ask.deadly, {rival.map, rival.x, rival.y, rival.z}, ask.level, ask.team))
                    continue;
                HarnessStay const rivalStay = StayOf(world, r.index, advance, ask, log.needs, rival.id);
                offered = offered || rivalStay.offer.worth > 0.0f ||
                          (rivalStay.offer.takes &&
                           AheadValue(world, r.p, ask, rivalStay, endAhead, rival.id, costs, seen) > 0.0f);
            }
        }
        ends.Note(!offered, w, "a node left with an offer: " + text);

        // Remembering each stop's node and one more, dry or shut: no order the memory keeps out
        std::vector<std::uint32_t> toRemember;
        for (Route::Stop const& stop : plan.stops)
            toRemember.push_back(stop.order.node);
        toRemember.push_back(r.p.nodes[gen.Int(0, static_cast<int>(r.p.nodes.size()) - 1)].id);
        for (std::uint32_t const node : toRemember)
        {
            NodeMemory memory = r.memory;
            (gen.Chance(0.5f) ? memory.dry : memory.shut).push_back(node);
            SortMemory(memory);
            NodeRoute::Ask rememberedAsk = ask;
            rememberedAsk.dryNodes = memory.dry;
            rememberedAsk.shutNodes = memory.shut;
            NodeRoute::Plan const other = RouteOf(world, r.index, r.needs, rememberedAsk);
            closing.Note(std::none_of(other.stops.begin(), other.stops.end(), [&memory](Route::Stop const& stop)
                                      { return GoalApply::Remembered(memory, stop.order); }),
                         w, "an order at a remembered node");
        }

        // The build that remembers no search
        NodeRoute::Ask every = ask;
        every.rememberSearches = false;
        Counted all{&world.graph};
        NodeRoute::Plan const apart =
            NodeRoute::Build(world.graph, *world.targets, r.index, r.needs, every, all.Search());
        memo.Note(RouteText(apart) == text && apart.remembered == 0 && apart.searches == steps && all.calls == steps, w,
                  "another route: " + RouteText(apart));

        // One first stop
        NodeRoute::Ask one = ask;
        one.firstStops = 1;
        NodeRoute::Plan const alone = RouteOf(world, r.index, r.needs, one);
        single.Note(alone.stops.empty() == plan.stops.empty() &&
                        (alone.stops.empty() || alone.stops.front().order.node == bestFirst),
                    w, "the harness's best is node " + std::to_string(bestFirst) + ": " + RouteText(alone));

        // The whole routes: the plan is one of them and no other has earned more at the common time
        std::vector<NodeRoute::Plan> const routes = WholeRoutes(world, r.index, r.needs, ask);
        NodeRoute::Meter meter;
        NodeRoute::ComparedRoutes printed;
        meter.compared = &printed;
        NodeRoute::Ask metered = ask;
        metered.meter = &meter;
        bool keptOk = RouteText(RouteOf(world, r.index, r.needs, metered)) == text;
        if (routes.size() > 1)
        {
            ++compared;
            float common = routes.front().minutes;
            for (NodeRoute::Plan const& route : routes)
                common = std::min(common, route.minutes);
            std::size_t taken = routes.size();
            for (std::size_t i = routes.size(); i-- > 0;)
                if (SameStops(routes[i], plan))
                    taken = i;
            bool most = taken < routes.size();
            for (std::size_t i = 0; most && i < routes.size(); ++i)
                most = AtLeast(Earned(routes[taken], common), Earned(routes[i], common));
            whole.Note(most, w, text);
            otherFirst += most && taken ? 1 : 0;
            keptOk = keptOk && printed.routes.size() == routes.size() && Near(printed.commonMinutes, common);
            for (std::size_t i = 0; keptOk && i < routes.size(); ++i)
                keptOk = printed.routes[i].node == routes[i].stops.front().order.node &&
                         Near(printed.routes[i].worthAtCommon, Earned(routes[i], common)) &&
                         Near(printed.routes[i].minutes, routes[i].minutes) && printed.routes[i].taken == (i == taken);
        }
        else
            keptOk = keptOk && printed.routes.size() == (plan.stops.empty() ? 0u : 1u) &&
                     (plan.stops.empty() ||
                      (printed.routes[0].taken && printed.routes[0].node == plan.stops.front().order.node));
        kept.Note(keptOk, w, text);

        // The tie at the route's margin
        NodeRoute::Ask tiedAsk = ask;
        tiedAsk.tieMargin = NodeRoute::TIE_MARGIN;
        NodeRoute::Plan const withTie = RouteOf(world, r.index, r.needs, tiedAsk);
        std::vector<std::pair<float, std::uint32_t>> byValue;
        std::vector<NodeRoute::Plan> const tiedRoutes = WholeRoutes(world, r.index, r.needs, tiedAsk, &byValue);
        bool tiedOk = true;
        if (tiedRoutes.empty())
            tiedOk = RouteText(withTie) == text && withTie.tie == NodeRoute::TieWord::None;
        else
        {
            float common = tiedRoutes.front().minutes;
            for (NodeRoute::Plan const& route : tiedRoutes)
                common = std::min(common, route.minutes);
            std::size_t taken = tiedRoutes.size();
            std::size_t most = 0;
            float mostEarned = 0.0f;
            for (std::size_t i = tiedRoutes.size(); i-- > 0;)
                taken = SameStops(tiedRoutes[i], withTie) ? i : taken;
            for (std::size_t i = 0; i < tiedRoutes.size(); ++i)
            {
                float const earned = NodeRoute::WorthAt(tiedRoutes[i], common);
                if (!i || earned > mostEarned)
                {
                    most = i;
                    mostEarned = earned;
                }
            }
            // Questing-4 QU39 (QU.33): every route within the margin is compared, whatever its first stop
            tiedOk =
                taken < tiedRoutes.size() && AtLeast(Earned(tiedRoutes[taken], common),
                                                     (1.0f - NodeRoute::TIE_MARGIN) * Earned(tiedRoutes[most], common));
            std::uint32_t const firstNode = withTie.stops.empty() ? 0 : withTie.stops.front().order.node;
            std::size_t rank = byValue.size();
            for (std::size_t i = 0; i < byValue.size(); ++i)
                rank = byValue[i].second == firstNode ? i : rank;
            bool const broughtIn = rank >= std::min(byValue.size(), Route::FIRST_STOPS);
            tiedOk = tiedOk && rank < byValue.size() &&
                     (!broughtIn || AtLeast(byValue[rank].first, (1.0f - NodeRoute::TIE_MARGIN) * byValue[0].first));
            tiedOk = tiedOk && (withTie.tie != NodeRoute::TieWord::None) == (taken != most || broughtIn);
        }
        tied.Note(tiedOk, w, TieText(withTie));
        tiedFirst += withTie.tie != NodeRoute::TieWord::None ? 1 : 0;

        // Questing-3 QT37 (QT.25): the stop under way, a choice after the best by value picked by the world's number
        std::vector<UnderWay> byStop;
        WholeRoutes(world, r.index, r.needs, tiedAsk, nullptr, &byStop);
        if (byStop.size() > 1)
        {
            NodeRoute::Ask keyAsk = tiedAsk;
            keyAsk.underWay = byStop[1 + w % std::min<std::size_t>(byStop.size() - 1, Route::FIRST_STOPS + 1)];
            NodeRoute::Plan const keyed = RouteOf(world, r.index, r.needs, keyAsk);
            std::vector<NodeRoute::TieKey> keys;
            std::vector<NodeRoute::Plan> const keyRoutes =
                WholeRoutes(world, r.index, r.needs, keyAsk, nullptr, nullptr, &keys);
            bool const keyKept = !keyed.stops.empty() && keyed.stops.front().order.node == keyAsk.underWay.node &&
                                 keyed.stops.front().order.word == keyAsk.underWay.word;
            bool const atHandFirst =
                keyRoutes.empty() ||
                std::any_of(keys.begin(), keys.end(), [](NodeRoute::TieKey const& key) { return key.atHand; });
            std::size_t const begun = static_cast<std::size_t>(
                std::find_if(keys.begin(), keys.end(), [](NodeRoute::TieKey const& key) { return key.underWay; }) -
                keys.begin());
            bool outEarned = false;
            if (begun < keyRoutes.size())
            {
                float common = keyRoutes.front().minutes;
                float most = 0.0f;
                for (NodeRoute::Plan const& route : keyRoutes)
                    common = std::min(common, route.minutes);
                for (NodeRoute::Plan const& route : keyRoutes)
                    most = std::max(most, Earned(route, common));
                // Planner-4 PW7: the build ties routes only when the best earns something at the common time; when
                // every first stop's route earns nothing by then (world 264: three worthless hand-ins) the value
                // order stands and the stop under way has no claim
                outEarned =
                    !(most > 0.0f) || !AtLeast(Earned(keyRoutes[begun], common), (1.0f - NodeRoute::TIE_MARGIN) * most);
            }
            NodeRoute::Ask zeroAsk = keyAsk;
            zeroAsk.tieMargin = 0.0f;
            bool const zeroSame = RouteText(RouteOf(world, r.index, r.needs, zeroAsk)) == text;
            underWay.Note(zeroSame && (keyKept || atHandFirst || begun >= keyRoutes.size() || outEarned), w,
                          TieText(keyed));
            underWayKept += keyKept ? 1 : 0;
        }
        std::vector<UnderWay> closedStops;
        for (std::uint32_t const node : r.memory.dry)
            closedStops.push_back({QuestOrderWord::Field, node});
        for (std::uint32_t const node : r.memory.shut)
        {
            closedStops.push_back({QuestOrderWord::Field, node});
            closedStops.push_back({QuestOrderWord::HandIn, node});
        }
        for (UnderWay const& closed : closedStops)
        {
            NodeRoute::Ask closedAsk = tiedAsk;
            closedAsk.underWay = closed;
            NodeRoute::Plan const closedPlan = RouteOf(world, r.index, r.needs, closedAsk);
            underWayClosed.Note(RouteText(closedPlan) == RouteText(withTie) && closedPlan.tie == withTie.tie, w,
                                TieText(closedPlan));
        }

        // The gap, from the planting's rows
        std::vector<std::pair<std::uint32_t, std::uint32_t>> expectedGaps;
        for (Need const& need : r.needs)
            if (need.left && !need.wide && HeldAt(r.p, need).empty())
                expectedGaps.emplace_back(need.quest, need.objective);
        std::sort(expectedGaps.begin(), expectedGaps.end());
        expectedGaps.erase(std::unique(expectedGaps.begin(), expectedGaps.end()), expectedGaps.end());
        std::vector<std::pair<std::uint32_t, std::uint32_t>> found;
        for (QuestOrderNeed const& gap : plan.unreached)
            found.emplace_back(gap.quest, gap.objective);
        std::sort(found.begin(), found.end());
        bool gapOk = std::adjacent_find(found.begin(), found.end()) == found.end() && found == expectedGaps;
        for (Route::Stop const& stop : plan.stops)
            for (QuestOrderNeed const& expected : stop.order.expected)
                gapOk = gapOk && !std::binary_search(expectedGaps.begin(), expectedGaps.end(),
                                                     std::make_pair(expected.quest, expected.objective));
        gaps.Note(gapOk, w, text);
    }
    std::printf(
        "routes: seed=%u worlds=%zu skipped=%zu routes=%zu stops=%zu (field %zu, hand_in %zu) several=%zu "
        "projected=%zu takes working at their node=%zu unreached=%zu hand-ins at place=%zu whole routes compared=%zu, "
        "another first stop than the best single one=%zu, first stops the tie decided=%zu, stops under way kept=%zu, "
        "far routes=%zu, far builds with a rate=%zu (hand-in stops before the trip %zu, of them shorter than the walk "
        "straight on %zu, hand-ins left %zu, unpriced %zu)\n",
        seed, ROUTE_WORLDS, skipped, routes, stops, fieldOrders, handInOrders, several, projected, joinedStays,
        gapCount, handsNear, compared, otherFirst, tiedFirst, underWayKept, farRouted, farPicked, farTaken, shorter,
        farLeft, farUnpriced);
    std::printf(
        "routes (logic cost LG18): wide search ended at its listed nodes: far builds %u, %llu of them "
        "ended before the whole search; nodes settled %llu, the whole search's %llu; reads of unsettled "
        "nodes with one node asked %llu\n",
        wideSame.checked, static_cast<unsigned long long>(wideCut), static_cast<unsigned long long>(wideExpandedCut),
        static_cast<unsigned long long>(wideExpandedWhole), static_cast<unsigned long long>(unsearchedReads));
    Check(
        wideExpandedCut <= wideExpandedWhole && unsearchedReads > 0,
        "route (logic cost LG18): the wide search ended at its listed nodes settles no more nodes than the whole one, "
        "and a look over a search not asked for its listed nodes reads them unsettled, counted");
    for (Invariant const* inv :
         {&work,           &shut,         &same,        &reach,       &giver,     &atHand,       &longer,
          &closing,        &nodes,        &ends,        &bounds,      &searches,  &best,         &sums,
          &memo,           &single,       &whole,       &kept,        &gaps,      &tied,         &underWay,
          &underWayClosed, &farSame,      &wideSame,    &threadSame,  &farRoutes, &farStopsNear, &farStopsNone,
          &farStopsPay,    &farStopsLeft, &farStopsEnd, &farStopsRate})
    {
        std::string what = inv->name;
        if (inv->broken)
            what += " (" + std::to_string(inv->broken) + " of " + std::to_string(inv->checked) + ", first in world " +
                    std::to_string(inv->firstWorld) + ": " + inv->firstWhat + ")";
        Check(inv->checked > 0 && !inv->broken, what);
    }
    Check(skipped * 10 < ROUTE_WORLDS && several > 0 && projected > 0 && fieldOrders > 0 && handInOrders > 0 &&
              gapCount > 0 && handsNear > 0 && compared > 0 && otherFirst > 0 && tiedFirst > 0 && farRouted > 0,
          "route: the generated worlds give routes of several stops, projected needs, both words, gaps, hand-ins "
          "at place, whole routes whose best begins at another stop than the best single one, first stops the "
          "tie decided and far routes");
    Check(farTaken > 0 && farLeft > 0 && shorter > 0,
          "far hand-ins: the generated worlds give hand-ins taken before a trip, some on a way shorter than the walk "
          "straight on, and left");
}

// --- Questing-4 QU48 (QU.36): the draw among equal new starts in the bot's zone

constexpr std::uint32_t DRAW_MARK = 851;  // an object that gives its node a zone
constexpr std::size_t DRAW_GUIDS = 20;
// The control group is the guids whose (guid / 10) % 100 is below the percent (QU49): 0-99 at 10 %, so the generated
// guids start past it
constexpr std::uint64_t DRAW_FIRST_GUID = 100;
constexpr std::array<float, 3> DRAW_MARGINS{0.2f, NodeRoute::DRAW_MARGIN, 0.5f};

std::uint32_t FirstNode(NodeRoute::Plan const& plan) { return plan.stops.empty() ? 0 : plan.stops.front().order.node; }

// The harness's own question: the order is work at hand (a credit that is no take within AT_PLACE_YARDS at run
// speed), the ask's stop under way, a quest with credits or a hand-in
bool Settled(QuestOrder const& order, std::vector<Need> const& needs, NodeRoute::Ask const& ask)
{
    if (ask.underWay.node && order.node == ask.underWay.node && order.word == ask.underWay.word)
        return true;
    float const speed = ask.runSpeed > 0.0f ? ask.runSpeed : QuestPlan::DEFAULT_RUN_SPEED;
    bool const inReach = order.walkMinutes * SECONDS_PER_MINUTE <= NodeRoute::AT_PLACE_YARDS / speed + 0.01f;
    for (QuestOrderNeed const& expected : order.expected)
    {
        if (expected.objective == ORDER_HAND_IN || (inReach && expected.objective != ORDER_TAKE))
            return true;
        for (Need const& need : needs)
            if (need.quest == expected.quest && need.workPerCredit > 0.0f && need.workLeft < QuestFields::WHOLE_WORK)
                return true;
    }
    return false;
}

// Questing-4 QU53 (QU.38): the search the route is given carries the bot's stone as the travel route's search does. A
// hand-in a quarter hour away on foot, at the bind, is priced at the stone's seconds while it is ready or cooling
// within the wait cap, and on foot above the cap or without a stone; from a later step's place too
void HearthWalks()
{
    Planting p;
    p.Node(1, 0.0f);
    p.Node(2, 6300.0f);  // 900 s on foot at RUN_SPEED
    p.Node(3, 3000.0f);
    p.Link(1, 3);
    p.Link(3, 2);
    World world;
    Check(Plant(p, world).empty(), "hearth walks: the graph plants");
    std::uint32_t const index = world.graph.IndexOfId(2);
    auto const price = [&](bool stone, std::uint32_t cooldownMs, std::uint32_t from)
    {
        TravelRoute::Snapshot bot;
        bot.runSpeed = RUN_SPEED;
        bot.hasHearthstone = stone;
        bot.hearth = {MAP_A, 6300.0f, 0.0f, 0.0f};
        bot.hearthCooldownMs = cooldownMs;
        NodeCostSearch const search = NodeSearch(world.graph, bot, RouteCostInputs{});
        return search(p.PlaceOf(from), BOUND_SECONDS, {}).seconds[index];
    };
    float const stone = TravelRoute::HEARTH_CAST_SECONDS + TravelRoute::HEARTH_WORTH_SECONDS;
    Check(Near(price(false, 0, 1), 900.0), "hearth walks: no stone, on foot");
    Check(Near(price(true, 0, 1), stone), "hearth walks: a ready stone is priced at its cast and worth");
    Check(Near(price(true, 120000, 1), stone + 120.0f), "hearth walks: a cooling stone adds its cooldown");
    Check(Near(price(true, TravelRoute::HEARTH_WAIT_CAP_MS + 1000, 1), 900.0),
          "hearth walks: above the wait cap, on foot");
    Check(Near(price(true, 0, 3), stone), "hearth walks: a later step's place is offered the stone too");
}

// Two equal new starts, the wolves (quest 101) at node 2 300 yd west of the bot at node 1 and the boars (quest 102)
// at node 3 300 yd east, all in zone 10: without a draw the lower node is the first stop; of two guids that draw the
// quests the other way round each takes its own, the one that moves says draw. At margin 0, for a bot of the control
// group, for a bot in another zone and with node 3 in another zone the first stop stays
void DrawSplits()
{
    std::uint64_t wolves = 0;
    std::uint64_t boars = 0;
    std::uint64_t control = 0;
    for (std::uint64_t guid = 0; guid < 100 && !control; ++guid)
        if (NodeRoute::InDrawControl(guid) && NodeRoute::DrawOf(guid, 101) < NodeRoute::DrawOf(guid, 102))
            control = guid;
    Check(NodeRoute::InDrawControl(0) && NodeRoute::InDrawControl(99) && !NodeRoute::InDrawControl(100) &&
              NodeRoute::InDrawControl(1000) && !NodeRoute::InDrawControl(1100) && !NodeRoute::InDrawControl(5, 0) &&
              NodeRoute::InDrawControl(5, 1) && NodeRoute::InDrawControl(999, 100) &&
              !NodeRoute::InDrawControl(100, 10) && NodeRoute::InDrawControl(100, 11),
          "draw: the control group is the guids with (guid / 10) % 100 below the percent");
    for (std::uint64_t guid = DRAW_FIRST_GUID; guid < 1000 && !(wolves && boars); ++guid)
        if (NodeRoute::DrawOf(guid, 101) > NodeRoute::DrawOf(guid, 102))
            wolves = wolves ? wolves : guid;
        else
            boars = boars ? boars : guid;
    Check(wolves && boars && control, "draw: among the first guids some draw the wolves, some the boars, some nothing");
    for (bool const otherZone : {false, true})
    {
        Fixed f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, -300.0f, 0.0f);
        f.p.Node(3, 300.0f, 0.0f);
        f.p.Link(1, 2);
        f.p.Link(1, 3);
        f.p.Spawns(2, WOLF, 8);
        f.p.Spawns(3, BOAR, 8);
        std::uint32_t const mark1 = f.p.Spawn(1, FieldKind::Object, DRAW_MARK);
        std::uint32_t const mark3 = f.p.Spawn(3, FieldKind::Object, DRAW_MARK);
        PlantFixed(f, "the draw's world");
        f.index = FixedIndex({MakeQuest(101, 100, {}), MakeQuest(102, 100, {})});
        f.needs = {KillNeed(101, WOLF, 8, 10.0f), KillNeed(102, BOAR, 8, 10.0f)};
        f.ask = RouteAsk(f.p.PlaceOf(1));
        QuestIndex zoneIndex;
        QuestPlace place;
        place.isObject = true;
        place.spawn = mark1;
        place.zoneId = 10;
        zoneIndex.places.push_back(place);
        place.spawn = mark3;
        place.zoneId = otherZone ? 20 : 10;
        zoneIndex.places.push_back(place);
        NodeZones const zones = NodeZones::Build(f.world.graph, *f.world.targets, zoneIndex);
        NodeRoute::Plan const plain = RouteOf(f);
        std::string const plainText = RouteText(plain);
        auto const drawn = [&f, &zones](std::uint64_t guid, float margin, std::uint32_t zone,
                                        std::uint32_t percent = NodeRoute::DRAW_CONTROL_PERCENT)
        {
            NodeRoute::Draw const draw{guid, zone, &zones, margin, percent};
            NodeRoute::Ask ask = f.ask;
            ask.draw = &draw;
            return RouteOf(f.world, f.index, f.needs, ask);
        };
        auto const stays = [&plainText](NodeRoute::Plan const& plan)
        { return RouteText(plan) == plainText && plan.tie == NodeRoute::TieWord::None; };
        std::string const what = otherZone ? " (node 3 in zone 20)" : "";
        Check(FirstNode(plain) == 2 && plain.tie == NodeRoute::TieWord::None,
              "draw: without a draw the lower node is the first stop" + what + ": " + TieText(plain));
        NodeRoute::Plan const toBoars = drawn(boars, NodeRoute::DRAW_MARGIN, 10);
        if (otherZone)
            Check(stays(toBoars), "draw: a stop in another zone is never drawn: " + TieText(toBoars));
        else
            Check(FirstNode(toBoars) == 3 && toBoars.tie == NodeRoute::TieWord::Draw,
                  "draw: the guid that draws the boars higher goes to node 3, by the draw: " + TieText(toBoars));
        Check(stays(drawn(wolves, NodeRoute::DRAW_MARGIN, 10)),
              "draw: the guid that draws the wolves higher keeps node 2, the route without the draw" + what);
        Check(stays(drawn(boars, 0.0f, 10)), "draw: at margin 0 the route is the one without the draw" + what);
        Check(stays(drawn(control, NodeRoute::DRAW_MARGIN, 10)),
              "draw: a bot of the control group keeps the route without the draw" + what);
        // the percent is the option's: a control guid draws at 0 %, a drawing guid is held at 100 %
        if (!otherZone)
        {
            NodeRoute::Plan const freed = drawn(control, NodeRoute::DRAW_MARGIN, 10, 0);
            Check(FirstNode(freed) == 3 && freed.tie == NodeRoute::TieWord::Draw,
                  "draw: at 0 % a guid of the former control group draws: " + TieText(freed));
            Check(stays(drawn(boars, NodeRoute::DRAW_MARGIN, 10, 100)),
                  "draw: at 100 % every guid is in the control group and keeps the route without the draw");
        }
        Check(stays(drawn(boars, NodeRoute::DRAW_MARGIN, 20)),
              "draw: a first stop outside the bot's zone is never replaced" + what);
    }
}

// Planner-8 PQ11: while the first stop is own-area work, the draw takes only own-area work: a kill of the boars worth
// 0.8 of the wolves (inside the draw's margin) outside the bot's area never replaces them, for any guid. Where the
// boars are in the bot's area too, or neither field is, the draw moves the bot as before
void DrawStaysInArea()
{
    std::uint64_t boars = 0;
    for (std::uint64_t guid = DRAW_FIRST_GUID; guid < 1000 && !boars; ++guid)
        if (!NodeRoute::InDrawControl(guid) && NodeRoute::DrawOf(guid, 102) > NodeRoute::DrawOf(guid, 101))
            boars = guid;
    Check(boars != 0, "draw: a drawing guid draws the boars");
    Fixed f;
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, -300.0f, 0.0f);
    f.p.Node(3, 300.0f, 0.0f);
    f.p.Link(1, 2);
    f.p.Link(1, 3);
    f.p.Spawns(2, WOLF, 8);
    f.p.Spawns(3, BOAR, 8);
    std::uint32_t const mark = f.p.Spawn(1, FieldKind::Object, DRAW_MARK);
    PlantFixed(f, "the draw's areas");
    f.index = FixedIndex({MakeQuest(101, 100, {}), MakeQuest(102, 100, {})});
    f.needs = {KillNeed(101, WOLF, 8, 10.0f), KillNeed(102, BOAR, 8, 8.0f)};
    f.ask = RouteAsk(f.p.PlaceOf(1));
    QuestIndex zoneIndex;
    QuestPlace place;
    place.isObject = true;
    place.spawn = mark;
    place.zoneId = 10;
    zoneIndex.places.push_back(place);
    NodeZones const zones = NodeZones::Build(f.world.graph, *f.world.targets, zoneIndex);
    Check(Near(ValueAt(f, 3), 0.8f * ValueAt(f, 2)), "draw: the boars are worth 0.8 of the wolves");
    struct
    {
        std::uint32_t wolves;
        std::uint32_t boars;
        bool stays;
        char const* what;
    } const cases[] = {{OWN_AREA, OTHER_AREA, true, "the wolves in the bot's area"},
                       {OWN_AREA, OWN_AREA, false, "both fields in the bot's area"},
                       {OTHER_AREA, OTHER_AREA, false, "no field in the bot's area"}};
    for (auto const& c : cases)
    {
        NodeZones const areas = AreasOf(f, {{2, c.wolves}, {3, c.boars}});
        NodeRoute::Ask ask = f.ask;
        ask.area = OWN_AREA;
        ask.areas = &areas;
        auto const drawn = [&f, &zones, &ask](std::uint64_t guid)
        {
            NodeRoute::Draw const draw{guid, 10, &zones};
            NodeRoute::Ask with = ask;
            with.draw = &draw;
            return RouteOf(f.world, f.index, f.needs, with);
        };
        std::string const what = std::string("draw: ") + c.what + ": ";
        NodeRoute::Plan const plain = RouteOf(f.world, f.index, f.needs, ask);
        Check(FirstNode(plain) == 2, what + "without a draw the wolves are the first stop: " + TieText(plain));
        if (c.stays)
        {
            std::uint64_t moved = 0;
            for (std::uint64_t guid = 1; guid < 1000; ++guid)
                moved += FirstNode(drawn(guid)) != 2;
            Check(moved == 0, what + "no guid is drawn away: " + std::to_string(moved) + " moved");
        }
        else
        {
            NodeRoute::Plan const toBoars = drawn(boars);
            Check(FirstNode(toBoars) == 3 && toBoars.tie == NodeRoute::TieWord::Draw,
                  what + "the draw moves to the boars: " + TieText(toBoars));
        }
    }
}

// The generated routes' worlds by their zones: map B zone 3, map A zone 1 west of x 0 and zone 2 east of it, by the
// spawns the nodes hold (NodeZones); the bot's by its point
std::uint32_t ZoneRule(std::uint32_t map, float x) { return map == MAP_B ? 3 : x < 0.0f ? 1 : 2; }

NodeZones ZonesOf(Planting const& p, World const& world)
{
    QuestIndex zoneIndex;
    for (FieldSpawn const& spawn : p.spawns)
    {
        QuestPlace place;
        place.spawn = spawn.guid;
        place.isObject = spawn.kind == FieldKind::Object;
        place.zoneId = ZoneRule(spawn.mapId, spawn.x);
        zoneIndex.places.push_back(place);
    }
    return NodeZones::Build(world.graph, *world.targets, zoneIndex);
}

// A search for a counterexample to the draw's rules over the generated routes' worlds (the same seed) at the route's
// tie margin, 20 guids at margins 0.2, 0.35 and 0.5, a third of them with a stop under way and a third with a log
// whose quests have no credits (the generated logs' are mostly begun, which the draw never moves): the draw never
// replaces a first stop at hand, under way, begun or a hand-in, nor one outside the bot's zone; the stop it draws
// starts something new in the bot's zone and is valued within the margin of the best; a route whose first stop it kept
// is the route without it; margin 0 and the control group change nothing
void GeneratedDraws(std::uint32_t seed)
{
    Gen gen{std::mt19937(seed ^ ROUTE_SALT)};
    Invariant settled{"draw: no first stop at hand, under way, begun or a hand-in is replaced"};
    Invariant zoned{"draw: no first stop outside the bot's zone is replaced and no stop outside it is drawn"};
    Invariant starts{"draw: the drawn stop starts something new and is valued within the draw's margin of the best"};
    Invariant kept{"draw: a route whose first stop the draw kept is the route without it; one it replaced says draw"};
    Invariant zero{"draw: at margin 0 and for a bot of the control group the route is the one without the draw"};
    std::size_t worlds = 0;
    std::size_t builds = 0;
    std::array<std::size_t, DRAW_MARGINS.size()> replaced{};
    std::size_t settledFirsts = 0;
    std::size_t outsideFirsts = 0;
    for (std::size_t w = 0; w < ROUTE_WORLDS; ++w)
    {
        Routed const r = GenerateRoute(gen);
        World world;
        if (!Plant(r.p, world).empty())
            continue;
        ++worlds;
        NodeZones const zones = ZonesOf(r.p, world);
        auto const zoneOf = [&world, &zones](std::uint32_t node) { return zones.ZoneOf(world.graph.IndexOfId(node)); };
        NodeRoute::Ask ask = AskOf(r);
        ask.tieMargin = NodeRoute::TIE_MARGIN;
        std::uint32_t const botZone = ZoneRule(ask.mapId, ask.x);
        // The first step's values, of the log as generated and of the log without credits
        std::array<std::vector<std::pair<float, std::uint32_t>>, 3> byValue;
        std::vector<UnderWay> byStop;
        WholeRoutes(world, r.index, r.needs, ask, &byValue[0], &byStop);
        byValue[1] = byValue[0];
        std::array<float, 3> best{};
        auto const valueOf = [&byValue](std::uint32_t node, std::size_t v)
        {
            for (auto const& [value, at] : byValue[v])
                if (at == node)
                    return value;
            return 0.0f;
        };
        std::array<NodeRoute::Ask, 3> asks{ask, ask, ask};
        if (byStop.size() > 1)
            asks[1].underWay = byStop[1 + w % std::min<std::size_t>(byStop.size() - 1, Route::FIRST_STOPS + 1)];
        std::array<std::vector<Need>, 3> needsOf{r.needs, r.needs, r.needs};
        for (Need& need : needsOf[2])
            need.workLeft = need.workPerCredit > 0.0f ? 1.0f : need.workLeft;
        WholeRoutes(world, r.index, needsOf[2], ask, &byValue[2]);
        for (std::size_t v = 0; v < best.size(); ++v)
            for (auto const& [value, node] : byValue[v])
                best[v] = std::max(best[v], value);
        std::array<NodeRoute::Plan, 3> plain;
        for (std::size_t v = 0; v < plain.size(); ++v)
        {
            plain[v] = RouteOf(world, r.index, needsOf[v], asks[v]);
            if (!plain[v].stops.empty())
            {
                settledFirsts += Settled(plain[v].stops.front().order, needsOf[v], asks[v]) ? 1 : 0;
                outsideFirsts += zoneOf(FirstNode(plain[v])) != botZone ? 1 : 0;
            }
        }
        for (std::size_t g = 0; g < DRAW_GUIDS; ++g)
        {
            std::uint64_t const guid = DRAW_FIRST_GUID + g;
            std::size_t const v = g % plain.size();
            std::vector<Need> const& needs = needsOf[v];
            NodeRoute::Plan const& without = plain[v];
            std::string const withoutText = RouteText(without);
            bool const firstSettled = !without.stops.empty() && Settled(without.stops.front().order, needs, asks[v]);
            bool const firstOutside = zoneOf(FirstNode(without)) != botZone;
            for (std::size_t m = 0; m <= DRAW_MARGINS.size(); ++m)
            {
                if (!m && g >= plain.size())
                    continue;  // margin 0 for a guid of each ask
                float const margin = m ? DRAW_MARGINS[m - 1] : 0.0f;
                NodeRoute::Draw const draw{guid, botZone, &zones, margin};
                NodeRoute::Ask drawAsk = asks[v];
                drawAsk.draw = &draw;
                NodeRoute::Plan const plan = RouteOf(world, r.index, needs, drawAsk);
                ++builds;
                bool const same = RouteText(plan) == withoutText && plan.tie == without.tie;
                if (!m || NodeRoute::InDrawControl(guid))
                {
                    zero.Note(same, w, TieText(plan));
                    continue;
                }
                bool const moved = plan.tie == NodeRoute::TieWord::Draw;
                kept.Note(moved ? FirstNode(plan) && FirstNode(without) && FirstNode(plan) != FirstNode(without) : same,
                          w, TieText(plan) + " | without: " + TieText(without));
                if (!moved || plan.stops.empty())
                    continue;
                ++replaced[m - 1];
                QuestOrder const& drawn = plan.stops.front().order;
                settled.Note(!firstSettled, w, TieText(plan) + " | without: " + TieText(without));
                zoned.Note(!firstOutside && zoneOf(drawn.node) == botZone, w,
                           TieText(plan) + " | without: " + TieText(without));
                starts.Note(
                    !Settled(drawn, needs, drawAsk) && AtLeast(valueOf(drawn.node, v), (1.0f - margin) * best[v]), w,
                    TieText(plan));
            }
        }
    }
    std::uint32_t counterexamples = 0;
    for (Invariant const* inv : {&settled, &zoned, &starts, &kept, &zero})
        counterexamples += inv->broken;
    std::printf(
        "draw: seed=%u worlds=%zu guids=%zu builds=%zu first stops replaced at margin 0.2 %zu, 0.35 %zu, 0.5 %zu; "
        "undrawn first stops settled %zu, outside the zone %zu; counterexamples=%u\n",
        seed, worlds, DRAW_GUIDS, builds, replaced[0], replaced[1], replaced[2], settledFirsts, outsideFirsts,
        counterexamples);
    for (Invariant const* inv : {&settled, &zoned, &starts, &kept, &zero})
    {
        std::string what = inv->name;
        if (inv->broken)
            what += " (" + std::to_string(inv->broken) + " of " + std::to_string(inv->checked) + ", first in world " +
                    std::to_string(inv->firstWorld) + ": " + inv->firstWhat + ")";
        Check(inv->checked > 0 && !inv->broken, what);
    }
    Check(replaced[0] > 0 && replaced[1] > 0 && replaced[2] > 0 && settledFirsts > 0 && outsideFirsts > 0,
          "draw: the search replaces first stops at each margin and meets undrawn first stops that are settled and "
          "outside the zone");
}

// --- Part 3: the goals' route on nodes (QS24c), GoalRoute.h's node build as Goals::PlanGoals calls it

constexpr std::uint32_t GOAL_SALT = 0x18A0C0DEu;  // the goal worlds' seed: the given seed with these bits flipped
constexpr float MOUNTED_SPEED = 14.0f;            // yards per second

bool IsRouteOption(Goals::Option const& option)
{
    return option.kind == Goals::GoalKind::Quest && option.targetType == Goals::TargetType::Route;
}

std::string GoalText(Goals::RoutePlan const& route, Goals::Ranked const& ranked)
{
    std::string text;
    char line[200];
    for (QuestOrder const& order : route.orders)
    {
        std::snprintf(line, sizeof line, "n%u:%s:%.9g:%.9g:%.9g:%.9g:%.9g:%.9g", order.node,
                      QuestOrderWordName(order.word), static_cast<double>(order.x), static_cast<double>(order.y),
                      static_cast<double>(order.z), static_cast<double>(order.minutes),
                      static_cast<double>(order.walkMinutes), static_cast<double>(order.pricedMinutes));
        text += line;
        for (QuestOrderNeed const& need : order.expected)
            text += "," + std::to_string(need.quest) + "/" + std::to_string(need.objective) + "/" +
                    std::to_string(need.credits);
        text += ";";
    }
    for (QuestOrderNeed const& gap : route.unreached)
        text += "u" + std::to_string(gap.quest) + "/" + std::to_string(gap.objective) + "/" +
                std::to_string(gap.credits) + ";";
    text +=
        std::to_string(route.worth) + "|" + std::to_string(route.minutes) + "|" + std::to_string(route.walkCalls) + "|";
    for (Goals::Option const& option : ranked.options)
        text += Goals::ChoiceWord(option) + "=" + option.reason + "=" + std::to_string(option.valuePerMinute) + ";";
    return text;
}

// The goals' orders and gap equal the route's field by field, the expected credits too
bool SameOrders(Goals::RoutePlan const& route, NodeRoute::Plan const& plan)
{
    bool same = route.orders.size() == plan.stops.size() && route.worth == plan.worth &&
                route.minutes == plan.minutes && route.walkCalls == plan.searches &&
                route.unreached.size() == plan.unreached.size();
    for (std::size_t k = 0; same && k < plan.stops.size(); ++k)
    {
        QuestOrder const& mine = route.orders[k];
        QuestOrder const& theirs = plan.stops[k].order;
        same = SameOrder(mine, theirs) && mine.node == theirs.node && mine.cell == theirs.cell && mine.x == theirs.x &&
               mine.y == theirs.y && mine.z == theirs.z && mine.minutes == theirs.minutes &&
               mine.walkMinutes == theirs.walkMinutes && mine.pricedMinutes == theirs.pricedMinutes &&
               mine.worthPerMinute == theirs.worthPerMinute && mine.expected.size() == theirs.expected.size();
        for (std::size_t e = 0; same && e < theirs.expected.size(); ++e)
            same = mine.expected[e] == theirs.expected[e] && mine.expected[e].credits == theirs.expected[e].credits;
    }
    for (std::size_t g = 0; same && g < plan.unreached.size(); ++g)
        same = route.unreached[g] == plan.unreached[g] && route.unreached[g].credits == plan.unreached[g].credits;
    return same;
}

// The search a job binds to its bot (PlannerRouteCost.h's NodeSearch over the route snapshot), counting its calls
struct JobSearch
{
    NodeCostSearch inner;
    std::uint32_t calls{0};

    NodeRoute::Search Search()
    {
        return [this](Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
        {
            ++calls;
            return inner(from, boundSeconds, wanted);
        };
    }
};

Snapshot GoalBot(std::uint8_t level, std::uint8_t team, Place const& at, std::vector<QuestSlot> log)
{
    Snapshot bot;
    bot.bot = 1;
    bot.level = level;
    bot.team = team;
    bot.race = team ? ORC : HUMAN;
    bot.cls = 1;
    bot.position = at;
    bot.quests = std::move(log);
    bot.runSpeed = RUN_SPEED;
    bot.route.runSpeed = RUN_SPEED;
    bot.route.level = level;
    bot.route.team = team;
    return bot;
}

std::size_t TakesOf(Goals::RoutePlan const& route, std::uint32_t quest)
{
    std::size_t count = 0;
    for (QuestOrder const& order : route.orders)
        count += Expects(order, quest, TAKE) ? 1 : 0;
    return count;
}

// Questing WQ18a on nodes: a built index (its giver grid gives the take candidates): the wolves' node, then the hand-in
// and the take at the NPC's, as FieldThenHandIn plans them from needs made by hand; the build's parts and counts
void GoalRouteTakes()
{
    Planting p;
    p.Node(1, Mid(0), Mid(0));
    p.Node(2, Mid(2), Mid(0));
    p.Node(3, Mid(7), Mid(0));
    p.Link(1, 2);
    p.Link(2, 3);
    p.Spawns(1, WOLF, 8);
    p.Spawn(2, FieldKind::Creature, CLERK);
    p.Spawns(3, BOAR, 8);
    World world;
    Check(Plant(p, world).empty(), "goals: the takes' graph plants");
    auto const targets = std::make_shared<NodeTargets const>(TargetsOf(p, p.rows, p.spawns));
    QuestGather gather;
    gather.quests = {MakeQuest(90, 1000, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)}),
                     MakeQuest(91, 500, {MakeObjective(ObjectiveKind::Kill, BOAR, 6, 0)})};
    gather.places = {PlaceAt(CLERK, MAP_A, Mid(2), Mid(0))};
    gather.relations = {{90, CLERK, false, true}, {91, CLERK, false, false}};
    QuestIndex const index = QuestIndex::Build(gather);
    Snapshot const bot = GoalBot(10, 0, p.PlaceOf(1), {{90, 0, {}}});
    RouteContext context;
    context.quests = &index;
    Goals::Situation situation;
    Goals::RouteBuild const build =
        GoalRoute::Builder(world.graph, targets, nullptr, NodeSearch(world.graph, bot.route, {}));

    std::vector<std::string> names;
    GoalRoute::PartTimer const timer = [&names](char const* part, std::uint64_t) { names.emplace_back(part); };
    NodeRoute::Meter meter;
    Goals::GoalPlan const plan = Goals::PlanGoals(
        TakeFixture::Answered(bot, context), context, situation,
        GoalRoute::Builder(world.graph, targets, nullptr, NodeSearch(world.graph, bot.route, {}), timer, &meter));
    std::vector<QuestOrder> const& orders = plan.route.orders;
    Check(orders.size() >= 2 && orders[0].word == QuestOrderWord::Field && orders[0].node == 1 &&
              Expects(orders[0], 90, 0) && orders[1].word == QuestOrderWord::HandIn && orders[1].node == 2 &&
              Expects(orders[1], 90, HAND_IN) && TakesOf(plan.route, 91) == 1 &&
              std::any_of(plan.ranked.options.begin(), plan.ranked.options.end(), IsRouteOption),
          "goals: the wolves' node, then the hand-in and the take at the NPC's, offered as the route's option: " +
              GoalText(plan.route, plan.ranked));
    std::vector<std::string> const parts = {GoalRoute::PART_NEEDS,    GoalRoute::PART_STOPS,    GoalRoute::PART_SEARCH,
                                            GoalRoute::PART_LIST,     GoalRoute::PART_OFFERS,   GoalRoute::PART_CHOOSE,
                                            GoalRoute::PART_SEARCHES, GoalRoute::PART_EXPANDED, GoalRoute::PART_LISTED,
                                            GoalRoute::PART_HANDIN};
    std::printf(
        "info: goals: a build asked %u takes, %u searches, %u needs listed, %u priced, %u offers, %u "
        "candidates\n",
        meter.takes, meter.searches, meter.listed, meter.priced, meter.offers, meter.candidates);
    Check(names == parts && meter.takes == 1 && meter.searches == plan.route.walkCalls && meter.searches >= 2 &&
              meter.offers > 0 && plan.route.unreached.empty(),
          "goals: the build's six parts and four counts reported once each; the meter counts its searches, offers and "
          "the take asked");

    // Profession coverage WPC45b: at its giver the route's first order takes the path's quest, grey as it is, and no
    // trip goes there; without it the grey quest is none of the route's
    Snapshot smith = GoalBot(60, 0, p.PlaceOf(2), {});
    QuestIndex grey = index;
    for (QuestRecord& record : grey.quests)
        record.level = 10;
    RouteContext greyContext;
    greyContext.quests = &grey;
    Goals::GoalPlan const passes =
        Goals::PlanGoals(TakeFixture::Answered(smith, greyContext), greyContext, situation, build);
    smith.craftQuest = 91;
    smith.craftMinutes = 30.0f;
    Goals::GoalPlan const takes =
        Goals::PlanGoals(TakeFixture::Answered(smith, greyContext), greyContext, situation, build);
    Check(TakesOf(passes.route, 91) == 0 && !takes.route.orders.empty() && takes.route.orders[0].node == 2 &&
              Expects(takes.route.orders[0], 91, TAKE) &&
              std::none_of(takes.ranked.options.begin(), takes.ranked.options.end(),
                           [](Goals::Option const& option) { return option.craftQuest; }),
          "goals: at the giver the first order takes the skill path's grey quest: " +
              GoalText(takes.route, takes.ranked));

    Goals::Situation gaveUp = situation;
    gaveUp.givenUpQuests = {91};
    Snapshot rewarded = bot;
    rewarded.rewardedQuests = {91};
    Check(TakesOf(Goals::PlanGoals(TakeFixture::Answered(bot, context), context, gaveUp, build).route, 91) == 0 &&
              TakesOf(Goals::PlanGoals(TakeFixture::Answered(rewarded, context), context, situation, build).route,
                      91) == 0,
          "goals: no take of a quest the bot gave up or was rewarded for");
    // Questing-4 QU36: a quest the planner set aside gives no stop; the take facts stay on the given-up quests
    Goals::Situation setAside = situation;
    setAside.setAsideQuests = {90};
    Goals::RoutePlan const asideRoute =
        Goals::PlanGoals(TakeFixture::Answered(bot, context), context, setAside, build).route;
    bool const expects90 =
        std::any_of(asideRoute.orders.begin(), asideRoute.orders.end(),
                    [](QuestOrder const& order)
                    {
                        return std::any_of(order.expected.begin(), order.expected.end(),
                                           [](QuestOrderNeed const& need) { return need.quest == 90; });
                    });
    Goals::Situation asideTake = situation;
    asideTake.setAsideQuests = {91};
    Check(!expects90 &&
              TakesOf(Goals::PlanGoals(TakeFixture::Answered(bot, context), context, asideTake, build).route, 91) == 1,
          "goals: a set-aside quest gives no field or hand-in stop, and a set-aside list leaves the takes alone "
          "(mutant: the set-aside joins givenUpQuests)");
    Goals::Situation goneGiver = situation;
    goneGiver.awayQuests = {91};
    Check(TakesOf(Goals::PlanGoals(TakeFixture::Answered(bot, context), context, goneGiver, build).route, 91) == 0,
          "goals: no take of a quest whose giver is gone, until its respawn (mutant: the takes read givenUpQuests)");
    // No rule for room (questing WQ40, WQ.46 item 1): a log of 25 or of 60 quests takes as the bot's own
    std::size_t const own =
        TakesOf(Goals::PlanGoals(TakeFixture::Answered(bot, context), context, situation, build).route, 91);
    for (std::size_t const held : {std::size_t{25}, std::size_t{60}})
    {
        Snapshot crowded = bot;
        crowded.noLogLimit = true;
        for (std::uint32_t id = 200; crowded.quests.size() < held; ++id)
            crowded.quests.push_back({id, 0, {}});
        Check(
            own > 0 &&
                TakesOf(Goals::PlanGoals(TakeFixture::Answered(crowded, context), context, situation, build).route,
                        91) == own,
            "goals: a log of " + std::to_string(held) + " quests takes as the bot's own (" + std::to_string(own) + ")");
    }
    TravelGraph const unready;
    Check(!GoalRoute::Builder(world.graph, nullptr, nullptr, NodeSearch(world.graph, bot.route, {})) &&
              !GoalRoute::Builder(world.graph, targets, nullptr, NodeRoute::Search{}) &&
              !NodeSearch(unready, bot.route, {}) &&
              Goals::PlanGoals(TakeFixture::Answered(bot, context), context, situation, Goals::RouteBuild{})
                  .route.orders.empty(),
          "goals: no node targets, no search or a graph not ready: no build and no route");
}

// QS24c: a goals route whose first search fails has no order and says so (noWay); a working search clears it
void GoalNoWay()
{
    Fixed f;
    HandInOrTake(f);
    Snapshot const bot = GoalBot(10, 0, f.p.PlaceOf(1), {{90, QuestPlan::SLOT_COMPLETE, {2, 0, 0, 0}}});
    RouteContext context;
    context.quests = &f.index;
    Goals::Situation situation;
    NodeTargets const targets = TargetsOf(f.p, f.p.rows, f.p.spawns);
    NodeRoute::Search const failing = [](Place const&, float, std::span<std::uint32_t const>)
    {
        TravelRoute::NodeCosts costs;
        costs.failure = TravelRoute::Failure::NoStartNode;
        return costs;
    };
    Goals::RoutePlan const none = GoalRoute::Build(f.world.graph, targets, failing, bot, context, situation);
    Goals::RoutePlan const some =
        GoalRoute::Build(f.world.graph, targets, NodeSearch(f.world.graph, bot.route, {}), bot, context, situation);
    Check(none.orders.empty() && none.noWay && !none.cutShort && none.walkCalls == 1 && !some.orders.empty() &&
              !some.noWay && !some.cutShort,
          "goals: a failed first search gives no order and noWay, a working one clears it");
    // QS24d: the second search fails: the first order stays, the plan and its world-log word say it was cut short
    NodeCostSearch const working = NodeSearch(f.world.graph, bot.route, {});
    std::uint32_t calls = 0;
    NodeRoute::Search const laterFails =
        [&working, &failing, &calls](Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
    { return ++calls == 1 ? working(from, boundSeconds, wanted) : failing(from, boundSeconds, wanted); };
    Goals::RoutePlan const cut = GoalRoute::Build(f.world.graph, targets, laterFails, bot, context, situation);
    Check(cut.orders.size() == 1 && cut.cutShort && !cut.noWay && cut.walkCalls == 2 &&
              cut.orders[0].node == some.orders[0].node && std::string(Goals::RouteWord(cut)) == "cut_short" &&
              std::string(Goals::RouteWord(none)) == "no_way" && std::string(Goals::RouteWord(some)) == "ok",
          "goals: a search failing at the second step keeps the first order, the route cut short");
}

// Questing-3 QT37 (QT.25): the planner job's stop under way comes in the situation (GoalApply::UnderWayOf), and the
// route reads it as the bench's depth: wolves west and boars east, as far, for equal quests; under way to either, the
// route begins there; a depth that names one wins over the situation's
void GoalUnderWay()
{
    Planting p;
    p.Node(1, Mid(0), Mid(0));
    p.Node(2, Mid(0) + 300.0f, Mid(0));
    p.Node(3, Mid(0) - 300.0f, Mid(0));
    p.Link(1, 2);
    p.Link(1, 3);
    p.Spawns(2, BOAR, 8);
    p.Spawns(3, WOLF, 8);
    World world;
    Check(Plant(p, world).empty(), "goals: the stop under way's graph plants");
    QuestGather gather;
    gather.quests = {MakeQuest(94, 1000, {MakeObjective(ObjectiveKind::Kill, WOLF, 4, 0)}),
                     MakeQuest(95, 1000, {MakeObjective(ObjectiveKind::Kill, BOAR, 4, 0)})};
    QuestIndex const index = QuestIndex::Build(gather);
    RouteContext context;
    context.quests = &index;
    Snapshot const bot = TakeFixture::Answered(GoalBot(10, 0, p.PlaceOf(1), {{94, 0, {}}, {95, 0, {}}}), context);
    auto const first = [&](UnderWay const& walking, UnderWay const& bench)
    {
        Goals::Situation situation;
        situation.underWay = walking;
        GoalRoute::Depth depth;
        depth.underWay = bench;
        Goals::RoutePlan const route =
            GoalRoute::Build(world.graph, *world.targets, NodeSearch(world.graph, bot.route, {}), bot, context,
                             situation, {}, nullptr, depth);
        return route.orders.empty() ? 0u : route.orders.front().node;
    };
    UnderWay const toBoars{QuestOrderWord::Field, 2};
    UnderWay const toWolves{QuestOrderWord::Field, 3};
    std::uint32_t const plain = first({}, {});
    Check(plain && first(toBoars, {}) == 2 && first(toWolves, {}) == 3 && first(toBoars, toWolves) == 3 &&
              first({}, toWolves) == 3,
          "goals: the situation's stop under way is the route's first stop within the tie's margin, as the bench's "
          "depth's, which wins where both name one (without them: node " +
              std::to_string(plain) + "; mutant: the build reads the depth alone, the rule before QT37)");
}

// Needs-and-errands-4 NQ32 (NQ.21): of two equal hand-ins, the clerk 300 yd west (the shorter walk) and the ender 350
// yd east, a service the planner job's situation names (Situation::wantedServices, handed on by GoalRoute::Build)
// beside the ender makes that the first stop, by the word of the need, for a sale and a repair alike; one 50 yd off
// does not
void GoalWantedServices()
{
    Planting p;
    p.Node(1, Mid(0), Mid(0));
    p.Node(2, Mid(0) - 300.0f, Mid(0));
    p.Node(3, Mid(0) + 350.0f, Mid(0));
    p.Link(1, 2);
    p.Link(1, 3);
    p.Spawn(2, FieldKind::Creature, CLERK);
    p.Spawn(3, FieldKind::Creature, ENDER);
    World world;
    Check(Plant(p, world).empty(), "goals: the wanted services' graph plants");
    QuestGather gather;
    gather.quests = {MakeQuest(96, 100, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)}),
                     MakeQuest(97, 100, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)})};
    gather.places = {PlaceAt(CLERK, MAP_A, Mid(0) - 300.0f, Mid(0)), PlaceAt(ENDER, MAP_A, Mid(0) + 350.0f, Mid(0))};
    gather.relations = {{96, CLERK, false, true}, {97, ENDER, false, true}};
    QuestIndex const index = QuestIndex::Build(gather);
    RouteContext context;
    context.quests = &index;
    Snapshot const bot = TakeFixture::Answered(
        GoalBot(10, 0, p.PlaceOf(1),
                {{96, QuestPlan::SLOT_COMPLETE, {2, 0, 0, 0}}, {97, QuestPlan::SLOT_COMPLETE, {2, 0, 0, 0}}}),
        context);
    NodeTargets const targets = TargetsOf(p, p.rows, p.spawns);
    auto const build = [&](std::vector<WorldTravel::WantedService> const& services)
    {
        Goals::Situation situation;
        situation.wantedServices = services;
        GoalRoute::Depth depth;
        depth.firstStops = 1;
        return GoalRoute::Build(world.graph, targets, NodeSearch(world.graph, bot.route, {}), bot, context, situation,
                                {}, nullptr, depth);
    };
    auto const first = [](Goals::RoutePlan const& route)
    { return route.orders.empty() ? 0u : route.orders.front().node; };
    Place const ender = p.PlaceOf(3);
    auto const at = [&](WorldTravel::ErrandKind kind, float yards)
    { return std::vector<WorldTravel::WantedService>{{kind, {ender.map, ender.x + yards, ender.y, ender.z}}}; };
    auto const needWord = static_cast<std::uint8_t>(NodeRoute::TieWord::Need);
    Goals::RoutePlan const plain = build({});
    Goals::RoutePlan const sale = build(at(WorldTravel::ErrandKind::Sell, 10.0f));
    Goals::RoutePlan const repair = build(at(WorldTravel::ErrandKind::Repair, 10.0f));
    Goals::RoutePlan const far = build(at(WorldTravel::ErrandKind::Repair, 50.0f));
    Check(first(plain) == 2 && first(far) == 2,
          "goals: of two equal hand-ins without a service, or with one 50 yd from the ender, the shorter walk is the "
          "first stop: node " +
              std::to_string(first(plain)) + " / " + std::to_string(first(far)));
    Check(first(sale) == 3 && sale.tie == needWord && first(repair) == 3 && repair.tie == needWord,
          "goals: a sale or a repair 10 yd from the ender makes its hand-in the first stop, by the need (mutant: "
          "GoalRoute::Build does not hand Situation::wantedServices on): node " +
              std::to_string(first(sale)) + " / " + std::to_string(first(repair)));
    Check(!plain.tieService && !far.tieService && repair.tieService &&
              repair.tieService->Kind == WorldTravel::ErrandKind::Repair &&
              std::abs(repair.tieServiceYards - 10.0f) < 0.1f,
          "goals: the plan carries the service the need tie counted (mutant: RoutePlanOf drops it)");

    // Planner PN2b (lab27-20261212-150012#86): the geometry of the mark, around the ender's node as the Goldshire
    // node 24084. The trainer (Lyria Du Lac) stands 35 yd from the node's point, the ender (Innkeeper Farley) where
    // the hand-in ends, 58 yd from it and 93 yd from the trainer. The pick-up (GoalModel ServiceAtHand), measured
    // where the bot stands when the order ends, finds no service there, so (planner PN3) the tie counts none
    constexpr std::uint32_t TRAINER = 913;
    Place const lyria{ender.map, ender.x + 3.52f, ender.y + 34.99f, ender.z};
    Place const farley{ender.map, ender.x - 0.18f, ender.y - 58.01f, ender.z};
    std::vector<WorldTravel::WantedService> const training{
        {WorldTravel::ErrandKind::Train, {lyria.map, lyria.x, lyria.y, lyria.z}, TRAINER}};
    // The ender of 97 where the order ends, not on the node's point
    QuestIndex moved;
    auto const buildAt = [&](Place const& npc, std::vector<WorldTravel::WantedService> const& services)
    {
        QuestGather movedGather = gather;
        movedGather.places[1] = PlaceAt(ENDER, npc.map, npc.x, npc.y);
        moved = QuestIndex::Build(movedGather);
        context.quests = &moved;
        Goals::RoutePlan const route = build(services);
        context.quests = &index;
        return route;
    };
    Goals::RoutePlan const trained = buildAt(farley, training);
    auto const pickUp = [&](Place const& at)
    {
        Goals::Situation situation;
        situation.wantedServices = training;
        situation.trainingWanted = true;
        Goals::Ranked const ranked = Goals::Rank(GoalBot(4, 0, at, {}), situation);
        for (Goals::Option const& option : ranked.options)
            if (option.kind == Goals::GoalKind::Errand && option.reason == "training" && option.trainerEntry == TRAINER)
                return true;
        return false;
    };
    bool const atOrderEnd = pickUp(farley);
    bool const atNodePoint = pickUp(ender);
    Check(first(trained) == 2 && trained.tie != needWord && !trained.tieService,
          "goals (PN3, mark #86): wanted training with its trainer 35 yd from the node but 93 yd from the ender does "
          "not make that hand-in the first stop: node " +
              std::to_string(first(trained)) + ", yards " + std::to_string(trained.tieServiceYards));
    Check(!atOrderEnd && atNodePoint,
          "goals (PN2b, mark #86): the pick-up at the hand-in's end, 58 yd from the node and 93 yd from the trainer, "
          "finds no training; at the node's point it would (the tie's place against the pick-up's): order end " +
              std::to_string(atOrderEnd) + ", node point " + std::to_string(atNodePoint));

    // The NPC 40 yd from the node's point, the trainer 25 yd beyond it: 65 yd from the point, at hand at the order's
    // end
    Place const npc{ender.map, ender.x, ender.y + 40.0f, ender.z};
    std::vector<WorldTravel::WantedService> const beyond{
        {WorldTravel::ErrandKind::Train, {ender.map, ender.x, ender.y + 65.0f, ender.z}, TRAINER}};
    Goals::RoutePlan const served = buildAt(npc, beyond);
    Goals::Situation atEnd;
    atEnd.wantedServices = beyond;
    atEnd.trainingWanted = true;
    Goals::Ranked const ranked = Goals::Rank(GoalBot(4, 0, npc, {}), atEnd);
    bool const pickedUp =
        std::any_of(ranked.options.begin(), ranked.options.end(), [](Goals::Option const& option)
                    { return option.kind == Goals::GoalKind::Errand && option.reason == "training"; });
    Check(first(served) == 3 && served.tie == needWord && served.tieService &&
              std::abs(served.tieServiceYards - 25.0f) < 0.2f && pickedUp,
          "goals (PN3): a trainer 25 yd from the ender, 65 yd from its node's point, makes the hand-in the first stop, "
          "by the need, and the pick-up at the order's end takes the training: node " +
              std::to_string(first(served)) + ", yards " + std::to_string(served.tieServiceYards) + ", picked up " +
              std::to_string(pickedUp));
}

// Questing-3 QT8 (NR.4): a sick bot's route (the situation's safe test set) holds only hand-ins and takes at givers and
// enders the test passes, and says so (safeVisits). Quest 90 is ready, its ender east (node 2); quest 91 is given west
// (node 3), where boars stand for quest 92 in the log. Healthy the bot is routed to the boars too. Questing-4 QU39
// (QU.33): a take on a sick bot's route opens only safe visits, so a take whose work is a fight is no stop
void GoalSickVisits()
{
    Fixed f;
    f.p.Spawns(3, BOAR, 6);
    HandInOrTake(f);
    QuestGather gather;
    gather.quests = {MakeQuest(90, 100, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)}),
                     MakeQuest(91, 800, {MakeObjective(ObjectiveKind::Kill, BOAR, 6, 0)}),
                     MakeQuest(92, 900, {MakeObjective(ObjectiveKind::Kill, BOAR, 4, 0)})};
    gather.places = {PlaceAt(ENDER, MAP_A, Mid(3), Mid(0)), PlaceAt(CLERK, MAP_A, Mid(-3), Mid(0))};
    gather.relations = {{90, ENDER, false, true}, {91, CLERK, false, false}, {92, CLERK, false, true}};
    f.index = QuestIndex::Build(gather);
    RouteContext context;
    context.quests = &f.index;
    NodeTargets const targets = TargetsOf(f.p, f.p.rows, f.p.spawns);
    Snapshot const bot = TakeFixture::Answered(
        GoalBot(10, 0, f.p.PlaceOf(1), {{90, QuestPlan::SLOT_COMPLETE, {2, 0, 0, 0}}, {92, 0, {}}}), context);
    auto const build = [&](Goals::Situation const& situation)
    {
        return GoalRoute::Build(f.world.graph, targets, NodeSearch(f.world.graph, bot.route, {}), bot, context,
                                situation);
    };
    auto const fields = [](Goals::RoutePlan const& route)
    {
        return std::count_if(route.orders.begin(), route.orders.end(),
                             [](QuestOrder const& order) { return order.word == QuestOrderWord::Field; });
    };
    auto const has = [](Goals::RoutePlan const& route, std::uint32_t quest, std::uint32_t objective)
    {
        return std::any_of(route.orders.begin(), route.orders.end(),
                           [&](QuestOrder const& order) { return Expects(order, quest, objective); });
    };
    Goals::Situation healthy;
    Goals::RoutePlan const free = build(healthy);
    Check(fields(free) > 0 && has(free, 90, HAND_IN) && !free.safeVisits,
          "sick visits: a healthy bot's route works the boars and hands in: " + GoalText(free, {}));
    std::uint32_t asked = 0;
    auto const sickWith = [&](std::function<bool(float)> safeX)
    {
        Goals::Situation sick = healthy;
        sick.sickSafePlace = [safeX, &asked](std::uint32_t, float x, float, std::uint32_t, std::uint32_t)
        {
            ++asked;
            return safeX(x);
        };
        return build(sick);
    };
    // Questing-4 QU39 (QU.33): a sick route's take opens only safe visits (Route::Ask::safe), so quest 91's take, which
    // opens only its boars (a fight), counts nothing and is no stop
    Goals::RoutePlan const everywhere = sickWith([](float) { return true; });
    Check(has(everywhere, 90, HAND_IN) && !has(everywhere, 91, TAKE) && fields(everywhere) == 0 &&
              everywhere.safeVisits && asked > 0,
          "sick visits: the ender and the giver in the safe area: the hand-in, no field order (mutant: the needs not "
          "filtered), no take that opens only a fight: " +
              GoalText(everywhere, {}));
    Goals::RoutePlan const westOnly = sickWith([](float x) { return x < Mid(0); });
    Check(westOnly.orders.empty() && westOnly.safeVisits,
          "sick visits: the ender outside the safe area, the safe giver's take opens only a fight: no order, the bot "
          "rests: " +
              GoalText(westOnly, {}));
    Goals::RoutePlan const nowhere = sickWith([](float) { return false; });
    Check(nowhere.orders.empty() && nowhere.safeVisits,
          "sick visits: nothing in the safe area: no order, so no route option (field work never stands in)");

    // A take that opens a safe visit stays: quest 93, a delivery the clerk gives and ends, is taken and handed in at
    // the clerk's node in one visit (QU.32), the take first
    gather.quests.push_back(MakeQuest(93, 300, {}));
    gather.relations.push_back({93, CLERK, false, false});
    gather.relations.push_back({93, CLERK, false, true});
    f.index = QuestIndex::Build(gather);
    Snapshot const delivering = TakeFixture::Answered(
        GoalBot(10, 0, f.p.PlaceOf(1), {{90, QuestPlan::SLOT_COMPLETE, {2, 0, 0, 0}}, {92, 0, {}}}), context);
    Goals::Situation west = healthy;
    west.sickSafePlace = [](std::uint32_t, float x, float, std::uint32_t, std::uint32_t) { return x < Mid(0); };
    Goals::RoutePlan const delivery = GoalRoute::Build(
        f.world.graph, targets, NodeSearch(f.world.graph, delivering.route, {}), delivering, context, west);
    auto const at = [&delivery](std::uint32_t objective)
    {
        std::vector<QuestOrderNeed> const& expected = delivery.orders.front().expected;
        return static_cast<std::size_t>(std::find(expected.begin(), expected.end(), QuestOrderNeed{93, objective, 0}) -
                                        expected.begin());
    };
    Check(delivery.orders.size() == 1 && delivery.orders[0].node == 3 &&
              delivery.orders[0].word == QuestOrderWord::HandIn && at(TAKE) < at(HAND_IN) &&
              at(HAND_IN) < delivery.orders[0].expected.size() && delivery.worth > 0.0f && delivery.safeVisits,
          "sick visits: a delivery the safe clerk gives and ends is taken and handed in at the clerk's node (mutant: "
          "the takes open nothing on a sick route): " +
              GoalText(delivery, {}));
}

// CN.74: the route of a bot told to do one quest (Situation::onlyQuest), over logs that hold it beside others. The
// invariant: no order of it names another quest, whatever the log, the givers in reach and the depth
void GoalOnlyQuest()
{
    Fixed f;
    f.p.Spawns(3, BOAR, 6);
    HandInOrTake(f);
    QuestGather gather;
    gather.quests = {MakeQuest(90, 100, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)}),
                     MakeQuest(91, 800, {MakeObjective(ObjectiveKind::Kill, BOAR, 6, 0)}),
                     MakeQuest(92, 900, {MakeObjective(ObjectiveKind::Kill, BOAR, 4, 0)}),
                     MakeQuest(94, 900, {MakeObjective(ObjectiveKind::Kill, BOAR, 5, 0)})};
    gather.places = {PlaceAt(ENDER, MAP_A, Mid(3), Mid(0)), PlaceAt(CLERK, MAP_A, Mid(-3), Mid(0))};
    gather.relations = {
        {90, ENDER, false, true}, {91, CLERK, false, false}, {92, CLERK, false, true}, {94, CLERK, false, true}};
    f.index = QuestIndex::Build(gather);
    RouteContext context;
    context.quests = &f.index;
    NodeTargets const targets = TargetsOf(f.p, f.p.rows, f.p.spawns);
    Snapshot const bot = TakeFixture::Answered(
        GoalBot(10, 0, f.p.PlaceOf(1), {{90, QuestPlan::SLOT_COMPLETE, {2, 0, 0, 0}}, {92, 0, {}}, {94, 0, {}}}),
        context);
    GoalRoute::Depth deep;
    deep.farPlaces = 4;
    auto const build = [&](Goals::Situation const& situation)
    {
        return GoalRoute::Build(f.world.graph, targets, NodeSearch(f.world.graph, bot.route, {}), bot, context,
                                situation, {}, nullptr, deep);
    };
    auto const works = [&](Goals::Situation const& situation, std::uint32_t quest)
    { return GoalRoute::WorksOnlyQuest(f.world.graph, targets, bot, context, situation, quest); };
    // The quests a route names, in orders, trips, gaps and offers
    auto const names = [](Goals::RoutePlan const& route)
    {
        std::vector<std::uint32_t> found;
        auto const add = [&found](Goals::RoutePlan const& plan)
        {
            for (QuestOrder const& order : plan.orders)
                for (QuestOrderNeed const& need : order.expected)
                    found.push_back(need.quest);
            for (QuestOrderNeed const& need : plan.unreached)
                found.push_back(need.quest);
        };
        add(route);
        for (Goals::RoutePlan const& moved : route.farRoutes)
            add(moved);
        for (Goals::EliteOffer const& offer : route.eliteOffers)
            found.push_back(offer.quest);
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        return found;
    };
    using Quests = std::vector<std::uint32_t>;
    Goals::RoutePlan const all = build({});
    Check(names(all).size() > 2 && std::ranges::count(names(all), 91u) == 1,
          "only quest: the bot's own route names several quests and a take: " + GoalText(all, {}));
    for (std::uint32_t const quest : {90u, 92u, 94u})
    {
        Goals::Situation only;
        only.onlyQuest = quest;
        Goals::RoutePlan const route = build(only);
        Check(!route.orders.empty() && names(route) == Quests{quest} && route.farRoutes.empty() && works({}, quest) &&
                  route.yellowTakes == all.yellowTakes,
              "only quest: a route of quest " + std::to_string(quest) +
                  " names no other (mutants: the needs, the takes not filtered): " + GoalText(route, {}));
        bool const ready = quest == 90;
        Check((route.orders.front().word == QuestOrderWord::HandIn) == ready,
              "only quest: a ready quest is one hand-in, an open one begins with its field");
        for (int refusal = 0; refusal < 3; ++refusal)
        {
            Goals::Situation shut = only;
            (refusal == 0 ? shut.givenUpQuests : refusal == 1 ? shut.setAsideQuests : shut.awayQuests) = {quest};
            Check(build(shut).orders.empty() && !works(shut, quest),
                  "only quest: one given up, set aside or away has no route, and the order is refused");
        }
    }
    Goals::Situation untaken;
    untaken.onlyQuest = 91;
    Check(build(untaken).orders.empty() && !works({}, 91),
          "only quest: a quest not in the log is not taken for it (mutant: its take stays)");
    Snapshot apart = bot;
    apart.position.map = MAP_A + 100;
    Check(!GoalRoute::WorksOnlyQuest(f.world.graph, targets, apart, context, {}, 92),
          "only quest: work on another map only is refused (mutant: any node will do)");
    // 90 is complete, 92 open; both of level 10, so grey at 80: the route goes to neither
    for (QuestRecord& quest : gather.quests)
        quest.level = 10;
    QuestIndex const levelled = QuestIndex::Build(gather);
    context.quests = &levelled;
    Snapshot grown = bot;
    grown.level = 80;
    for (std::uint32_t const quest : {90u, 92u})
    {
        Goals::Situation only;
        only.onlyQuest = quest;
        Check(GoalRoute::Build(f.world.graph, targets, NodeSearch(f.world.graph, grown.route, {}), grown, context, only,
                               {}, nullptr, deep)
                      .orders.empty() &&
                  !GoalRoute::WorksOnlyQuest(f.world.graph, targets, grown, context, only, quest),
              "only quest: a grey quest has no route, and the order is refused (mutant: any need will do)");
        Check(GoalRoute::WorksOnlyQuest(f.world.graph, targets, bot, context, only, quest),
              "only quest: the same quest is worked at its own level");
    }
    context.quests = &f.index;

    // QC10: a trigger's or an act's place that no node row holds takes the node nearest it, within the reach
    constexpr std::uint32_t TRIGGER = 4095;
    Planting::At const at = *f.p.Find(3);
    gather.quests.push_back(MakeQuest(93, 900, {}));
    gather.relations.push_back({93, CLERK, false, true});
    gather.triggers = {{93, TRIGGER, at.map, at.x + 20.0f, at.y, at.z, 15.0f}};
    QuestIndex const explored = QuestIndex::Build(gather);
    context.quests = &explored;
    Snapshot const walker = TakeFixture::Answered(GoalBot(10, 0, f.p.PlaceOf(1), {{93, 0, {}}}), context);
    auto const placed = [&](std::uint16_t reach)
    {
        NodeTargetBuildRow row;
        row.reachYards = reach;
        NodeTargets held = NodeTargets::Build(row, f.p.rows, f.p.spawns);
        std::vector<NodePlace> places;
        for (Planting::At const& node : f.p.nodes)
            places.push_back({node.id, node.map, node.x, node.y, node.z});
        held.SetNodePlaces(std::move(places));
        return held;
    };
    NodeTargets const near = placed(100);
    Goals::Situation explore;
    explore.onlyQuest = 93;
    std::vector<QuestFields::Need> const open = GoalRoute::OnlyQuestNeeds(
        GoalRoute::ListingOf(walker, context, explore, {}), explored, walker, walker.groupSize, 93);
    NodeRoute::NeedNodes const taken =
        open.size() == 1 ? NodeRoute::NodesOfNeed(near, open.front()) : NodeRoute::NeedNodes{};
    Check(taken.atPlaces && taken.nodes == std::vector<std::uint32_t>{3},
          "only quest: a trigger no row holds takes the node nearest it (mutant: no node, the order refused)");
    Check(GoalRoute::WorksOnlyQuest(f.world.graph, near, walker, context, explore, 93) &&
              !GoalRoute::WorksOnlyQuest(f.world.graph, placed(9), walker, context, explore, 93),
          "only quest: the order of it is taken, and refused with no node within the reach (mutant: any node)");
    if (open.size() == 1)
    {
        QuestFields::Need spawned = open.front();
        spawned.places.front().byNearestNode = false;
        Check(NodeRoute::NodesOfNeed(near, spawned).nodes.empty(),
              "only quest: a spawn's own place that no node holds stays without one (mutant: every place)");
    }
    QuestObjective by = MakeObjective(ObjectiveKind::Kill, WOLF, 1, 0);
    by.areas = {{MAP_A, 0.0f, 0.0f, 0.0f, 0.0f, 1}};
    bool const plain = !QuestFields::Detail::PlacesOf(by, 0).front().byNearestNode;
    by.bring.how = BringHow::Object;
    Check(plain && QuestFields::Detail::PlacesOf(by, 0).front().byNearestNode,
          "only quest: an act's spawn area is a place to walk to, a kill's is not (mutant: act not read)");
    context.quests = &f.index;

    // CN.79: a listed quest is worked only for a test's order of it
    for (QuestRecord& quest : gather.quests)
        if (quest.id == 92)
            quest.impossible = "listed";
    QuestIndex const shut = QuestIndex::Build(gather);
    context.quests = &shut;
    Goals::Situation listed;
    listed.onlyQuest = 92;
    bool const refused = !works(listed, 92) && build(listed).orders.empty();
    listed.triedQuest = 92;
    Check(refused && works(listed, 92) && !build(listed).orders.empty(),
          "only quest: a listed quest is refused, and worked for a test's order (mutant: the list passed over)");
    context.quests = &f.index;

    // CN.78: a group's plan is no route of one quest
    Goals::Situation shared;
    shared.route = &all;
    Goals::GoalPlan const group = Goals::PlanGoals(bot, context, shared);
    shared.onlyQuest = 92;
    Goals::GoalPlan const pinned = Goals::PlanGoals(bot, context, shared);
    Check(!group.route.orders.empty() && !group.onlyQuest && pinned.route.orders.empty() && pinned.onlyQuest == 92,
          "only quest: under a group's plan the goal has no route, so it ends (mutant: the share's orders)");
}

// Questing-4 QU39 (QU.32), the goals' half of TakeAtItsNode: an empty log (a new bot) and a quest whose boars stand at
// its giver's node, or a node beyond (the control): the route counts the quest's worth, so the plan offers it (the
// goal model drops a route worth nothing), and its first order takes the quest, working the boars there when they
// stand at the giver's node
void GoalTakeAtItsNode()
{
    for (bool const atGiver : {true, false})
    {
        Planting p;
        p.Node(1, Mid(0), Mid(0));
        p.Node(2, Mid(2), Mid(0));
        p.Node(3, Mid(7), Mid(0));
        p.Link(1, 2);
        p.Link(2, 3);
        p.Spawn(2, FieldKind::Creature, CLERK);
        p.Spawns(atGiver ? 2 : 3, BOAR, 8);
        World world;
        Check(Plant(p, world).empty(), "goals QU39: the take's world plants");
        auto const targets = std::make_shared<NodeTargets const>(TargetsOf(p, p.rows, p.spawns));
        QuestGather gather;
        gather.quests = {MakeQuest(91, 500, {MakeObjective(ObjectiveKind::Kill, BOAR, 6, 0)})};
        gather.places = {PlaceAt(CLERK, MAP_A, Mid(2), Mid(0))};
        gather.relations = {{91, CLERK, false, false}};
        QuestIndex const index = QuestIndex::Build(gather);
        Snapshot const bot = GoalBot(10, 0, p.PlaceOf(1), {});
        RouteContext context;
        context.quests = &index;
        Goals::Situation situation;
        Goals::RouteBuild const build =
            GoalRoute::Builder(world.graph, targets, nullptr, NodeSearch(world.graph, bot.route, {}));
        Goals::GoalPlan const plan = Goals::PlanGoals(TakeFixture::Answered(bot, context), context, situation, build);
        bool const routed = std::any_of(plan.ranked.options.begin(), plan.ranked.options.end(), IsRouteOption);
        bool const first = !plan.route.orders.empty() && Expects(plan.route.orders[0], 91, TAKE) &&
                           Expects(plan.route.orders[0], 91, 0) == atGiver;
        Check(routed && plan.route.worth > 0.0f && first && TakesOf(plan.route, 91) == 1,
              std::string("goals QU39: an empty log, the boars ") +
                  (atGiver ? "at the giver's node" : "a node beyond") +
                  ": the route counts the quest and is an option of the plan: " + GoalText(plan.route, plan.ranked));
    }
}

// --- Questing-3 QT2: the far lane (QT.31, QT.32)

constexpr std::uint32_t NEAR_KILL = 840;   // node 2, beside the bot
constexpr std::uint32_t BEYOND = 841;      // node 3, beyond the bound on the bot's map
constexpr std::uint32_t ACROSS = 842;      // node 11, over the water on map B
constexpr std::uint32_t BESIDE = 843;      // node 12, beside node 11
constexpr std::uint32_t FAR_GIVER = 844;   // at node 11
constexpr std::uint32_t FAR_MARK_A = 845;  // questing-3 QT45b: objects that give nodes 3 and 11 their zones
constexpr std::uint32_t FAR_MARK_B = 846;
constexpr std::uint32_t FAR_MARK_C = 847;  // QT45b round 4 (QT.39): node 4's, the bot's home zone
constexpr std::uint32_t FAR_MARK_D = 848;  // node 2's, a zone within the bound

// Two maps joined by a ship: the bot at node 1 on map A, node 2 1000 yd from it, node 3 20000 yd (beyond the bound)
// and the dock node 4 500 yd the other way; on map B the dock node 10, node 11 300 yd from it and node 12 1200 yd
// further. Six creatures of each kind at nodes 2, 3, 11 and 12, a giver at node 11. FarPlanting plants nothing yet
void FarPlanting(Fixed& f)
{
    f.p.Node(1, 0.0f, 0.0f);
    f.p.Node(2, 1000.0f, 0.0f);
    f.p.Node(3, 20000.0f, 0.0f);
    f.p.Node(4, -500.0f, 0.0f);
    f.p.Node(10, 0.0f, 0.0f, 0.0f, MAP_B);
    f.p.Node(11, 300.0f, 0.0f, 0.0f, MAP_B);
    f.p.Node(12, 1500.0f, 0.0f, 0.0f, MAP_B);
    f.p.Link(1, 2);
    f.p.Link(2, 3);
    f.p.Link(1, 4);
    f.p.Link(10, 11);
    f.p.Link(11, 12);
    f.p.Vessel(4, 10);
    f.p.Spawns(2, NEAR_KILL, 6);
    f.p.Spawns(3, BEYOND, 6);
    f.p.Spawns(11, ACROSS, 6);
    f.p.Spawns(12, BESIDE, 6);
    f.p.Spawn(11, FieldKind::Creature, FAR_GIVER);
}

void FarWorld(Fixed& f)
{
    FarPlanting(f);
    PlantFixed(f, "far world");
    f.ask = RouteAsk(f.p.PlaceOf(1));
}

// The route over the far world's ship
NodeRoute::Plan FarRouteOf(Fixed const& f, NodeRoute::Ask const& ask)
{
    Counted counted{&f.world.graph, 0, true};
    return NodeRoute::Build(f.world.graph, *f.world.targets, f.index, f.needs, ask, counted.Search());
}

bool StopsAt(NodeRoute::Plan const& plan, std::uint32_t node)
{
    return std::any_of(plan.stops.begin(), plan.stops.end(),
                       [node](Route::Stop const& stop) { return stop.order.node == node; });
}

// The far lane in the far world: two kills beside the bot (10 each), four across the water (30 each), two beside them
// (20 each) and four beyond the bound (25 each). The near route is node 2 with and without the lane; the far places
// are node 11 (the most worth per minute of trip and stay) and node 3, not node 12, which node 11's search reaches
void FarPlaces()
{
    Fixed f;
    FarWorld(f);
    f.needs = {KillNeed(80, NEAR_KILL, 2, 10.0f), KillNeed(81, ACROSS, 4, 30.0f), KillNeed(82, BESIDE, 2, 20.0f),
               KillNeed(83, BEYOND, 4, 25.0f)};
    TravelGraph const& graph = f.world.graph;
    NodeRoute::Plan const today = FarRouteOf(f, f.ask);
    NodeRoute::Ask farAsk = f.ask;
    farAsk.farPlaces = 2;
    NodeRoute::Plan const plan = FarRouteOf(f, farAsk);
    Check(today.farRoutes.empty() && today.stops.size() == 1 && today.stops[0].order.node == 2,
          "far: without the far lane the route is node 2 alone and has no far route: " + RouteText(today));
    Check(RouteText(plan) == RouteText(today) && plan.tie == today.tie && !StopsAt(plan, 3) && !StopsAt(plan, 11) &&
              !StopsAt(plan, 12),
          "far: with the far lane the near route is today's, stop by stop, and no far node is its stop: " +
              RouteText(plan));

    // The listing: a need at its nodes on every map with the lane, on the route's map without it
    NodeRoute::OfferAsk everyAsk = AskOf(nullptr);
    everyAsk.everyMap = true;
    NodeRoute::Offers every(*f.world.targets, graph, everyAsk);
    every.List(f.needs);
    NodeRoute::Offers mapOnly(*f.world.targets, graph, AskOf(nullptr));
    mapOnly.List(f.needs);
    Check(every.NeedsAt(11) == std::vector<std::uint32_t>{1} && every.NeedsAt(3) == std::vector<std::uint32_t>{3} &&
              mapOnly.NeedsAt(11).empty() && mapOnly.NeedsAt(3) == std::vector<std::uint32_t>{3},
          "far: a need at a node of another map is listed with the far lane, one beyond the bound always");

    // The harness's far places: the far candidates of the bot's unbounded search by worth per minute of trip and stay
    std::vector<NodeRoute::Candidate> const candidates =
        every.Priced(f.needs, CostsAt(graph, f.p.PlaceOf(1), TravelRoute::UNREACHED, true));
    auto const valueOf = [&candidates](std::uint32_t node)
    {
        NodeRoute::Candidate const* candidate = Find(candidates, node);
        return candidate ? Route::StopValue(candidate->offer->worth, candidate->seconds / SECONDS_PER_MINUTE,
                                            candidate->offer->pricedMinutes)
                         : 0.0f;
    };
    std::uint32_t bestFar = 0;
    for (NodeRoute::Candidate const& candidate : candidates)
        if ((candidate.mapId != MAP_A || candidate.seconds > BOUND_SECONDS) &&
            (!bestFar || valueOf(candidate.node) > valueOf(bestFar)))
            bestFar = candidate.node;
    TravelRoute::NodeCosts const fromAcross = CostsAt(graph, f.p.PlaceOf(11), BOUND_SECONDS, true);
    auto const reached = [&](std::uint32_t node) { return fromAcross.seconds[graph.IndexOfId(node)] <= BOUND_SECONDS; };
    Check(bestFar == 11 && plan.farRoutes.size() == 2 && plan.farRoutes[0].stops[0].order.node == 11,
          "far: the first far place is the far node with the most worth per minute of trip and stay (the harness's: "
          "node " +
              std::to_string(bestFar) +
              "): " + (plan.farRoutes.empty() ? std::string("none") : RouteText(plan.farRoutes[0])));
    Check(plan.farRoutes.size() == 2 && plan.farRoutes[1].stops[0].order.node == 3 && valueOf(12) > valueOf(3) &&
              reached(12) && !reached(3),
          "far: the second far place is the best far node the first one's search did not reach (node 12, worth more "
          "per minute than node 3, lies within it)");

    // The first far route: from node 11 to node 12, on map B within the bound of node 11, each stop begun before the
    // trip plus the horizon
    if (!plan.farRoutes.empty())
    {
        NodeRoute::Plan const& across = plan.farRoutes[0];
        float const trip = across.stops[0].order.walkMinutes;
        bool within = across.stops.size() == 2 && across.stops[1].order.node == 12 &&
                      across.stops.size() <= farAsk.maxStops && trip * SECONDS_PER_MINUTE > 0.0f;
        float begun = 0.0f;
        for (std::size_t k = 0; within && k < across.stops.size(); ++k)
        {
            QuestOrder const& order = across.stops[k].order;
            within = order.mapId == MAP_B && order.cell == FieldCellKeyAt(MAP_B, order.x, order.y);
            if (k)
                within = within && reached(order.node) && order.walkMinutes <= farAsk.boundMinutes &&
                         begun < trip + farAsk.horizonMinutes;
            begun += order.walkMinutes + order.pricedMinutes;
        }
        Check(within,
              "far: the far route's stops lie on its map within the bound of its first node, each begun "
              "before the trip plus the horizon: " +
                  RouteText(across));
    }

    // One far place: the first of two, the same near route
    farAsk.farPlaces = 1;
    NodeRoute::Plan const one = FarRouteOf(f, farAsk);
    Check(one.farRoutes.size() == 1 && plan.farRoutes.size() == 2 &&
              RouteText(one.farRoutes[0]) == RouteText(plan.farRoutes[0]) && RouteText(one) == RouteText(today),
          "far: with one far place it is the first of two, and the near route is today's");
    farAsk.farPlaces = 2;

    // Deadly ground at node 11: no far place there, none of the far routes stops there
    DeadlyAt const acrossDeadly = [](Place const& place, std::uint8_t, std::uint8_t)
    { return place.map == MAP_B && place.x == 300.0f; };
    NodeRoute::Ask deadlyAsk = farAsk;
    deadlyAsk.deadly = &acrossDeadly;
    NodeRoute::Plan const shunned = FarRouteOf(f, deadlyAsk);
    bool shunnedOk = !shunned.farRoutes.empty() && shunned.farRoutes[0].stops[0].order.node == 12;
    for (NodeRoute::Plan const& far : shunned.farRoutes)
        shunnedOk = shunnedOk && !StopsAt(far, 11);
    Check(shunnedOk, "far: a node on deadly ground is no far place and no stop of a far route: " +
                         (shunned.farRoutes.empty() ? std::string("none") : RouteText(shunned.farRoutes[0])));

    // A far hand-in alone: a route of one stop
    f.needs = {VisitNeed(84, NeedKind::HandIn, BEYOND, 40.0f)};
    NodeRoute::Plan const lone = FarRouteOf(f, farAsk);
    Check(lone.stops.empty() && lone.farRoutes.size() == 1 && lone.farRoutes[0].stops.size() == 1 &&
              lone.farRoutes[0].stops[0].order.node == 3 &&
              lone.farRoutes[0].stops[0].order.word == QuestOrderWord::HandIn,
          "far: a far hand-in alone is a route of one stop: " +
              (lone.farRoutes.empty() ? std::string("none") : RouteText(lone.farRoutes[0])));

    // Nothing far: no far route
    f.needs = {KillNeed(80, NEAR_KILL, 2, 10.0f)};
    NodeRoute::Plan const none = FarRouteOf(f, farAsk);
    Check(none.farRoutes.empty() && none.stops.size() == 1 && none.stops[0].order.node == 2,
          "far: with no far node there is no far route");
}

// Questing-3 QT45b (QT.38): the far places picked by the bot's own factors (NodeRoute::FarPick). The far world with
// node 3 in zone 40 (and nodes 1, 2, 4, the nearest zoned node's) and node 11 in zone 50 (node 12 too), node 3's kills
// worth as much as node 11's. The least curious bot that has seen both zones picks as today; an explorer counts no
// trip and a farther zone more, so node 3 comes first and node 11, which node 3's search does not reach, second; a
// curious bot that has not seen zone 40 picks by its counted trip and the unseen zone's bonus. Each pick is the pure
// rule's best far candidate (FarTaste::PickValue), and the near route stays today's
void FarPickOf()
{
    Fixed f;
    FarPlanting(f);
    std::uint32_t const at3 = f.p.Spawn(3, FieldKind::Object, FAR_MARK_A);
    std::uint32_t const at11 = f.p.Spawn(11, FieldKind::Object, FAR_MARK_B);
    std::uint32_t const at4 = f.p.Spawn(4, FieldKind::Object, FAR_MARK_C);
    std::uint32_t const at2 = f.p.Spawn(2, FieldKind::Object, FAR_MARK_D);
    PlantFixed(f, "far pick world");
    f.ask = RouteAsk(f.p.PlaceOf(1));
    f.needs = {KillNeed(80, NEAR_KILL, 2, 10.0f), KillNeed(81, ACROSS, 4, 30.0f), KillNeed(82, BESIDE, 2, 20.0f),
               KillNeed(83, BEYOND, 4, 30.0f)};
    TravelGraph const& graph = f.world.graph;
    QuestIndex zoneIndex;
    QuestPlace markA;
    markA.spawn = at3;
    markA.isObject = true;
    markA.zoneId = 40;
    QuestPlace markB = markA;
    markB.spawn = at11;
    markB.zoneId = 50;
    QuestPlace markC = markA;
    markC.spawn = at4;
    markC.zoneId = 70;
    zoneIndex.places = {markA, markB, markC};
    NodeZones const zones = NodeZones::Build(graph, *f.world.targets, zoneIndex);
    auto const zoneAt = [&graph](NodeZones const& of, std::uint32_t id) { return of.ZoneOf(graph.IndexOfId(id)); };
    Check(zoneAt(zones, 3) == 40 && zoneAt(zones, 11) == 50 && zoneAt(zones, 12) == 50 && zoneAt(zones, 1) == 70 &&
              zoneAt(zones, 2) == 70,
          "far pick: nodes 3, 11 and 4 have the zones of their marks, node 12 node 11's, nodes 1 and 2 node 4's (the "
          "bot's zone 70)");
    std::vector<std::uint32_t> const bothSeen{40, 50};
    std::vector<std::uint32_t> const homeSeen{50};

    NodeRoute::Ask farAsk = f.ask;
    farAsk.farPlaces = 2;
    NodeRoute::Plan const today = FarRouteOf(f, farAsk);
    auto const farText = [](NodeRoute::Plan const& plan)
    {
        std::string text;
        for (NodeRoute::Plan const& route : plan.farRoutes)
            text += "[" + RouteText(route) + "]";
        return text.empty() ? std::string("none") : text;
    };
    auto const firstNode = [](NodeRoute::Plan const& plan, std::size_t k)
    { return k < plan.farRoutes.size() ? plan.farRoutes[k].stops[0].order.node : 0u; };

    NodeRoute::OfferAsk everyAsk = AskOf(nullptr);
    everyAsk.everyMap = true;
    NodeRoute::Offers every(*f.world.targets, graph, everyAsk);
    every.List(f.needs);
    std::vector<NodeRoute::Candidate> const candidates =
        every.Priced(f.needs, CostsAt(graph, f.p.PlaceOf(1), TravelRoute::UNREACHED, true));
    // The pure rule's best far candidate for a pick (QT.39: of any zone but the bot's; zone 0: of the zone given)
    auto const bestIn = [&](NodeRoute::FarPick const& pick, std::uint32_t only)
    {
        std::uint32_t best = 0;
        float bestValue = 0.0f;
        for (NodeRoute::Candidate const& candidate : candidates)
        {
            std::uint32_t const zone = pick.zones->ZoneOf(candidate.index);
            if (!zone || zone == pick.zone || (only && zone != only))
                continue;
            bool const unseen = zone && !std::binary_search(pick.seenZones.begin(), pick.seenZones.end(), zone);
            float const value =
                FarTaste::PickValue(candidate.offer->worth, candidate.seconds / SECONDS_PER_MINUTE,
                                    candidate.offer->pricedMinutes, zone, unseen, pick.bot, pick.numbers);
            if (value > bestValue)
            {
                best = candidate.node;
                bestValue = value;
            }
        }
        return best;
    };
    auto const bestOf = [&](NodeRoute::FarPick const& pick) { return bestIn(pick, 0); };
    auto const pickedBy = [&](NodeRoute::FarPick const& pick)
    {
        NodeRoute::Ask ask = farAsk;
        ask.farPick = &pick;
        return FarRouteOf(f, ask);
    };

    NodeRoute::FarPick const plain{.bot = {.guid = 7, .curiosity = -1.0f, .explorer = false},
                                   .numbers = FarTaste::FIRST_NUMBERS,
                                   .zones = &zones,
                                   .seenZones = bothSeen,
                                   .zone = 70};
    NodeRoute::Plan const plainPlan = pickedBy(plain);
    Check(firstNode(today, 0) == 11 && farText(plainPlan) == farText(today) && RouteText(plainPlan) == RouteText(today),
          "far pick: the least curious bot that has seen both zones picks as today: " + farText(plainPlan));

    NodeRoute::FarPick explorer = plain;
    explorer.bot.curiosity = 0.0f;
    explorer.bot.explorer = true;
    NodeRoute::Plan const explored = pickedBy(explorer);
    Check(bestOf(explorer) == 3 && firstNode(explored, 0) == 3 && firstNode(explored, 1) == bestIn(explorer, 50) &&
              explored.farRoutes.size() == 2 && RouteText(explored) == RouteText(today),
          "far pick: an explorer counts no trip and the farther zone more: node 3 first (the rule's node " +
              std::to_string(bestOf(explorer)) +
              "), zone 50's best second, the near route today's: " + farText(explored));

    NodeRoute::FarPick curious = plain;
    curious.bot.curiosity = 1.0f;
    curious.seenZones = homeSeen;
    NodeRoute::Plan const curiousPlan = pickedBy(curious);
    Check(bestOf(curious) != 0 && firstNode(curiousPlan, 0) == bestOf(curious) &&
              RouteText(curiousPlan) == RouteText(today),
          "far pick: a curious bot's first far place is the rule's best with half the trip and the unseen zone's "
          "bonus (node " +
              std::to_string(bestOf(curious)) + "): " + farText(curiousPlan));

    // QT45b round 4 (QT.39): a move may go to any other zone, near or far. With node 2 (1000 yd, within the bound) in
    // a zone of its own (60), node 2 is a far place too; each zone gives one place, its best node, so node 12 none
    // beside node 11; the bot's own zone gives none; the near route stays today's
    QuestPlace markD = markA;
    markD.spawn = at2;
    markD.zoneId = 60;
    QuestIndex nearIndex = zoneIndex;
    nearIndex.places.push_back(markD);
    NodeZones const nearZones = NodeZones::Build(graph, *f.world.targets, nearIndex);
    Check(zoneAt(nearZones, 2) == 60 && zoneAt(nearZones, 1) == 70 && zoneAt(nearZones, 3) == 40,
          "far pick: node 2 has zone 60, the bot's node 1 still zone 70");
    auto const firstsOf = [&](NodeRoute::Plan const& plan)
    {
        std::vector<std::uint32_t> firsts;
        for (std::size_t k = 0; k < plan.farRoutes.size(); ++k)
            firsts.push_back(firstNode(plan, k));
        std::sort(firsts.begin(), firsts.end());
        return firsts;
    };
    NodeRoute::FarPick neighbour = plain;
    neighbour.zones = &nearZones;
    NodeRoute::Ask fourAsk = farAsk;
    fourAsk.farPlaces = 4;
    NodeRoute::Plan const four = [&]()
    {
        NodeRoute::Ask ask = fourAsk;
        ask.farPick = &neighbour;
        return FarRouteOf(f, ask);
    }();
    Check(firstsOf(four) == std::vector<std::uint32_t>{2, 3, bestIn(neighbour, 50)} &&
              firstNode(four, 0) == bestOf(neighbour) && RouteText(four) == RouteText(today),
          "far pick (QT.39): 4 asked, one place per zone: node 2 within the bound, node 3 and zone 50's best, the "
          "rule's best (node " +
              std::to_string(bestOf(neighbour)) + ") first, the near route today's: " + farText(four));
    NodeRoute::FarPick atNeighbour = neighbour;
    atNeighbour.zone = 60;
    NodeRoute::Plan const fromNeighbour = [&]()
    {
        NodeRoute::Ask ask = fourAsk;
        ask.farPick = &atNeighbour;
        return FarRouteOf(f, ask);
    }();
    Check(firstsOf(fromNeighbour) == std::vector<std::uint32_t>{3, bestIn(atNeighbour, 50)},
          "far pick (QT.39): a bot in zone 60 gets no far place there (node 2), zone 70 has none: " +
              farText(fromNeighbour));
    NodeRoute::Plan const one = [&]()
    {
        NodeRoute::Ask ask = fourAsk;
        ask.farPlaces = 1;
        ask.farPick = &neighbour;
        return FarRouteOf(f, ask);
    }();
    Check(one.farRoutes.size() == 1 && firstNode(one, 0) == bestOf(neighbour),
          "far pick (QT.39): 1 asked gives the rule's best zone's place: " + farText(one));
}

// Planner-2 PT3: the far lane leaves the near route and its first step's choices as they are. Quest 83's giver at
// node 2, its eight boars at node 3, 400 yd beyond; a bound of 2 minutes (840 yd). `beyond`: the giver 600 yd from the
// bot, so the boars are beyond the bound (the far lane's first search has none); else 300 yd, and quest 95, given
// only across the water (a far take), wants eight kills at node 3 too, which the near look ahead must not price
void FarLaneNearLook()
{
    for (bool const beyond : {true, false})
    {
        Fixed f;
        float const giverYards = beyond ? 600.0f : 300.0f;
        f.p.Node(1, 0.0f, 0.0f);
        f.p.Node(2, giverYards, 0.0f);
        f.p.Node(3, giverYards + 400.0f, 0.0f);
        f.p.Node(11, 300.0f, 0.0f, 0.0f, MAP_B);
        f.p.Link(1, 2);
        f.p.Link(2, 3);
        f.p.Spawn(2, FieldKind::Creature, CLERK);
        f.p.Spawns(3, BOAR, 8);
        f.p.Spawns(3, ACROSS, 8);
        f.p.Spawn(11, FieldKind::Creature, FAR_GIVER);
        PlantFixed(f, "the far lane's near look");
        QuestRecord boars = PullQuest(83, BOAR);
        boars.givers = {0};
        QuestRecord across = PullQuest(95, ACROSS);
        across.givers = {1};
        f.index = FixedIndex({boars, across});
        f.index.places.push_back(PlaceAt(CLERK, MAP_A, giverYards, 0.0f));
        f.index.places.push_back(PlaceAt(FAR_GIVER, MAP_B, 300.0f, 0.0f));
        f.ask = RouteAsk(f.p.PlaceOf(1));
        f.ask.pricing.level = 10;
        f.ask.boundMinutes = 2.0f;
        std::vector<Need> today;
        if (std::optional<Need> take = TakeNeed(f.index, f.index.quests[0], 0, f.ask.pricing, MAP_A))
            today.push_back(std::move(*take));
        std::vector<Need> withFar = today;
        std::vector<std::uint32_t> const farTakes = {95};
        if (!beyond)
            if (std::optional<Need> take = TakeNeed(f.index, f.index.quests[1], 0, f.ask.pricing))
                withFar.push_back(std::move(*take));
        auto const build =
            [&f](std::vector<Need> const& needs, std::size_t farPlaces, std::span<std::uint32_t const> takes)
        {
            NodeRoute::Meter meter;
            std::vector<NodeRoute::ListedChoice> listed;
            meter.choices = &listed;
            f.needs = needs;
            NodeRoute::Ask ask = f.ask;
            ask.farPlaces = farPlaces;
            ask.farTakes = takes;
            ask.meter = &meter;
            std::string text = RouteText(FarRouteOf(f, ask)) + " | choices";
            for (NodeRoute::ListedChoice const& one : listed)
                text += " " + std::to_string(one.node) + " at " + std::to_string(one.value);
            return text;
        };
        std::string const near = build(today, 0, {});
        std::span<std::uint32_t const> const asked = beyond ? std::span<std::uint32_t const>{} : farTakes;
        std::string const far = build(withFar, 2, asked);
        std::string const what = beyond ? "its work beyond the bound" : "a far take's work at its work's node";
        Check(far == near && withFar.size() == (beyond ? 1u : 2u),
              "far (PT3): a take, " + what + ": the near route and its choices are those without the far lane: " + far +
                  " / " + near);
    }
}

// The far lane's takes (GoalRoute.h): quest 95 is given at node 11 across the water and the game lets the bot take
// it. Without the lane the bot on map A is offered nothing; with it the far route takes the quest there, its take
// counted in the meter. A sick bot gets no far route
void GoalFarTakes()
{
    Fixed f;
    FarWorld(f);
    QuestGather gather;
    gather.quests = {MakeQuest(95, 500, {MakeObjective(ObjectiveKind::Kill, ACROSS, 4, 0)})};
    gather.places = {PlaceAt(FAR_GIVER, MAP_B, 300.0f, 0.0f)};
    gather.relations = {{95, FAR_GIVER, false, false}};
    f.index = QuestIndex::Build(gather);
    RouteContext context;
    context.quests = &f.index;
    Snapshot bot = TakeFixture::Answered(GoalBot(10, 0, f.p.PlaceOf(1), {}), context);
    bot.route.allowTransport = true;
    auto const build = [&](Goals::Situation const& situation, std::size_t farPlaces, NodeRoute::Meter* meter)
    {
        GoalRoute::Depth depth;
        depth.farPlaces = farPlaces;
        return GoalRoute::Build(f.world.graph, *f.world.targets, NodeSearch(f.world.graph, bot.route, {}), bot, context,
                                situation, {}, meter, depth);
    };
    Goals::Situation healthy;
    NodeRoute::Meter todayMeter;
    Goals::RoutePlan const today = build(healthy, 0, &todayMeter);
    NodeRoute::Meter farMeter;
    Goals::RoutePlan const far = build(healthy, 2, &farMeter);
    Check(today.orders.empty() && today.farRoutes.empty() && todayMeter.takes == 0,
          "far takes: without the far lane a quest given on another map is no take: " + GoalText(today, {}));
    Check(far.orders.empty() && far.farRoutes.size() == 1 && !far.farRoutes[0].orders.empty() &&
              far.farRoutes[0].orders[0].node == 11 && far.farRoutes[0].orders[0].mapId == MAP_B &&
              Expects(far.farRoutes[0].orders[0], 95, TAKE) && farMeter.takes == 1,
          "far takes: with the far lane the game's answer on every map gives the far route its take, counted in the "
          "meter: " +
              (far.farRoutes.empty() ? std::string("none") : GoalText(far.farRoutes[0], {})));
    Goals::Situation sick = healthy;
    sick.sickSafePlace = [](std::uint32_t, float, float, std::uint32_t, std::uint32_t) { return true; };
    Goals::RoutePlan const sickRoute = build(sick, 2, nullptr);
    Check(sickRoute.safeVisits && sickRoute.farRoutes.empty(), "far takes: a sick bot gets no far route");
}

// Questing-3 QT3a (design 4, 5): the far route's move in the far world with the nodes' zones (node 11 in zone 50 and
// node 12 with it, the bot's node 4 in zone 70 and nodes 1 to 3 with it). Quest 95 is given at node 11, quest 96 at
// node 11 and by a giver at node 2 hostile to the bot's side. The far route's move has node 11's zone, its walk as the
// trip, the zone's content (both quests' worth) and WorthOfMove's worth per minute at the route's rate from arrival;
// the plan offers it as quest:route_11 at that worth per minute. A seen zone is not unseen; without the zones no move
// is worth anything. Quest 96's hostile giver gives no take (QT2's gap): it is taken at node 11, and once the giver is
// friendly at node 2. The held needs count in every zone of their nodes, a take in none. Questing-4 QU39: a take counts
// nothing itself; the stop that takes a quest works the kills the take opens at its node in the same stay (QU.32), so
// the far route counts the kills at node 11. Quest 96 wants two kills at node 2 too, so its friendly giver there is a
// near take worth its stay (its kills across the water are no near stop)
void GoalFarMoves()
{
    constexpr std::uint32_t BOTH_SIDES = 96;
    constexpr std::uint32_t HOSTILE_GIVER = 849;
    constexpr std::uint32_t FAR_ZONE = 50;
    constexpr std::uint32_t HOME_ZONE = 70;
    Fixed f;
    FarPlanting(f);
    std::uint32_t const at11 = f.p.Spawn(11, FieldKind::Object, FAR_MARK_B);
    std::uint32_t const at4 = f.p.Spawn(4, FieldKind::Object, FAR_MARK_C);
    f.p.Spawn(2, FieldKind::Creature, HOSTILE_GIVER);
    PlantFixed(f, "far moves world");
    TravelGraph const& graph = f.world.graph;
    QuestGather gather;
    gather.quests = {MakeQuest(95, 500, {MakeObjective(ObjectiveKind::Kill, ACROSS, 4, 0)}),
                     MakeQuest(BOTH_SIDES, 500,
                               {MakeObjective(ObjectiveKind::Kill, ACROSS, 4, 0),
                                MakeObjective(ObjectiveKind::Kill, NEAR_KILL, 2, 0)})};
    gather.places = {PlaceAt(FAR_GIVER, MAP_B, 300.0f, 0.0f), PlaceAt(HOSTILE_GIVER, MAP_A, 1000.0f, 0.0f)};
    gather.relations = {{95, FAR_GIVER, false, false},
                        {BOTH_SIDES, FAR_GIVER, false, false},
                        {BOTH_SIDES, HOSTILE_GIVER, false, false}};
    f.index = QuestIndex::Build(gather);
    for (QuestPlace& place : f.index.places)
    {
        place.zoneId = place.mapId == MAP_B ? FAR_ZONE : HOME_ZONE;
        if (place.entry == HOSTILE_GIVER)
            place.hostileTo = 1u << 0;
    }
    QuestIndex zoneIndex;
    QuestPlace markB;
    markB.spawn = at11;
    markB.isObject = true;
    markB.zoneId = FAR_ZONE;
    QuestPlace markC = markB;
    markC.spawn = at4;
    markC.zoneId = HOME_ZONE;
    zoneIndex.places = {markB, markC};
    NodeZones const zones = NodeZones::Build(graph, *f.world.targets, zoneIndex);
    RouteContext context;
    context.quests = &f.index;
    Snapshot bot = TakeFixture::Answered(GoalBot(10, 0, f.p.PlaceOf(1), {}), context);
    bot.route.allowTransport = true;
    Goals::Situation situation;
    auto const build = [&](NodeZones const* with, std::span<std::uint32_t const> seen)
    {
        GoalRoute::Depth depth;
        depth.farPlaces = 2;
        depth.zones = with;
        depth.seenZones = seen;
        return GoalRoute::Build(graph, *f.world.targets, NodeSearch(graph, bot.route, {}), bot, context, situation, {},
                                nullptr, depth);
    };
    auto const takes = [](Goals::RoutePlan const& route, std::uint32_t quest)
    {
        return std::any_of(route.orders.begin(), route.orders.end(),
                           [quest](QuestOrder const& order) { return Expects(order, quest, TAKE); });
    };

    Goals::RoutePlan const plan = build(&zones, {});
    bool const farTaken = plan.farRoutes.size() == 1 && !plan.farRoutes[0].orders.empty() &&
                          plan.farRoutes[0].orders[0].node == 11 && Expects(plan.farRoutes[0].orders[0], 95, TAKE) &&
                          Expects(plan.farRoutes[0].orders[0], BOTH_SIDES, TAKE);
    Check(farTaken && !takes(plan, BOTH_SIDES),
          "far moves: a quest whose giver on the bot's map is hostile to its side is taken at its far giver: " +
              (plan.farRoutes.empty() ? std::string("none") : GoalText(plan.farRoutes[0], {})));
    for (QuestPlace& place : f.index.places)
        place.hostileTo = 0;
    Goals::RoutePlan const friendly = build(&zones, {});
    Check(takes(friendly, BOTH_SIDES),
          "far moves: with the giver friendly it is a near take: " + GoalText(friendly, {}));
    for (QuestPlace& place : f.index.places)
        if (place.entry == HOSTILE_GIVER)
            place.hostileTo = 1u << 0;

    if (!farTaken)
        return;
    Goals::RoutePlan const& route = plan.farRoutes[0];
    Goals::FarMove const& move = route.move;
    GoalRoute::Depth const plainDepth;
    QuestFields::Pricing const pricing = GoalRoute::PricingOf(bot, context, plainDepth);
    float const content =
        QuestWorth(*f.index.Find(95), pricing, f.index) + QuestWorth(*f.index.Find(BOTH_SIDES), pricing, f.index);
    float const trip = route.orders[0].walkMinutes;
    FarTaste::MoveWorth const expected =
        FarTaste::WorthOfMove({.rate = FarTaste::RateOf(route.worth, route.minutes, trip),
                               .content = content,
                               .tripMinutes = trip,
                               .unseen = true,
                               .zone = FAR_ZONE},
                              pricing.tasteBot, FarTaste::FIRST_NUMBERS);
    Check(move.zone == FAR_ZONE && trip > 0.0f && move.tripMinutes == trip && move.unseen &&
              Near(move.content, content) && move.perMinute > 0.0f && Near(move.perMinute, expected.perMinute) &&
              Near(move.countedTrip, expected.countedTrip) && Near(move.contentMinutes, expected.contentMinutes) &&
              move.taste == 1.0f,
          "far moves: the far route's move has its far node's zone, its walk as the trip, the zone's content and "
          "WorthOfMove's worth per minute: zone " +
              std::to_string(move.zone) + " trip " + std::to_string(move.tripMinutes) + " content " +
              std::to_string(move.content) + "/" + std::to_string(content) + " per minute " +
              std::to_string(move.perMinute) + "/" + std::to_string(expected.perMinute));
    std::vector<std::uint32_t> const seenFar{FAR_ZONE};
    Goals::RoutePlan const seen = build(&zones, seenFar);
    Goals::RoutePlan const zoneless = build(nullptr, {});
    Check(!seen.farRoutes.empty() && !seen.farRoutes[0].move.unseen && !zoneless.farRoutes.empty() &&
              zoneless.farRoutes[0].move.perMinute == 0.0f && zoneless.farRoutes[0].move.zone == 0,
          "far moves: a zone the bot has seen is not unseen; without the nodes' zones no move is worth anything");

    Goals::Situation offered = situation;
    offered.route = &plan;
    Goals::Ranked const ranked = Goals::Rank(bot, offered);
    auto const it = std::find_if(ranked.options.begin(), ranked.options.end(), [](Goals::Option const& one)
                                 { return one.targetType == Goals::TargetType::Route && one.target == 11; });
    Check(it != ranked.options.end() && Goals::ChoiceWord(*it) == "quest:route_11" &&
              it->reason == std::string(Goals::ROUTE_FAR_REASON) + "_other_map" &&
              Near(it->valuePerMinute, move.perMinute),
          "far moves: the plan offers the far route as quest:route_11 at its move's worth per minute");

    std::vector<Need> const needs = {
        KillNeed(81, ACROSS, 4, 30.0f), KillNeed(82, BESIDE, 2, 20.0f), KillNeed(80, NEAR_KILL, 2, 10.0f),
        Need{95, TAKE, NeedKind::Take, {{FieldKind::Creature, FAR_GIVER, 1.0f}}, 1, 50.0f, TAKE_SECONDS, {}}};
    std::vector<ZoneWorth> const held = GoalRoute::HeldByZone(graph, *f.world.targets, zones, needs);
    float farHeld = 0.0f;
    float homeHeld = 0.0f;
    for (ZoneWorth const& one : held)
        (one.zone == FAR_ZONE ? farHeld : homeHeld) += one.worth;
    Check(held.size() == 3 && Near(farHeld, 160.0) && Near(homeHeld, 20.0),
          "far moves: the held needs count in the zones of their nodes, the take in none: " + std::to_string(farHeld) +
              " " + std::to_string(homeHeld));
}

// PY27 (PY.13): the choice of a continent. The bot at node 1 on map A has a quest with its giver and kills at node 2
// and one across the water. A bot the near quest still pays stays, its near route before any far option; a bot that
// outgrew it (the quest grey) picks the far route
void GoalContinentPick()
{
    constexpr std::uint32_t NEAR_GIVER = 850;
    constexpr std::uint32_t NEAR_QUEST = 97;
    constexpr std::uint32_t FAR_ZONE = 50;
    constexpr std::uint32_t HOME_ZONE = 70;
    for (bool const outgrown : {false, true})
    {
        Fixed f;
        FarPlanting(f);
        std::uint32_t const at11 = f.p.Spawn(11, FieldKind::Object, FAR_MARK_B);
        std::uint32_t const at2 = f.p.Spawn(2, FieldKind::Object, FAR_MARK_D);
        f.p.Spawn(2, FieldKind::Creature, NEAR_GIVER);
        PlantFixed(f, "continent pick world");
        QuestGather gather;
        gather.quests = {MakeQuest(NEAR_QUEST, 500, {MakeObjective(ObjectiveKind::Kill, NEAR_KILL, 4, 0)}),
                         MakeQuest(95, 500, {MakeObjective(ObjectiveKind::Kill, ACROSS, 4, 0)})};
        gather.quests[0].level = outgrown ? 1 : 0;  // 1 is grey to a level 10 bot, 0 is the bot's own level
        gather.places = {PlaceAt(FAR_GIVER, MAP_B, 300.0f, 0.0f), PlaceAt(NEAR_GIVER, MAP_A, 1000.0f, 0.0f)};
        gather.relations = {{95, FAR_GIVER, false, false}, {NEAR_QUEST, NEAR_GIVER, false, false}};
        f.index = QuestIndex::Build(gather);
        for (QuestPlace& place : f.index.places)
            place.zoneId = place.mapId == MAP_B ? FAR_ZONE : HOME_ZONE;
        QuestIndex zoneIndex;
        QuestPlace markB;
        markB.spawn = at11;
        markB.isObject = true;
        markB.zoneId = FAR_ZONE;
        QuestPlace markD = markB;
        markD.spawn = at2;
        markD.zoneId = HOME_ZONE;
        zoneIndex.places = {markB, markD};
        NodeZones const zones = NodeZones::Build(f.world.graph, *f.world.targets, zoneIndex);
        RouteContext context;
        context.quests = &f.index;
        Snapshot bot = TakeFixture::Answered(GoalBot(10, 0, f.p.PlaceOf(1), {}), context);
        bot.route.allowTransport = true;
        Goals::Situation situation;
        GoalRoute::Depth depth;
        depth.farPlaces = 2;
        depth.zones = &zones;
        Goals::RoutePlan const plan =
            GoalRoute::Build(f.world.graph, *f.world.targets, NodeSearch(f.world.graph, bot.route, {}), bot, context,
                             situation, {}, nullptr, depth);
        situation.route = &plan;
        Goals::Ranked const ranked = Goals::Rank(bot, situation);
        Goals::Option const* pick = ranked.options.empty() ? nullptr : &ranked.options.front();
        bool const route = pick && pick->kind == Goals::GoalKind::Quest && pick->targetType == Goals::TargetType::Route;
        std::string const text = (pick ? Goals::ChoiceWord(*pick) + " " + pick->reason : std::string("none")) + " | " +
                                 GoalText(plan, ranked);
        if (outgrown)
            Check(route && pick->target == 11 && pick->reason == std::string(Goals::ROUTE_FAR_REASON) + "_other_map",
                  "continent pick: a bot that outgrew its continent picks the far route: " + text);
        else
            Check(route && pick->reason.rfind(Goals::ROUTE_FAR_REASON, 0) != 0,
                  "continent pick: a bot its near quest still pays stays, the near route first: " + text);
    }
}

// QS24b review, finding 2: the ender at place is read at the speed the search walks. A ready quest worth little has its
// ender 200 yd from the bot, a rich node 300 yd the other way. On a mount (14 yd/s) the search walks to the ender in
// 14 s, which the snapshot's own 7 yd/s would read as 100 yd and at place; at the search's speed it is 200 yd, so the
// rich node goes first. The ender 100 yd away is at place on the mount. The route is asked for one stop: of whole
// routes (questing-3 QT28) the one that hands in on the way ends sooner and would be taken either way
void AtHandMounted()
{
    for (bool const beside : {false, true})
    {
        float const enderX = Mid(0) + (beside ? 100.0f : 200.0f);
        Planting p;
        p.Node(1, Mid(0), Mid(0));
        p.Node(2, enderX, Mid(0));
        p.Node(3, Mid(0) - 300.0f, Mid(0));
        p.Link(1, 2);
        p.Link(1, 3);
        p.Spawn(2, FieldKind::Creature, ENDER);
        p.Spawns(3, WOLF, 8);
        World world;
        Check(Plant(p, world).empty(), "goals: the mounted bot's graph plants");
        QuestGather gather;
        gather.quests = {MakeQuest(90, 10, {MakeObjective(ObjectiveKind::Kill, BOAR, 2, 0)}),
                         MakeQuest(94, 2000, {MakeObjective(ObjectiveKind::Kill, WOLF, 2, 0)})};
        gather.places = {PlaceAt(ENDER, MAP_A, enderX, Mid(0))};
        gather.relations = {{90, ENDER, false, true}};
        QuestIndex const index = QuestIndex::Build(gather);
        Snapshot bot = GoalBot(10, 0, p.PlaceOf(1), {{90, QuestPlan::SLOT_COMPLETE, {2, 0, 0, 0}}, {94, 0, {}}});
        bot.route.runSpeed = MOUNTED_SPEED;
        RouteContext context;
        context.quests = &index;
        context.unlockBonus = Dial(index);
        Goals::Situation situation;
        Goals::RoutePlan const route =
            GoalRoute::Build(world.graph, *world.targets, NodeSearch(world.graph, bot.route, {}),
                             TakeFixture::Answered(bot, context), context, situation, {}, nullptr, GoalRoute::Depth{1});
        bool const handsFirst =
            !route.orders.empty() && route.orders[0].node == 2 && Expects(route.orders[0], 90, HAND_IN);
        bool const wolvesFirst = !route.orders.empty() && route.orders[0].node == 3 && Expects(route.orders[0], 94, 0);
        Check(beside ? handsFirst : wolvesFirst, std::string("goals: mounted, the ender ") +
                                                     (beside ? "100 yd away is at place: the hand-in first: "
                                                             : "200 yd away is not at place: the wolves first: ") +
                                                     GoalText(route, {}));
    }
}

// Questing WQ18a on nodes: the generated routes' worlds as a bot's snapshot, at times mounted. Not through PlanGoals: a
// generated world's index is filled by hand, without the index lookups and without a giver grid, so its
// build lists no take (GoalRouteTakes plans over a built index)
void GoalRoutes(std::uint32_t seed)
{
    Gen gen{std::mt19937(seed ^ GOAL_SALT)};
    Invariant carried{"goals: the route is NodeRoute::Build's of the bot's needs, asked at the search's run speed"};
    Invariant twice{"goals: the same bot and situation give the same route and the same options"};
    Invariant farNear{"goals: with the far lane on (2 far places) the near route is the same, order by order"};
    Invariant shut{"goals: no order the situation's memory keeps out (GoalApply::Remembered, the map thread's test)"};
    Invariant owner{"goals: a route is offered as the route's option when it has an order, and only then"};
    Invariant searches{
        "goals: each step searched once by the job's search; the deadly nodes are the route's; no take "
        "without a giver grid"};
    std::size_t routes = 0;
    std::size_t mounted = 0;
    std::size_t skipped = 0;
    std::size_t gapCount = 0;
    std::size_t const worlds = ROUTE_WORLDS / 2;
    for (std::size_t w = 0; w < worlds; ++w)
    {
        Routed const r = GenerateRoute(gen);
        World world;
        if (!Plant(r.p, world).empty())
        {
            ++skipped;
            continue;
        }
        NodeRoute::Ask const& made = r.ask;
        Snapshot bot = GoalBot(made.level, made.team, {made.mapId, made.x, made.y, made.z}, r.log);
        bot.groupSize = made.groupSize;
        bool const onMount = gen.Chance(0.3f);
        bot.route.runSpeed = onMount ? MOUNTED_SPEED : RUN_SPEED;
        mounted += onMount ? 1 : 0;
        Goals::Situation situation;
        situation.remembered = r.memory;
        Goals::Model const model = Goals::Prepare(bot, situation);
        RouteContext context;
        context.quests = &r.index;
        context.weights = Goals::RouteWeightsFor(model);
        if (made.deadly)
            context.deadly = *made.deadly;
        Snapshot const answered = TakeFixture::Answered(bot, context);
        JobSearch job{NodeSearch(world.graph, bot.route, {})};
        NodeRoute::Meter meter;
        Goals::RoutePlan const route =
            GoalRoute::Build(world.graph, *world.targets, job.Search(), answered, context, situation, {}, &meter);
        situation.route = &route;
        Goals::Ranked const ranked = Goals::Rank(bot, situation);
        std::string const text = GoalText(route, ranked);

        // The same route from the needs as this test states them; an elite quest the bot's own fight strength holds
        // against gives needs alone (groups and guilds WS3a)
        Pricing pricing{context.weights, context.unlockBonus, bot.level, bot.race, bot.cls, bot.upgrades};
        std::array<EliteQuest::Fighter, 1> const self{GoalRoute::FighterOf(bot)};
        pricing.party = EliteQuest::FightStrength(self);
        std::vector<Need> const needs = Needs(r.index, r.log, bot.team, pricing, bot.groupSize);
        NodeRoute::Ask ask;
        ask.mapId = made.mapId;
        ask.x = made.x;
        ask.y = made.y;
        ask.z = made.z;
        ask.level = bot.level;
        ask.team = bot.team;
        ask.deadly = &context.deadly;
        ask.runSpeed = bot.route.runSpeed;
        ask.groupSize = bot.groupSize;
        ask.dryNodes = r.memory.dry;
        ask.shutNodes = r.memory.shut;
        ask.pricing = pricing;
        JobSearch direct{NodeSearch(world.graph, bot.route, {})};
        NodeRoute::Plan const plan =
            NodeRoute::Build(world.graph, *world.targets, r.index, needs, ask, direct.Search());
        carried.Note(SameOrders(route, plan) && route.tie == static_cast<std::uint8_t>(plan.tie), w,
                     text + " / " + RouteText(plan));
        // Questing-3 QT2: with the far lane on (its takes from the whole answer) the near route is the same. A far
        // take no node holds is a gap of its own, so the gaps are not compared
        GoalRoute::Depth farDepth;
        farDepth.farPlaces = 2;
        JobSearch farJob{NodeSearch(world.graph, bot.route, {})};
        Goals::RoutePlan farRoute = GoalRoute::Build(world.graph, *world.targets, farJob.Search(), answered, context,
                                                     situation, {}, nullptr, farDepth);
        farRoute.unreached = route.unreached;
        farNear.Note(SameOrders(farRoute, plan) && farRoute.tie == route.tie && route.farRoutes.empty(), w,
                     GoalText(farRoute, {}));
        routes += route.orders.empty() ? 0 : 1;
        gapCount += route.unreached.size();
        searches.Note(route.walkCalls == job.calls && job.calls == direct.calls && meter.searches == job.calls &&
                          route.deadlyFields == meter.deadlyNodes && meter.takes == 0,
                      w, text);

        JobSearch again{NodeSearch(world.graph, bot.route, {})};
        Goals::RoutePlan const second =
            GoalRoute::Build(world.graph, *world.targets, again.Search(), answered, context, situation);
        Goals::Situation repeat = situation;
        repeat.route = &second;
        twice.Note(GoalText(second, Goals::Rank(bot, repeat)) == text, w, text);

        for (QuestOrder const& order : route.orders)
            shut.Note(!GoalApply::Remembered(r.memory, order), w, text);

        bool const offered = std::any_of(ranked.options.begin(), ranked.options.end(), IsRouteOption);
        owner.Note(ranked.ok && offered == !route.orders.empty(), w, text);
    }
    std::printf("goal routes: seed=%u worlds=%zu skipped=%zu routes=%zu mounted=%zu unreached=%zu\n", seed, worlds,
                skipped, routes, mounted, gapCount);
    for (Invariant const* inv : {&carried, &twice, &shut, &owner, &searches, &farNear})
    {
        std::string what = inv->name;
        if (inv->broken)
            what += " (" + std::to_string(inv->broken) + " of " + std::to_string(inv->checked) + ", first in world " +
                    std::to_string(inv->firstWorld) + ": " + inv->firstWhat + ")";
        Check(inv->checked > 0 && !inv->broken, what);
    }
    Check(skipped * 10 < worlds && routes > worlds / 8 && mounted > 0 && gapCount > 0,
          "goals: the generated worlds give routes, mounted bots and gaps");
}
}  // namespace

// Questing-3 QT45: a node's zone is the zone most of the quest places it holds have (ties: the lower zone), a place
// joined to its node by kind and guid; a node without one takes the nearest zoned node's on its map; a node on a map
// with none stays without, and the stats count each kind
void NodeZonesOf()
{
    Planting p;
    p.Node(1, 0.0f);
    p.Node(2, 100.0f);
    p.Node(3, 220.0f);  // none of its own: node 4 is nearer than node 2
    p.Node(4, 300.0f);
    p.Node(7, 500.0f);
    p.Node(5, 0.0f, 0.0f, 0.0f, MAP_B);  // a map without a zoned node
    p.Node(8, 50.0f, 0.0f, 0.0f, MAP_B);
    p.Link(1, 2);
    p.Link(2, 3);
    p.Link(3, 4);
    p.Link(4, 7);
    p.Link(5, 8);
    std::uint32_t const one = p.Spawn(1, FieldKind::Creature, 700);
    std::uint32_t const twoA = p.Spawn(2, FieldKind::Creature, 701);
    std::uint32_t const twoB = p.Spawn(2, FieldKind::Creature, 702);
    std::uint32_t const twoC = p.Spawn(2, FieldKind::Object, 703);
    std::uint32_t const four = p.Spawn(4, FieldKind::Object, 704);
    std::uint32_t const five = p.Spawn(5, FieldKind::Creature, 705);
    std::uint32_t const sevenA = p.Spawn(7, FieldKind::Creature, 706);
    std::uint32_t const sevenB = p.Spawn(7, FieldKind::Creature, 707);
    World world;
    Check(Plant(p, world).empty(), "node zones: the graph plants");
    auto const place = [](std::uint32_t spawn, bool object, std::uint32_t zone)
    {
        QuestPlace at;
        at.spawn = spawn;
        at.isObject = object;
        at.zoneId = zone;
        return at;
    };
    QuestIndex index;
    // the creature place with the object's guid at node 4 is no member: the guid spaces are the kinds'
    index.places = {place(one, false, 12), place(twoA, false, 14),   place(twoB, false, 14),
                    place(twoC, true, 12), place(four, true, 40),    place(four, false, 77),
                    place(five, false, 0), place(sevenA, false, 20), place(sevenB, false, 19)};
    NodeZones const zones = NodeZones::Build(world.graph, *world.targets, index);
    auto const zoneOf = [&](std::uint32_t id) { return zones.ZoneOf(world.graph.IndexOfId(id)); };
    Check(zoneOf(1) == 12 && zoneOf(2) == 14 && zoneOf(4) == 40 && zoneOf(7) == 19,
          "node zones: a node takes the zone most of its quest places have, the lower on a tie, by kind and guid");
    Check(zoneOf(3) == 40, "node zones: a node without a quest place takes the nearest zoned node's zone");
    Check(zoneOf(5) == 0 && zoneOf(8) == 0, "node zones: a node on a map without a zoned node stays without");
    NodeZoneStats const& stats = zones.Stats();
    Check(stats.nodes == 7 && stats.fromPlaces == 4 && stats.fromNearest == 1 && stats.without == 2,
          "node zones: the stats count the nodes by where their zone came from");
}

int main(int argc, char** argv)
{
    std::uint32_t seed = DEFAULT_SEED;
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    UsersCase();
    FiveAtTwenty();
    RareBelowCamp();
    TwoNeedsOnce();
    WideNeed();
    MemberOfTwoNodes();
    UnreachedAndBound();
    ListingWork();
    MomentTen();
    TwoSources();
    DeadlyGround();
    Kinds();
    PlacesAndTakes();
    GeneratedWorlds(seed);
    FieldThenHandIn();
    FetchThenUse();
    RememberedNodes();
    Empty();
    HandInHere();
    HandInBeside();
    ValleyOrHub();
    ChainOpener();
    PullTakeFirst();
    TakeAtItsNode();
    PullBegunOrNear();
    UpgradeReward();
    ListedChoices();
    FarNodeAndUnreached();
    MemberTakenOnce();
    TieByNode();
    TieKeys();
    OwnAreaPlans();
    HeldFirst();
    ServiceHandIns();
    FailedSearch();
    PricedByWork();
    SeenEmpty();
    SeenEmptyNeighbours();
    CrowdedField();
    CrowdCount();
    LastKillsFirst();
    TestOrderNode();
    GeneratedRoutes(seed);
    DrawSplits();
    DrawStaysInArea();
    HearthWalks();
    GeneratedDraws(seed);
    GoalRouteTakes();
    GoalNoWay();
    GoalUnderWay();
    GoalWantedServices();
    GoalSickVisits();
    GoalOnlyQuest();
    GoalTakeAtItsNode();
    FarPlaces();
    FarPickOf();
    GoalFarTakes();
    FarLaneNearLook();
    GoalFarMoves();
    GoalContinentPick();
    AtHandMounted();
    GoalRoutes(seed);
    NodeZonesOf();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
