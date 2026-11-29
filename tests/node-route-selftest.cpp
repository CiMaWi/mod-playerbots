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
// From quest-fields-selftest.cpp, carried over: zeroField, zeroNeed, finite, spawnsUp, same, covered, sorted, walkUp,
// refuse, noGap (in `covered`), MomentTen, TwoSources, DeadlyGround, Kinds, PlacesAndTakes (its places, now by key,
// and a take). Going with the cells (QS27 deletes them): `ordinary`, LoneRare and every risk part (a node has no
// summary of hostiles: the danger is awareness's), the radius of MomentTen and the far takes of PlacesAndTakes (no
// near and far: a node the search prices is a candidate). Staying there, their code unchanged: emptyLog, perQuest,
// needShape, Colours, Steps, sums, handIn, takeLog, takeRule, ListedAndAlone, KillWorth, WideNeeds (they prove
// QuestFields::Needs, the takes and KillValues).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Mgr/Travel /I src/Ai/Awareness
//     tests/node-route-selftest.cpp

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "DangerRules.h"
#include "KillValues.h"
#include "NodeOffers.h"
#include "NodeTargets.h"
#include "QuestFields.h"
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
    std::vector<FieldSpawn> spawns;  // spawns[guid - 1]
    std::vector<NodeTargetRow> rows;

    void Node(std::uint32_t id, float x, float y = 0.0f, float z = 0.0f, std::uint32_t map = MAP_A)
    {
        nodes.push_back({id, map, x, y, z});
    }

    void Link(std::uint32_t a, std::uint32_t b) { links.emplace_back(a, b); }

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

TravelRoute::NodeCosts CostsAt(TravelGraph const& graph, Place const& from, float boundSeconds)
{
    TravelRoute::Request request;
    request.snapshot.position = {from.map, from.x, from.y, from.z};
    request.snapshot.runSpeed = RUN_SPEED;
    return TravelRoute::CostsFrom(graph, request, TravelRoute::StuckEdges{}, TravelRoute::Params{}, boundSeconds);
}

// --- Needs made by hand

Need KillNeed(std::uint32_t quest, std::uint32_t entry, std::uint32_t left, float worth)
{
    return {quest, 0, NeedKind::Kill, {{FieldKind::Creature, entry, 1.0f}}, left, worth, Circuit::KILL_SECONDS, {}};
}

Need LootNeed(std::uint32_t quest, std::vector<NeedSource> sources, std::uint32_t left, float worth, bool wide = false)
{
    return {quest, 0, NeedKind::Loot, std::move(sources), left, worth, Circuit::ITEM_SECONDS, {}, wide};
}

Need VisitNeed(std::uint32_t quest, NeedKind kind, std::uint32_t entry, float worth)
{
    return {quest,
            kind == NeedKind::Take ? TAKE : HAND_IN,
            kind,
            {{FieldKind::Creature, entry, 1.0f}},
            1,
            worth,
            Circuit::TURNIN_SECONDS,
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
            kind == NeedKind::Explore ? Circuit::EXPLORE_SECONDS : Circuit::KILL_SECONDS,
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
    p.Node(9, 20000.0f);  // 2,857 s at run speed: beyond 30 minutes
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
    std::vector<QuestSlot> const log = {{70, 0, {}}, {73, Circuit::SLOT_COMPLETE, {3, 0, 0, 0}}};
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
    Check(ender && Near(CreditsOf(*ender->offer, 2), 1.0) && Near(ender->offer->worth, 150.0) &&
              ender->offer->visitOnly && Near(ender->offer->seconds, Circuit::TURNIN_SECONDS) &&
              Near(ender->offer->minutes, Route::NPC_STAY_FLOOR_MINUTES),
          "kinds: the hand-in is one credit at its ender's node, a visit of its own seconds");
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
              Near(CreditsOf(*floor->offer, 0), 4.0) && Near(floor->offer->seconds, 4.0 * Circuit::KILL_SECONDS) &&
              floor->offer->kills.empty() && Near(CreditsOf(*explore->offer, 1), 1.0) &&
              Near(explore->offer->seconds, Circuit::EXPLORE_SECONDS) && !explore->offer->visitOnly,
          "place keys: a need no spawn places is worked at the node that holds one of its floors, the explore at its "
          "trigger's node");
    Check(giverAt && Near(CreditsOf(*giverAt->offer, 2), 1.0) && giverAt->offer->visitOnly &&
              Near(giverAt->offer->worth, 500.0 * TAKE_SHARE),
          "a take is one credit at its giver's node, a visit");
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
                                      Circuit::OBJECT_SECONDS,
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
                                      Circuit::KILL_SECONDS,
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
    Invariant finite{
        "every candidate's worth is finite and above 0, its seconds are the search's and within the bound"};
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
            finite.Note(std::isfinite(offer.worth) && offer.worth > 0.0f &&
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
}  // namespace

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
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
