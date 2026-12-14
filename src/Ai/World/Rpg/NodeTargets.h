/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NODETARGETS_H
#define _PLAYERBOT_NODETARGETS_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// The quest targets per travel graph node (questing-2 QS23; decisions QS.16, QS.20, QS.22): the rows of
// playerbots_quest_node_target joined by guid to the continent spawns the quest index's gather copies. Per node the
// members by kind and key with their walked yards, and per (node, kind, entry) its supply (spawns, pool weight, median
// respawn). Node ids, not indices: the build may finish before the graph. Built once on a planner worker; immutable.
// No game header: tests/node-targets-selftest.cpp builds it from made-up rows and spawns
namespace Planner
{
enum class FieldKind : std::uint8_t
{
    Creature = 0,
    Object = 1
};

// One spawn as the world thread gathered it: its point, its respawn and its pool share
struct FieldSpawn
{
    FieldKind kind{FieldKind::Creature};
    std::uint32_t entry{0};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint32_t respawnSecs{0};  // 0 = no respawn time
    float share{1.0f};             // the share of the time the spawn stands (pools); 1 outside a pool
    std::uint32_t guid{0};         // the spawn's id: the node targets join their rows by it (QS23)
};

// Creature and Object equal FieldKind's values
enum class NodeTargetKind : std::uint8_t
{
    Creature = 0,
    Object = 1,
    AreaTrigger = 2,
    Floor = 3  // an objective floor: quest * 100000 + poi * 100 + point
};

constexpr std::size_t NODE_TARGET_KINDS = 4;

inline NodeTargetKind NodeKindOf(FieldKind kind) { return static_cast<NodeTargetKind>(kind); }

// One row of playerbots_quest_node_target as loaded; kind is checked by the build
struct NodeTargetRow
{
    std::uint32_t node{0};  // playerbots_travelnode.id
    std::uint8_t kind{0};
    std::uint64_t key{0};
    std::uint16_t walkedYards{0};
};

// The one row of playerbots_quest_node_build: what the dataset was built for and what it holds
struct NodeTargetBuildRow
{
    std::string build;
    std::string navmesh;
    std::string graphTag;
    std::uint32_t graphNodes{0};
    std::string worldFingerprint;
    std::uint16_t reachYards{0};
    std::uint32_t rowCount{0};
    std::uint32_t creatureRows{0};
    std::uint32_t objectRows{0};
    std::uint32_t areatriggerRows{0};
    std::uint32_t floorRows{0};
};

// One place a node holds
struct NodeMember
{
    std::uint64_t key{0};  // a spawn's guid, an areatrigger's id or a floor's key
    std::uint32_t node{0};
    std::uint32_t entry{0};  // a spawn's template; 0 for areatriggers and floors
    std::uint16_t walkedYards{0};
    NodeTargetKind kind{NodeTargetKind::Creature};
};

// One entry's spawns at one node
struct NodeSupply
{
    std::uint32_t node{0};
    std::uint32_t entry{0};
    std::uint32_t spawns{0};
    std::uint32_t medianRespawn{0};  // of the spawns with a respawn time, the lower median of an even count; 0 if none
    float weight{0.0f};              // the sum of the spawns' shares
    FieldKind kind{FieldKind::Creature};
};

struct NodeTargetsStats
{
    std::uint32_t rows{0};   // as loaded
    std::uint32_t nodes{0};  // nodes with a member
    std::uint32_t members{0};
    std::array<std::uint32_t, NODE_TARGET_KINDS> membersByKind{};
    std::uint32_t supplies{0};
    std::uint32_t spawnsWithoutNode{0};  // gathered spawns no row names
    std::uint32_t rowsWithoutSpawn{0};   // spawn rows naming no gathered spawn: not members
    std::uint32_t unknownKindRows{0};
    std::uint32_t listedLeftOut{0};  // LeaveOutListed's count: the caller's
    std::uint32_t buildMs{0};        // the caller's
};

// Takes the listed spawns out of the gathered ones before Build and returns how many (PN43: no walk reaches them,
// so a node offers none of them; their rows then name no gathered spawn)
template <typename IsListed>
std::uint32_t LeaveOutListed(std::vector<FieldSpawn>& spawns, IsListed isListed)
{
    auto const kept = std::remove_if(spawns.begin(), spawns.end(), isListed);
    std::uint32_t const count = static_cast<std::uint32_t>(spawns.end() - kept);
    spawns.erase(kept, spawns.end());
    return count;
}

class NodeTargets
{
public:
    static NodeTargets Build(NodeTargetBuildRow build, std::vector<NodeTargetRow> const& rows,
                             std::vector<FieldSpawn> const& spawns)
    {
        NodeTargets targets;
        targets._build = std::move(build);
        targets._stats.rows = static_cast<std::uint32_t>(rows.size());

        // The spawns by (kind, guid); the two guid spaces overlap
        std::vector<std::tuple<FieldKind, std::uint32_t, std::uint32_t>> byGuid;  // (kind, guid, spawn)
        byGuid.reserve(spawns.size());
        for (std::size_t at = 0; at < spawns.size(); ++at)
            byGuid.emplace_back(spawns[at].kind, spawns[at].guid, static_cast<std::uint32_t>(at));
        std::sort(byGuid.begin(), byGuid.end());
        std::vector<bool> named(spawns.size(), false);
        std::vector<std::pair<std::uint32_t, std::uint32_t>> spawnOf;  // (member, spawn) before the sort
        targets._members.reserve(rows.size());
        targets._rowNodes.reserve(rows.size());
        for (NodeTargetRow const& row : rows)
        {
            targets._rowNodes.push_back(row.node);
            if (row.kind >= NODE_TARGET_KINDS)
            {
                ++targets._stats.unknownKindRows;
                continue;
            }
            NodeMember member;
            member.key = row.key;
            member.node = row.node;
            member.walkedYards = row.walkedYards;
            member.kind = static_cast<NodeTargetKind>(row.kind);
            if (member.kind == NodeTargetKind::Creature || member.kind == NodeTargetKind::Object)
            {
                FieldKind const kind = static_cast<FieldKind>(row.kind);
                auto const it =
                    row.key <= std::numeric_limits<std::uint32_t>::max()
                        ? std::lower_bound(byGuid.begin(), byGuid.end(),
                                           std::make_tuple(kind, static_cast<std::uint32_t>(row.key), std::uint32_t{0}))
                        : byGuid.end();
                if (it == byGuid.end() || std::get<0>(*it) != kind || std::get<1>(*it) != row.key)
                {
                    ++targets._stats.rowsWithoutSpawn;
                    continue;
                }
                std::uint32_t const spawn = std::get<2>(*it);
                named[spawn] = true;
                member.entry = spawns[spawn].entry;
            }
            targets._members.push_back(member);
        }
        std::sort(targets._rowNodes.begin(), targets._rowNodes.end());
        targets._rowNodes.erase(std::unique(targets._rowNodes.begin(), targets._rowNodes.end()),
                                targets._rowNodes.end());
        targets._rowNodes.shrink_to_fit();

        auto const memberOrder = [](NodeMember const& m) { return std::make_tuple(m.node, m.kind, m.key); };
        std::sort(targets._members.begin(), targets._members.end(),
                  [&memberOrder](NodeMember const& a, NodeMember const& b) { return memberOrder(a) < memberOrder(b); });
        targets._members.erase(std::unique(targets._members.begin(), targets._members.end(),
                                           [&memberOrder](NodeMember const& a, NodeMember const& b)
                                           { return memberOrder(a) == memberOrder(b); }),
                               targets._members.end());
        targets._members.shrink_to_fit();

        // The supply per (node, kind, entry), from the joined spawns in a total order so the sums do not depend on
        // the input's order
        std::vector<std::tuple<std::uint32_t, FieldKind, std::uint32_t, std::uint32_t, std::uint32_t>> joined;
        for (std::uint32_t at = 0; at < targets._members.size(); ++at)
        {
            NodeMember const& m = targets._members[at];
            if (m.kind != NodeTargetKind::Creature && m.kind != NodeTargetKind::Object)
                continue;
            FieldKind const kind = static_cast<FieldKind>(m.kind);
            auto const it =
                std::lower_bound(byGuid.begin(), byGuid.end(),
                                 std::make_tuple(kind, static_cast<std::uint32_t>(m.key), std::uint32_t{0}));
            joined.emplace_back(m.node, kind, m.entry, static_cast<std::uint32_t>(m.key), std::get<2>(*it));
        }
        std::sort(joined.begin(), joined.end());
        std::vector<std::uint32_t> respawns;
        for (std::size_t first = 0; first < joined.size();)
        {
            NodeSupply supply;
            supply.node = std::get<0>(joined[first]);
            supply.kind = std::get<1>(joined[first]);
            supply.entry = std::get<2>(joined[first]);
            respawns.clear();
            std::size_t last = first;
            for (; last < joined.size() && std::get<0>(joined[last]) == supply.node &&
                   std::get<1>(joined[last]) == supply.kind && std::get<2>(joined[last]) == supply.entry;
                 ++last)
            {
                FieldSpawn const& s = spawns[std::get<4>(joined[last])];
                ++supply.spawns;
                supply.weight += s.share;
                if (s.respawnSecs)
                    respawns.push_back(s.respawnSecs);
            }
            if (!respawns.empty())
            {
                std::size_t const middle = (respawns.size() - 1) / 2;
                std::nth_element(respawns.begin(), respawns.begin() + static_cast<std::ptrdiff_t>(middle),
                                 respawns.end());
                supply.medianRespawn = respawns[middle];
            }
            targets._supply.push_back(supply);
            first = last;
        }
        targets._supply.shrink_to_fit();

        targets._byKey.reserve(targets._members.size());
        for (std::uint32_t at = 0; at < targets._members.size(); ++at)
        {
            NodeMember const& m = targets._members[at];
            targets._byKey.push_back({m.key, m.node, at, m.kind});
            ++targets._stats.membersByKind[static_cast<std::size_t>(m.kind)];
            if (at == 0 || targets._members[at - 1].node != m.node)
                ++targets._stats.nodes;
        }
        std::sort(targets._byKey.begin(), targets._byKey.end(), KeyLess);
        targets._byEntry.reserve(targets._supply.size());
        for (std::uint32_t at = 0; at < targets._supply.size(); ++at)
            targets._byEntry.push_back({targets._supply[at].entry, targets._supply[at].node, targets._supply[at].kind});
        std::sort(targets._byEntry.begin(), targets._byEntry.end(), EntryLess);

        targets._stats.members = static_cast<std::uint32_t>(targets._members.size());
        targets._stats.supplies = static_cast<std::uint32_t>(targets._supply.size());
        for (bool const isNamed : named)
            if (!isNamed)
                ++targets._stats.spawnsWithoutNode;
        return targets;
    }

