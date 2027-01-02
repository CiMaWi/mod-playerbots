/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NODETARGETS_H
#define _PLAYERBOT_NODETARGETS_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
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

// One creature or object of a spawn as the world thread gathered it: its point, its respawn and its share. A spawn that
// several creatures share (SpawnEntries) gives one of these for each
struct FieldSpawn
{
    FieldKind kind{FieldKind::Creature};
    std::uint32_t entry{0};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint32_t respawnSecs{0};  // 0 = no respawn time
    float share{1.0f};             // the share of the time the entry stands there (pools, shared spawns)
    std::uint32_t guid{0};         // the spawn's id: the node targets join their rows by it (QS23)
};

// A creature that a spawn may stand as, and how often it does
struct SpawnEntry
{
    std::uint32_t entry{0};
    float chance{1.0f};
};

// The creatures of one spawn (creature_multispawn), each once
struct SpawnEntries
{
    std::array<SpawnEntry, 3> slots{};
    std::size_t count{0};

    SpawnEntry const* begin() const { return slots.data(); }
    SpawnEntry const* end() const { return slots.data() + count; }
};

// At each respawn the core rolls evenly among the slots that are set. Two slots may name the same creature
inline SpawnEntries EntriesOfSpawn(std::uint32_t id, std::uint32_t id2, std::uint32_t id3)
{
    float const chance = 1.0f / (1.0f + (id2 ? 1.0f : 0.0f) + (id3 ? 1.0f : 0.0f));
    SpawnEntries found;
    for (std::uint32_t const entry : {id, id2, id3})
    {
        if (!entry)
            continue;
        auto const last = found.slots.begin() + static_cast<std::ptrdiff_t>(found.count);
        auto const same =
            std::find_if(found.slots.begin(), last, [entry](SpawnEntry const& held) { return held.entry == entry; });
        if (same != last)
            same->chance += chance;
        else
            found.slots[found.count++] = {entry, chance};
    }
    return found;
}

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

// Where one spawn or one node stands
struct Spot
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// How far a bot's field look reaches (PN44): a member spawn farther from its node point is out of sight there
constexpr float FIELD_SIGHT_YARDS = 100.0f;

// A field node with member spawns beyond that: how many of them, and the nearest and farthest from the node point
struct FarNode
{
    std::uint32_t node{0};
    std::uint32_t spawns{0};
    std::uint32_t beyond{0};
    float nearest{0.0f};
    float farthest{0.0f};
};

struct FarSpawns
{
    std::uint32_t fieldNodes{0};      // nodes with a member spawn
    std::uint32_t nodesBeyond{0};     // of them with a spawn beyond the yards
    std::uint32_t nodesAllBeyond{0};  // and with every spawn beyond them
    std::uint32_t spawns{0};          // member spawns, one per node holding it
    std::uint32_t spawnsBeyond{0};
    std::vector<FarNode> worst;  // the farthest nearest spawn first, then the farthest spawn
};

// One entry's spawns at one node
struct NodeSupply
{
    std::uint32_t node{0};
    std::uint32_t entry{0};
    std::uint32_t spawns{0};
    std::uint32_t medianRespawn{0};  // of the spawns with a respawn time, the lower median of an even count; 0 if none
    float weight{0.0f};              // the sum of the spawns' shares
    std::uint32_t firstSpot{0};      // the spawns' points: `spawns` of them from here (SpotsOf)
    FieldKind kind{FieldKind::Creature};
};

struct NodeTargetsStats
{
    std::uint32_t rows{0};   // as loaded
    std::uint32_t nodes{0};  // nodes with a member
    std::uint32_t members{0};
    std::array<std::uint32_t, NODE_TARGET_KINDS> membersByKind{};
    std::uint32_t supplies{0};
    std::uint32_t spawnsWithoutNode{0};  // gathered FieldSpawns no row names
    std::uint32_t rowsWithoutSpawn{0};   // spawn rows naming no gathered spawn: not members
    std::uint32_t unknownKindRows{0};
    std::uint32_t listedLeftOut{0};  // LeaveOutListed's count: the caller's
    std::uint32_t buildMs{0};        // the caller's
};

