/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The quest targets per travel graph node (questing-2 QS23): the join by kind and guid (the two guid spaces overlap),
// the supply against a brute count on a planted set, a member of two nodes in both, areatriggers and floors as loaded,
// spawns without a node and rows without a spawn counted, both refusals (another graph's node count, an unknown node
// id) and an unknown kind, listed spawns left out, determinism under shuffled input, and the publish latch in either
// order and under a race; a spawn that several creatures share gives all of them, with their shares.
// Standalone:
//   clang-cl /std:c++20 /EHsc /W4 /I src/Ai/World/Rpg /I src/Util tests/node-targets-selftest.cpp

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "NodeTargets.h"
#include "SpawnChances.h"

using namespace Planner;

namespace
{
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

bool Near(float a, double b) { return std::fabs(static_cast<double>(a) - b) < 1e-3; }

constexpr std::uint8_t CREATURE = 0;
constexpr std::uint8_t OBJECT = 1;
constexpr std::uint8_t TRIGGER = 2;
constexpr std::uint8_t FLOOR = 3;

FieldSpawn Spawn(FieldKind kind, std::uint32_t guid, std::uint32_t entry, std::uint32_t respawn = 300,
                 float share = 1.0f)
{
    FieldSpawn s;
    s.kind = kind;
    s.guid = guid;
    s.entry = entry;
    s.respawnSecs = respawn;
    s.share = share;
    return s;
}

NodeTargetRow Row(std::uint32_t node, std::uint8_t kind, std::uint64_t key, std::uint16_t yards)
{
    NodeTargetRow row;
    row.node = node;
    row.kind = kind;
    row.key = key;
    row.walkedYards = yards;
    return row;
}

NodeTargetBuildRow BuildRow(std::uint32_t graphNodes)
{
    NodeTargetBuildRow build;
    build.build = "test";
    build.graphNodes = graphNodes;
    return build;
}

// The graph of the refusal checks: ids 10..19 exist
constexpr std::uint32_t GRAPH_NODES = 10;
bool KnownId(std::uint32_t id) { return id >= 10 && id < 20; }

void JoinAndMembers()
{
    // Guid 7 is both a creature (entry 100) and an object (entry 200)
    std::vector<FieldSpawn> const spawns = {
        Spawn(FieldKind::Creature, 7, 100, 300),  Spawn(FieldKind::Object, 7, 200, 60),
        Spawn(FieldKind::Creature, 8, 100, 600),  Spawn(FieldKind::Creature, 9, 101, 0, 0.5f),
        Spawn(FieldKind::Creature, 11, 102, 120),  // no row: a spawn without a node
    };
    std::vector<NodeTargetRow> const rows = {
        Row(10, CREATURE, 7, 40),
        Row(10, OBJECT, 7, 55),
        Row(10, CREATURE, 8, 90),
        Row(11, CREATURE, 8, 20),
        Row(11, CREATURE, 9, 30),
        Row(12, TRIGGER, 4021, 70),
        Row(12, FLOOR, 1234500203ull, 15),
        Row(13, CREATURE, 99, 10),  // guid 99 was not gathered
        Row(13, OBJECT, 8, 10),     // object 8 was not gathered (creature 8 was): no member
    };
    NodeTargets const t = NodeTargets::Build(BuildRow(GRAPH_NODES), rows, spawns);
    NodeTargetsStats const& s = t.Stats();

    Check(s.rows == 9, "every row read is counted");
    Check(s.rowsWithoutSpawn == 2, "a creature and an object row naming no gathered spawn of their kind are counted");
    Check(s.members == 7, "the rows that join, the areatrigger and the floor are members");
    Check(s.spawnsWithoutNode == 1, "the spawn no row names is counted");
    Check(s.nodes == 3, "nodes 10, 11, 12 have members; node 13 none");
    Check(s.membersByKind[0] == 4 && s.membersByKind[1] == 1 && s.membersByKind[2] == 1 && s.membersByKind[3] == 1,
          "members by kind");

    // The join by kind and guid
    std::span<NodeMember const> const at10 = t.MembersOf(10);
    Check(at10.size() == 3, "node 10 holds three members");
    bool creature7 = false;
    bool object7 = false;
    for (NodeMember const& m : at10)
    {
        if (m.kind == NodeTargetKind::Creature && m.key == 7)
            creature7 = m.entry == 100 && m.walkedYards == 40;
        if (m.kind == NodeTargetKind::Object && m.key == 7)
            object7 = m.entry == 200 && m.walkedYards == 55;
    }
    Check(creature7, "creature guid 7 joins the creature spawn (entry 100)");
    Check(object7, "object guid 7 joins the object spawn (entry 200), not the creature of the same guid");
    Check(!t.Holds(13, NodeTargetKind::Object, 8), "object row 8 does not join creature spawn 8");
    Check(t.MembersOf(13).empty(), "a node whose rows all lack their spawn has no member");

    // A member of two nodes, in both
    Check(t.Holds(10, NodeTargetKind::Creature, 8) && t.Holds(11, NodeTargetKind::Creature, 8),
          "creature 8 is held by nodes 10 and 11");
    std::vector<NodeMember> const of8 = t.NodesOf(NodeTargetKind::Creature, 8);
    Check(of8.size() == 2 && of8[0].node == 10 && of8[0].walkedYards == 90 && of8[1].node == 11 &&
              of8[1].walkedYards == 20,
          "creature 8's nodes with their walked yards, by node");
    Check(t.WalkedYards(11, NodeTargetKind::Creature, 8) == 20, "the walked yards of a member");
    Check(t.WalkedYards(12, NodeTargetKind::Creature, 8) == -1, "no walked yards where the node does not hold it");
    std::vector<std::uint32_t> const of100 = t.NodesOf(FieldKind::Creature, 100);
    Check(of100 == std::vector<std::uint32_t>({10, 11}), "entry 100 stands at nodes 10 and 11");
    Check(t.NodesOf(FieldKind::Object, 200) == std::vector<std::uint32_t>({10}), "object entry 200 at node 10");
    Check(t.NodesOf(FieldKind::Object, 100).empty(), "entry 100 as an object stands nowhere");
    Check(t.NodesOf(FieldKind::Creature, 102).empty(), "the spawn without a node gives its entry no node");

    // The supply per (node, kind, entry)
    std::span<NodeSupply const> const supply10 = t.SupplyOf(10);
    Check(supply10.size() == 2, "node 10: creature 100 and object 200");
    Check(supply10[0].kind == FieldKind::Creature && supply10[0].entry == 100 && supply10[0].spawns == 2 &&
              Near(supply10[0].weight, 2.0) && supply10[0].medianRespawn == 300,
          "node 10 creature 100: two spawns, weight 2, lower median of 300 and 600");
    std::span<NodeSupply const> const supply11 = t.SupplyOf(11);
    Check(supply11.size() == 2 && supply11[1].entry == 101 && Near(supply11[1].weight, 0.5) &&
              supply11[1].medianRespawn == 0,
          "node 11 entry 101: pool weight 0.5, no respawn time gives median 0");

    // Areatriggers and floors as loaded
    Check(t.Holds(12, NodeTargetKind::AreaTrigger, 4021), "the areatrigger is a member as loaded");
    Check(t.Holds(12, NodeTargetKind::Floor, 1234500203ull), "the floor is a member as loaded");
    Check(t.SupplyOf(12).empty(), "areatriggers and floors give no supply");
    Check(!t.Holds(12, NodeTargetKind::Floor, 4021), "an areatrigger's id is not a floor's key");

    // Refusals
    Check(t.Refusal(GRAPH_NODES, "round", KnownId).empty(), "the dataset fits its graph");
    Check(!NodeTargets::Build(BuildRow(GRAPH_NODES + 1), rows, spawns).Refusal(GRAPH_NODES, "", KnownId).empty(),
          "refused: the build row names another node count");
    NodeTargetBuildRow tagged = BuildRow(GRAPH_NODES);
    tagged.graphTag = "round";
    NodeTargets const ofRound = NodeTargets::Build(tagged, rows, spawns);
    Check(ofRound.Refusal(GRAPH_NODES, "round", KnownId).empty(), "the build row names the loaded graph");
    Check(ofRound.Refusal(GRAPH_NODES, "", KnownId).empty(), "a graph without a name refuses no tag");
    std::string const other = ofRound.Refusal(GRAPH_NODES, "another", KnownId);
    Check(other.find("round") != std::string::npos && other.find("another") != std::string::npos,
          "refused: the build row names another graph, the node count being the same");
    std::vector<NodeTargetRow> unknown = rows;
    unknown.push_back(Row(25, CREATURE, 12345, 5));  // an unknown node whose spawn does not even join
    std::string const why =
        NodeTargets::Build(BuildRow(GRAPH_NODES), unknown, spawns).Refusal(GRAPH_NODES, "", KnownId);
    Check(why.find("25") != std::string::npos, "refused: a row names an unknown node id, also when it does not join");
    std::vector<NodeTargetRow> badKind = rows;
    badKind.push_back(Row(10, 7, 1, 5));
    NodeTargets const withBadKind = NodeTargets::Build(BuildRow(GRAPH_NODES), badKind, spawns);
    Check(withBadKind.Stats().unknownKindRows == 1 && !withBadKind.Refusal(GRAPH_NODES, "", KnownId).empty(),
          "refused: a row of an unknown kind");
    Check(withBadKind.Stats().members == s.members, "a row of an unknown kind is no member");
    Check(t.ApproxBytes() > sizeof(NodeTargets), "the size estimate counts the vectors");
}

// A spawn that several creatures share (creature_multispawn): each is a member and a supply of the node, with the share
// of the time it stands there
void SharedSpawns()
{
    std::vector<FieldSpawn> const spawns = {
        Spawn(FieldKind::Creature, 1, 101, 300, 0.5f),  Spawn(FieldKind::Creature, 1, 102, 300, 0.5f),
        Spawn(FieldKind::Creature, 2, 103, 600, 0.25f), Spawn(FieldKind::Creature, 2, 101, 600, 0.25f),
        Spawn(FieldKind::Creature, 2, 104, 600, 0.5f),  Spawn(FieldKind::Creature, 3, 101, 300),
        Spawn(FieldKind::Object, 1, 101, 300),
    };
    std::vector<NodeTargetRow> const rows = {
        Row(10, CREATURE, 1, 10), Row(10, CREATURE, 2, 20), Row(10, CREATURE, 3, 30),
        Row(11, CREATURE, 1, 40), Row(12, OBJECT, 1, 50),
    };
    NodeTargets const t = NodeTargets::Build(BuildRow(GRAPH_NODES), rows, spawns);
    auto const members = [&t](std::uint32_t node)
    {
        std::vector<std::pair<std::uint64_t, std::uint32_t>> found;
        for (NodeMember const& member : t.MembersOf(node))
            found.emplace_back(member.key, member.entry);
        std::sort(found.begin(), found.end());
        return found;
    };
    Check(members(11) == std::vector<std::pair<std::uint64_t, std::uint32_t>>({{1, 101}, {1, 102}}),
          "a spawn of two creatures gives its node both");
    Check(members(10) == std::vector<std::pair<std::uint64_t, std::uint32_t>>(
                             {{1, 101}, {1, 102}, {2, 101}, {2, 103}, {2, 104}, {3, 101}}),
          "a spawn of three creatures gives its node all three");
    Check(members(12).size() == 1, "an object of a shared spawn's guid is its own");
    Check(t.Stats().rowsWithoutSpawn == 0 && t.Stats().spawnsWithoutNode == 0, "every creature of a spawn is joined");
    Check(t.NodesOf(FieldKind::Creature, 102) == std::vector<std::uint32_t>({10, 11}),
          "the second creature of a spawn stands at the spawn's nodes");
    Check(t.NodesOf(FieldKind::Creature, 104) == std::vector<std::uint32_t>({10}),
          "the third creature of a spawn stands at the spawn's node");

    auto const supplyOf = [&t](std::uint32_t node, std::uint32_t entry)
    {
        for (NodeSupply const& supply : t.SupplyOf(node))
            if (supply.entry == entry)
                return supply;
        return NodeSupply{};
    };
    NodeSupply const first = supplyOf(10, 101);
    Check(first.spawns == 3 && Near(first.weight, 1.75) && first.medianRespawn == 300,
          "a creature of two shared spawns and an own one: three places, weight 1.75");
    NodeSupply const third = supplyOf(10, 104);
    Check(third.spawns == 1 && Near(third.weight, 0.5) && third.medianRespawn == 600,
          "the third creature's supply has its own share and the spawn's respawn");

    std::vector<NodeMember> const nodes = t.NodesOf(NodeTargetKind::Creature, 1);
    Check(nodes.size() == 2 && nodes[0].node == 10 && nodes[1].node == 11,
          "a shared spawn's place names each of its nodes once");
    Check(t.WalkedYards(10, NodeTargetKind::Creature, 2) == 20, "a shared spawn's walked yards");
}

// The entries of a spawn and their chances
void SpawnSlots()
{
    auto const chances = [](std::vector<SpawnEntry> const& weighted, float total = 1.0f)
    {
        std::map<std::uint32_t, float> found;
        std::size_t count = 0;
        for (SpawnEntry const& one : ChancesOf(weighted, total))
        {
            found[one.entry] = one.chance;
            ++count;
        }
        return count == found.size() ? found : std::map<std::uint32_t, float>{};
    };
    auto alone = chances({{5, 1.0f}});
    Check(alone.size() == 1 && Near(alone[5], 1.0), "a spawn of one creature always stands as it");
    auto four = chances({{5, 1.0f}, {6, 1.0f}, {7, 1.0f}, {8, 1.0f}});
    Check(four.size() == 4 && Near(four[5], 0.25) && Near(four[8], 0.25), "four creatures of one weight: a quarter each");
    auto unset = chances({{5, 0.0f}, {6, 0.0f}});
    Check(unset.size() == 2 && Near(unset[5], 0.5) && Near(unset[6], 0.5), "weights that are all 0: equal odds");
    auto uneven = chances({{5, 3.0f}, {6, 1.0f}, {7, 0.0f}});
    Check(Near(uneven[5], 0.75) && Near(uneven[6], 0.25) && Near(uneven[7], 0.0), "the weights set the odds");
    auto twice = chances({{5, 1.0f}, {5, 1.0f}, {7, 1.0f}});
    Check(twice.size() == 2 && Near(twice[5], 2.0 / 3) && Near(twice[7], 1.0 / 3),
          "a creature listed twice is named once, with both shares");
    auto rare = chances({{5, 1.0f}, {6, 1.0f}}, 0.4f);
    Check(Near(rare[5], 0.2) && Near(rare[6], 0.2), "a spawn that stands at 40 % shares those out");
}

// A planted world: spawns of a few entries, rows putting each spawn into 0..3 nodes; every lookup against a brute count
void BruteCount()
{
    std::mt19937 rng(20261130u);
    std::uniform_int_distribution<std::uint32_t> entryOf(1, 6);
    std::uniform_int_distribution<std::uint32_t> respawnOf(0, 4);
    std::uniform_int_distribution<std::uint32_t> nodeOf(100, 139);
    std::uniform_int_distribution<std::uint32_t> nodesPerSpawn(0, 3);
    std::uniform_int_distribution<std::uint32_t> yardsOf(0, 100);
    std::vector<FieldSpawn> spawns;
    std::vector<NodeTargetRow> rows;
    for (std::uint32_t guid = 1; guid <= 400; ++guid)
    {
        FieldKind const kind = guid % 3 ? FieldKind::Creature : FieldKind::Object;
        // Overlapping guids: half the objects reuse a creature's guid
        std::uint32_t const key = kind == FieldKind::Object && guid % 2 ? guid - 1 : guid;
        float const share = guid % 5 ? 1.0f : 0.25f;
        spawns.push_back(Spawn(kind, key, entryOf(rng), respawnOf(rng) * 60, share));
        std::set<std::uint32_t> nodes;
        for (std::uint32_t n = nodesPerSpawn(rng); n; --n)
            nodes.insert(nodeOf(rng));
        for (std::uint32_t const node : nodes)
            rows.push_back(Row(node, static_cast<std::uint8_t>(kind), key, static_cast<std::uint16_t>(yardsOf(rng))));
    }
    for (std::uint32_t trigger = 1; trigger <= 20; ++trigger)
        rows.push_back(Row(nodeOf(rng), TRIGGER, trigger, 50));
    NodeTargets const t = NodeTargets::Build(BuildRow(40), rows, spawns);

    // Brute: per (node, kind, entry) every spawn some row names
    std::map<std::tuple<std::uint32_t, FieldKind, std::uint32_t>, std::vector<FieldSpawn const*>> brute;
    std::set<std::pair<FieldKind, std::uint32_t>> namedSpawns;
    for (NodeTargetRow const& row : rows)
    {
        if (row.kind > OBJECT)
            continue;
        for (FieldSpawn const& s : spawns)
            if (static_cast<std::uint8_t>(s.kind) == row.kind && s.guid == row.key)
            {
                brute[{row.node, s.kind, s.entry}].push_back(&s);
                namedSpawns.insert({s.kind, s.guid});
            }
    }
    bool supplyMatches = true;
    std::size_t supplies = 0;
    for (std::uint32_t node = 100; node < 140; ++node)
        for (NodeSupply const& supply : t.SupplyOf(node))
        {
            ++supplies;
            auto const it = brute.find({node, supply.kind, supply.entry});
            if (it == brute.end())
            {
                supplyMatches = false;
                continue;
            }
            double weight = 0.0;
            std::vector<std::uint32_t> respawns;
            for (FieldSpawn const* s : it->second)
            {
                weight += s->share;
                if (s->respawnSecs)
                    respawns.push_back(s->respawnSecs);
            }
            std::sort(respawns.begin(), respawns.end());
            std::uint32_t const median = respawns.empty() ? 0 : respawns[(respawns.size() - 1) / 2];
            supplyMatches = supplyMatches && supply.spawns == it->second.size() && Near(supply.weight, weight) &&
                            supply.medianRespawn == median;
        }
    Check(supplyMatches, "every node's supply equals the brute count (spawns, weight, lower median)");
    Check(supplies == brute.size(), "every brute (node, kind, entry) has its supply");
    Check(t.Stats().spawnsWithoutNode == spawns.size() - namedSpawns.size(), "spawns without a node equal the brute");
    Check(t.Stats().rowsWithoutSpawn == 0, "every planted spawn row joins");

    bool nodesOfMatch = true;
    for (std::uint32_t entry = 1; entry <= 6; ++entry)
        for (FieldKind const kind : {FieldKind::Creature, FieldKind::Object})
        {
            std::vector<std::uint32_t> expected;
            for (auto const& [key, members] : brute)
                if (std::get<1>(key) == kind && std::get<2>(key) == entry)
                    expected.push_back(std::get<0>(key));
            nodesOfMatch = nodesOfMatch && t.NodesOf(kind, entry) == expected;
        }
    Check(nodesOfMatch, "NodesOf by entry equals the brute's nodes");

    bool holdsMatch = true;
    for (NodeTargetRow const& row : rows)
    {
        NodeTargetKind const kind = static_cast<NodeTargetKind>(row.kind);
        holdsMatch =
            holdsMatch && t.Holds(row.node, kind, row.key) && t.WalkedYards(row.node, kind, row.key) == row.walkedYards;
        bool listed = false;
        for (NodeMember const& m : t.NodesOf(kind, row.key))
            listed = listed || m.node == row.node;
        holdsMatch = holdsMatch && listed;
    }
    Check(holdsMatch, "every row is held by its node, with its yards, and listed among its key's nodes");

    // Determinism: the same rows and spawns in another order give the same targets
    std::vector<FieldSpawn> shuffledSpawns = spawns;
    std::vector<NodeTargetRow> shuffledRows = rows;
    std::shuffle(shuffledSpawns.begin(), shuffledSpawns.end(), rng);
    std::shuffle(shuffledRows.begin(), shuffledRows.end(), rng);
    NodeTargets const again = NodeTargets::Build(BuildRow(40), shuffledRows, shuffledSpawns);
    bool same = again.Stats().members == t.Stats().members && again.Stats().supplies == t.Stats().supplies;
    for (std::uint32_t node = 100; node < 140 && same; ++node)
    {
        std::span<NodeSupply const> const a = t.SupplyOf(node);
        std::span<NodeSupply const> const b = again.SupplyOf(node);
        same = a.size() == b.size();
        for (std::size_t i = 0; same && i < a.size(); ++i)
            same = a[i].entry == b[i].entry && a[i].spawns == b[i].spawns && a[i].weight == b[i].weight &&
                   a[i].medianRespawn == b[i].medianRespawn;
    }
    Check(same, "shuffled input gives the same targets, sums included");
}

// PN44: the supplies keep their spawns' points, and the count of those out of sight of the node point
void Spots()
{
    auto const at = [](std::uint32_t guid, std::uint32_t entry, float x, float y, float z)
    {
        FieldSpawn s = Spawn(FieldKind::Creature, guid, entry);
        s.x = x;
        s.y = y;
        s.z = z;
        return s;
    };
    // Node 10 at (0, 0, 0): one of three spawns beyond. Node 11 there too: both beyond, one by height. Node 12: none
    std::vector<FieldSpawn> const spawns = {
        at(1, 100, 30, 40, 0), at(2, 100, 0, 100, 0), at(3, 101, 120, 160, 0),
        at(4, 100, 0, 150, 0), at(5, 100, 60, 0, 90), at(6, 100, 10, 0, 0),
    };
    std::vector<NodeTargetRow> const rows = {
        Row(10, CREATURE, 3, 10), Row(10, CREATURE, 1, 10), Row(10, CREATURE, 2, 10),   Row(11, CREATURE, 4, 10),
        Row(11, CREATURE, 5, 10), Row(12, CREATURE, 6, 10), Row(13, TRIGGER, 4021, 10),
    };
    NodeTargets const t = NodeTargets::Build(BuildRow(GRAPH_NODES), rows, spawns);
    std::span<NodeSupply const> const supply = t.SupplyOf(10);
    Check(supply.size() == 2 && t.SpotsOf(supply[0]).size() == 2 && t.SpotsOf(supply[1]).size() == 1,
          "a supply keeps one point per spawn");
    Check(t.SpotsOf(supply[0])[0].x == 30 && t.SpotsOf(supply[0])[1].y == 100 && t.SpotsOf(supply[1])[0].x == 120,
          "the points are the supply's own, by guid");
    Check(t.SpotsOf(t.SupplyOf(11)[0])[1].z == 90, "the next node's points follow with their height");

    auto const origin = [](std::uint32_t) { return Spot{}; };
    FarSpawns const found = t.BeyondNodePoint(FIELD_SIGHT_YARDS, 10, origin);
    Check(found.fieldNodes == 3 && found.spawns == 6, "three field nodes; an areatrigger's node is none");
    Check(found.nodesBeyond == 2 && found.nodesAllBeyond == 1 && found.spawnsBeyond == 3,
          "beyond 100 yd: at 100 yd is in sight, height counts");
    Check(found.worst.size() == 2 && found.worst[0].node == 11 && found.worst[1].node == 10 &&
              found.worst[1].beyond == 1 && found.worst[1].spawns == 3 && Near(found.worst[1].nearest, 50) &&
              Near(found.worst[1].farthest, 200),
          "the worst node is the one whose nearest spawn is farthest");
    Check(t.BeyondNodePoint(FIELD_SIGHT_YARDS, 1, origin).worst.size() == 1, "the list is cut to the count asked");
}

void Latch()
{
    {
        NodeTargetsLatch latch;
        bool const first = latch.Built();
        bool const second = latch.GraphReady();
        Check(!first && second, "built first: the graph's call publishes");
        Check(!latch.Built() && !latch.GraphReady(), "after the publish no call publishes again");
    }
    {
        NodeTargetsLatch latch;
        bool const first = latch.GraphReady();
        bool const repeated = latch.GraphReady();
        bool const second = latch.Built();
        Check(!first && !repeated && second, "graph first (even twice): the build's call publishes");
    }
    {
        NodeTargetsLatch latch;
        Check(!latch.Built() && !latch.Built(), "the build alone never publishes");
    }
    // The two events from two threads at once, many times: exactly one call completes the pair
    bool exactlyOnce = true;
    for (int round = 0; round < 200; ++round)
    {
        NodeTargetsLatch latch;
        std::atomic<int> published{0};
        std::atomic<bool> go{false};
        auto const run = [&](bool build)
        {
            while (!go.load())
                std::this_thread::yield();
            if (build ? latch.Built() : latch.GraphReady())
                ++published;
        };
        std::thread a(run, true);
        std::thread b(run, false);
        go.store(true);
        a.join();
        b.join();
        exactlyOnce = exactlyOnce && published.load() == 1;
    }
    Check(exactlyOnce, "two threads racing: exactly one publishes, every round");
}
void Listed()
{
    // Node 10 holds only listed spawns, node 11 one listed and one not; object 1 shares creature 1's guid
    std::vector<FieldSpawn> spawns = {
        Spawn(FieldKind::Creature, 1, 100),
        Spawn(FieldKind::Creature, 2, 100),
        Spawn(FieldKind::Creature, 3, 100),
        Spawn(FieldKind::Object, 1, 200),
    };
    std::uint32_t const listed =
        LeaveOutListed(spawns, [](FieldSpawn const& s) { return s.kind == FieldKind::Creature && s.guid <= 2; });
    Check(listed == 2 && spawns.size() == 2, "the listed spawns are left out and counted");
    std::vector<NodeTargetRow> const rows = {
        Row(10, CREATURE, 1, 10), Row(10, CREATURE, 2, 10), Row(11, CREATURE, 2, 10),
        Row(11, CREATURE, 3, 10), Row(12, OBJECT, 1, 10),
    };
    NodeTargets const t = NodeTargets::Build(BuildRow(GRAPH_NODES), rows, spawns);
    Check(t.MembersOf(10).empty() && t.SupplyOf(10).empty(), "a node of only listed spawns offers nothing");
    Check(t.SupplyOf(11).size() == 1 && t.SupplyOf(11)[0].spawns == 1, "the other spawn stays in the supply");
    Check(t.MembersOf(12).size() == 1, "the object of a listed creature's guid stays");
}
}  // namespace

int main()
{
    JoinAndMembers();
    SharedSpawns();
    SpawnSlots();
    Listed();
    Spots();
    BruteCount();
    Latch();
    std::printf("node-targets selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