    // Empty when the dataset fits the loaded graph, else the reason it is refused whole: the build row's node count
    // differs from the graph's, its graph tag is another than the graph's round name (when both are set), a row names
    // a node id the graph lacks (joined or not), or a row has an unknown kind.
    // known(id): the graph holds that playerbots_travelnode.id
    template <typename Known>
    std::string Refusal(std::size_t graphNodes, std::string const& graphName, Known const& known) const
    {
        if (_build.graphNodes != graphNodes)
            return "its build row names a graph of " + std::to_string(_build.graphNodes) +
                   " nodes, the loaded graph has " + std::to_string(graphNodes);
        if (!_build.graphTag.empty() && !graphName.empty() && _build.graphTag != graphName)
            return "its build row names the graph " + _build.graphTag + ", the loaded graph is " + graphName;
        std::uint32_t unknown = 0;
        std::uint32_t firstUnknown = 0;
        for (std::uint32_t const node : _rowNodes)
            if (!known(node) && !unknown++)
                firstUnknown = node;
        if (unknown)
            return std::to_string(unknown) +
                   " node ids of its rows are not in the graph (the first: " + std::to_string(firstUnknown) + ")";
        if (_stats.unknownKindRows)
            return std::to_string(_stats.unknownKindRows) + " rows have an unknown kind";
        return {};
    }