// A travel graph node's point, for a place that no row names (NodeTargets::NearestNode)
struct NodePlace
{
    std::uint32_t node{0};
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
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
                for (auto one = it; one != byGuid.end() && std::get<0>(*one) == kind && std::get<1>(*one) == row.key;
                     ++one)
                {
                    std::uint32_t const spawn = std::get<2>(*one);
                    named[spawn] = true;
                    member.entry = spawns[spawn].entry;
                    targets._members.push_back(member);
                }
                continue;
            }
            targets._members.push_back(member);
        }
        std::sort(targets._rowNodes.begin(), targets._rowNodes.end());
        targets._rowNodes.erase(std::unique(targets._rowNodes.begin(), targets._rowNodes.end()),
                                targets._rowNodes.end());
        targets._rowNodes.shrink_to_fit();

        auto const memberOrder = [](NodeMember const& m) { return std::make_tuple(m.node, m.kind, m.key, m.entry); };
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
            auto it = std::lower_bound(byGuid.begin(), byGuid.end(),
                                       std::make_tuple(kind, static_cast<std::uint32_t>(m.key), std::uint32_t{0}));
            while (spawns[std::get<2>(*it)].entry != m.entry)
                ++it;
            joined.emplace_back(m.node, kind, m.entry, static_cast<std::uint32_t>(m.key), std::get<2>(*it));
        }
        std::sort(joined.begin(), joined.end());
        targets._spots.reserve(joined.size());
        std::vector<std::uint32_t> respawns;
        for (std::size_t first = 0; first < joined.size();)
        {
            NodeSupply supply;
            supply.node = std::get<0>(joined[first]);
            supply.kind = std::get<1>(joined[first]);
            supply.entry = std::get<2>(joined[first]);
            supply.firstSpot = static_cast<std::uint32_t>(targets._spots.size());
            respawns.clear();
            std::size_t last = first;
            for (; last < joined.size() && std::get<0>(joined[last]) == supply.node &&
                   std::get<1>(joined[last]) == supply.kind && std::get<2>(joined[last]) == supply.entry;
                 ++last)
            {
                FieldSpawn const& s = spawns[std::get<4>(joined[last])];
                ++supply.spawns;
                targets._spots.push_back({s.x, s.y, s.z});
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
            // The creatures of a shared spawn are neighbours here; the place counts once
            NodeMember const* const before = at ? &targets._members[at - 1] : nullptr;
            if (!before || before->node != m.node || before->kind != m.kind || before->key != m.key)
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

    // The node's members, by kind, key and entry: a spawn that several creatures share gives one for each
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

    // The points of one supply's spawns (a supply of this dataset)
    std::span<Spot const> SpotsOf(NodeSupply const& supply) const
    {
        return std::span<Spot const>(_spots).subspan(supply.firstSpot, supply.spawns);
    }

    // PN44: the field nodes with member spawns more than `yards` from their node point, `worst` of them listed.
    // pointOf(id): that node's Spot
    template <typename PointOf>
    FarSpawns BeyondNodePoint(float yards, std::size_t worst, PointOf const& pointOf) const
    {
        FarSpawns found;
        for (std::size_t first = 0; first < _supply.size();)
        {
            FarNode node;
            node.node = _supply[first].node;
            node.nearest = std::numeric_limits<float>::max();
            Spot const at = pointOf(node.node);
            for (; first < _supply.size() && _supply[first].node == node.node; ++first)
                for (Spot const& spot : SpotsOf(_supply[first]))
                {
                    float const dx = spot.x - at.x;
                    float const dy = spot.y - at.y;
                    float const dz = spot.z - at.z;
                    float const distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                    ++node.spawns;
                    node.beyond += distance > yards ? 1 : 0;
                    node.nearest = std::min(node.nearest, distance);
                    node.farthest = std::max(node.farthest, distance);
                }
            ++found.fieldNodes;
            found.spawns += node.spawns;
            found.spawnsBeyond += node.beyond;
            if (!node.beyond)
                continue;
            ++found.nodesBeyond;
            found.nodesAllBeyond += node.beyond == node.spawns ? 1 : 0;
            found.worst.push_back(node);
        }
        std::sort(found.worst.begin(), found.worst.end(), [](FarNode const& a, FarNode const& b)
                  { return std::tie(b.nearest, b.farthest, a.node) < std::tie(a.nearest, a.farthest, b.node); });
        found.worst.resize(std::min(worst, found.worst.size()));
        return found;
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

    // The members that are this place, one per node holding it, sorted by node id (node and walked yards;
    // of a shared spawn the lowest entry)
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

    // QC10: the graph's nodes, once, before the publish (the graph is ready by then)
    void SetNodePlaces(std::vector<NodePlace> places)
    {
        std::sort(places.begin(), places.end(), [](NodePlace const& a, NodePlace const& b)
                  { return std::tie(a.mapId, a.x, a.node) < std::tie(b.mapId, b.x, b.node); });
        _places = std::move(places);
    }

    // The node nearest a point, no farther than twice the dataset's reach (straight, in yards): a node holds a spawn
    // within the reach of it, and an act's place where the graph is thin is a little farther off. The lower id of
    // equals
    std::optional<std::uint32_t> NearestNode(std::uint32_t mapId, float x, float y, float z) const
    {
        float const reach = 2.0f * static_cast<float>(_build.reachYards);
        std::optional<std::uint32_t> nearest;
        float best = reach * reach;
        auto it = std::lower_bound(_places.begin(), _places.end(), std::make_pair(mapId, x - reach),
                                   [](NodePlace const& node, std::pair<std::uint32_t, float> const& wanted)
                                   { return std::tie(node.mapId, node.x) < std::tie(wanted.first, wanted.second); });
        for (; it != _places.end() && it->mapId == mapId && it->x <= x + reach; ++it)
        {
            float const dx = it->x - x;
            float const dy = it->y - y;
            float const dz = it->z - z;
            float const away = dx * dx + dy * dy + dz * dz;
            if (away < best || (away == best && (!nearest || it->node < *nearest)))
            {
                best = away;
                nearest = it->node;
            }
        }
        return nearest;
    }

    NodeTargetBuildRow const& BuildRow() const { return _build; }
    NodeTargetsStats const& Stats() const { return _stats; }
    NodeTargetsStats& MutableStats() { return _stats; }  // the caller's times, before the publish

    std::size_t ApproxBytes() const
    {
        return sizeof(*this) + _members.capacity() * sizeof(NodeMember) + _supply.capacity() * sizeof(NodeSupply) +
               _byKey.capacity() * sizeof(KeyRef) + _byEntry.capacity() * sizeof(EntryRef) +
               _rowNodes.capacity() * sizeof(std::uint32_t) + _spots.capacity() * sizeof(Spot) +
               _places.capacity() * sizeof(NodePlace);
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

    std::vector<NodeMember> _members;      // by (node, kind, key, entry)
    std::vector<NodeSupply> _supply;       // by (node, kind, entry)
    std::vector<Spot> _spots;              // the member spawns' points, in the supplies' order
    std::vector<KeyRef> _byKey;            // by (kind, key, node)
    std::vector<EntryRef> _byEntry;        // by (kind, entry, node)
    std::vector<std::uint32_t> _rowNodes;  // every row's node id, joined or not, sorted and unique: the refusal's
    std::vector<NodePlace> _places;        // by (map, x, node)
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