    // The node's members, by kind then key
    std::span<NodeMember const> MembersOf(std::uint32_t node) const
    {
        auto const first = std::lower_bound(_members.begin(), _members.end(), node,
                                            [](NodeMember const& m, std::uint32_t n) { return m.node < n; });
        auto const last = std::upper_bound(first, _members.end(), node,
                                           [](std::uint32_t n, NodeMember const& m) { return n < m.node; });
        return std::span<NodeMember const>(_members).subspan(static_cast<std::size_t>(first - _members.begin()),
                                                             static_cast<std::size_t>(last - first));
    }

    // The node's supply per spawn entry, by kind then entry
    std::span<NodeSupply const> SupplyOf(std::uint32_t node) const
    {
        auto const first = std::lower_bound(_supply.begin(), _supply.end(), node,
                                            [](NodeSupply const& s, std::uint32_t n) { return s.node < n; });
        auto const last = std::upper_bound(first, _supply.end(), node,
                                           [](std::uint32_t n, NodeSupply const& s) { return n < s.node; });
        return std::span<NodeSupply const>(_supply).subspan(static_cast<std::size_t>(first - _supply.begin()),
                                                            static_cast<std::size_t>(last - first));
    }

    // The nodes that hold a spawn of the entry, sorted by id
    std::vector<std::uint32_t> NodesOf(FieldKind kind, std::uint32_t entry) const
    {
        auto const first = std::lower_bound(_byEntry.begin(), _byEntry.end(), EntryRef{entry, 0, kind}, EntryLess);
        std::vector<std::uint32_t> nodes;
        for (auto it = first; it != _byEntry.end() && it->kind == kind && it->entry == entry; ++it)
            nodes.push_back(it->node);
        return nodes;
    }

    // The members that are this place, one per node holding it, sorted by node id (node and walked yards)
    std::vector<NodeMember> NodesOf(NodeTargetKind kind, std::uint64_t key) const
    {
        auto const first = std::lower_bound(_byKey.begin(), _byKey.end(), KeyRef{key, 0, 0, kind}, KeyLess);
        std::vector<NodeMember> members;
        for (auto it = first; it != _byKey.end() && it->kind == kind && it->key == key; ++it)
            members.push_back(_members[it->member]);
        return members;
    }

    // The member's walked yards from its node, -1 when the node does not hold it
    std::int32_t WalkedYards(std::uint32_t node, NodeTargetKind kind, std::uint64_t key) const
    {
        auto const order = [](NodeMember const& m) { return std::make_tuple(m.node, m.kind, m.key); };
        auto const wanted = std::make_tuple(node, kind, key);
        auto const it = std::lower_bound(_members.begin(), _members.end(), wanted,
                                         [&order](NodeMember const& m, auto const& w) { return order(m) < w; });
        return it != _members.end() && order(*it) == wanted ? it->walkedYards : -1;
    }

    bool Holds(std::uint32_t node, NodeTargetKind kind, std::uint64_t key) const
    {
        return WalkedYards(node, kind, key) >= 0;
    }

    NodeTargetBuildRow const& BuildRow() const { return _build; }
    NodeTargetsStats const& Stats() const { return _stats; }
    NodeTargetsStats& MutableStats() { return _stats; }  // the caller's times, before the publish

    std::size_t ApproxBytes() const
    {
        return sizeof(*this) + _members.capacity() * sizeof(NodeMember) + _supply.capacity() * sizeof(NodeSupply) +
               _byKey.capacity() * sizeof(KeyRef) + _byEntry.capacity() * sizeof(EntryRef) +
               _rowNodes.capacity() * sizeof(std::uint32_t);
    }

private:
    struct KeyRef
    {
        std::uint64_t key;
        std::uint32_t node;
        std::uint32_t member;  // into _members
        NodeTargetKind kind;
    };

    struct EntryRef
    {
        std::uint32_t entry;
        std::uint32_t node;
        FieldKind kind;
    };

    static bool KeyLess(KeyRef const& a, KeyRef const& b)
    {
        return std::tie(a.kind, a.key, a.node) < std::tie(b.kind, b.key, b.node);
    }

    static bool EntryLess(EntryRef const& a, EntryRef const& b)
    {
        return std::tie(a.kind, a.entry, a.node) < std::tie(b.kind, b.entry, b.node);
    }

    std::vector<NodeMember> _members;      // by (node, kind, key)
    std::vector<NodeSupply> _supply;       // by (node, kind, entry)
    std::vector<KeyRef> _byKey;            // by (kind, key, node)
    std::vector<EntryRef> _byEntry;        // by (kind, entry, node)
    std::vector<std::uint32_t> _rowNodes;  // every row's node id, joined or not, sorted and unique: the refusal's
    NodeTargetBuildRow _build;
    NodeTargetsStats _stats;
};

// Two events from two threads in either order (the node build done, the travel graph ready): of the two calls, the one
// that completes the pair returns true, exactly once; a repeated call returns false. No thread waits
class NodeTargetsLatch
{
public:
    bool Built() { return Mark(_built); }
    bool GraphReady() { return Mark(_graphReady); }

private:
    bool Mark(bool& event)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (event)
            return false;
        event = true;
        return _built && _graphReady;
    }

    std::mutex _mutex;
    bool _built{false};
    bool _graphReady{false};
};
}  // namespace Planner

#endif
