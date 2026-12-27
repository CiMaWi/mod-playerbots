/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NODEZONES_H
#define _PLAYERBOT_NODEZONES_H

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

#include "NodeTargets.h"
#include "QuestIndex.h"
#include "TravelGraph.h"

// Questing-3 QT45 (PLAN 3.2 points 9 and 10): each travel node's zone, for the bot's taste at a far node and a zone's
// content. A node takes the zone most of the quest places it holds have (QuestPlace::zoneId; a giver's or ender's
// spawn joined to the node's member by kind and guid; on a tie the lower zone); a node without one takes the zone of
// the nearest node on its map that has one (2D, on a tie the lower zone); a node on a map without one stays zone 0
// (taste 1, no zone's content). Built once from the graph, the node targets and the quest index; immutable after, as
// the node targets are.
// Planner-7 PX9 (PX.4): each node's area by the same rule over QuestPlace::areaId, for the near route's tie
// (NodeRoute::TieKey::ownArea)
namespace Planner
{
struct NodeZoneStats
{
    std::uint32_t nodes{0};
    std::uint32_t fromPlaces{0};   // nodes whose own quest places gave the zone
    std::uint32_t fromNearest{0};  // nodes that took the nearest zoned node's
    std::uint32_t without{0};      // nodes on a map without a zoned node
};

class NodeZones
{
public:
    static NodeZones Build(TravelGraph const& graph, NodeTargets const& targets, QuestIndex const& index)
    {
        NodeZones zones;
        zones._zones = Voted(graph, targets, index, &QuestPlace::zoneId, zones._stats);
        NodeZoneStats areaStats;
        zones._areas = Voted(graph, targets, index, &QuestPlace::areaId, areaStats);
        return zones;
    }

    // The zone of the node at the graph's index; 0: none
    std::uint32_t ZoneOf(std::uint32_t node) const { return node < _zones.size() ? _zones[node] : 0; }
    // The area of the node at the graph's index; 0: none
    std::uint32_t AreaOf(std::uint32_t node) const { return node < _areas.size() ? _areas[node] : 0; }
    NodeZoneStats const& Stats() const { return _stats; }

private:
    // Each node's zone, or its area, by the figure `of` of the quest places
    static std::vector<std::uint32_t> Voted(TravelGraph const& graph, NodeTargets const& targets,
                                            QuestIndex const& index, std::uint32_t QuestPlace::* of,
                                            NodeZoneStats& stats)
    {
        std::uint32_t const count = static_cast<std::uint32_t>(graph.NodeCount());
        std::vector<std::uint32_t> zones(count, 0);
        stats.nodes = count;

        // (node index, zone) per quest place at the node
        std::vector<std::pair<std::uint32_t, std::uint32_t>> votes;
        for (QuestPlace const& place : index.places)
        {
            if (!(place.*of) || !place.spawn)
                continue;
            NodeTargetKind const kind = place.isObject ? NodeTargetKind::Object : NodeTargetKind::Creature;
            for (NodeMember const& member : targets.NodesOf(kind, place.spawn))
            {
                std::uint32_t const at = graph.IndexOfId(member.node);
                if (at < count)
                    votes.emplace_back(at, place.*of);
            }
        }
        std::sort(votes.begin(), votes.end());
        for (std::size_t first = 0; first < votes.size();)
        {
            std::uint32_t const node = votes[first].first;
            std::uint32_t zone = 0;
            std::size_t most = 0;
            while (first < votes.size() && votes[first].first == node)
            {
                std::size_t last = first;
                while (last < votes.size() && votes[last] == votes[first])
                    ++last;
                if (last - first > most)  // zones ascend, so a tie keeps the lower
                {
                    zone = votes[first].second;
                    most = last - first;
                }
                first = last;
            }
            zones[node] = zone;
            ++stats.fromPlaces;
        }

        // The zoned nodes by map and x; each other node looks outward from its x until no nearer one can follow
        struct Zoned
        {
            std::uint32_t mapId;
            float x;
            float y;
            std::uint32_t zone;
        };
        std::vector<Zoned> zoned;
        for (std::uint32_t at = 0; at < count; ++at)
            if (zones[at])
            {
                TravelGraphNode const& node = graph.GetNode(at);
                zoned.push_back({node.mapId, node.x, node.y, zones[at]});
            }
        auto const before = [](Zoned const& a, Zoned const& b)
        { return a.mapId != b.mapId ? a.mapId < b.mapId : a.x < b.x; };
        std::sort(zoned.begin(), zoned.end(), before);
        for (std::uint32_t at = 0; at < count; ++at)
        {
            if (zones[at])
                continue;
            TravelGraphNode const& node = graph.GetNode(at);
            Zoned const self{node.mapId, node.x, node.y, 0};
            auto const mapBegin = std::lower_bound(zoned.begin(), zoned.end(), self,
                                                   [](Zoned const& a, Zoned const& b) { return a.mapId < b.mapId; });
            auto const mapEnd = std::upper_bound(zoned.begin(), zoned.end(), self,
                                                 [](Zoned const& a, Zoned const& b) { return a.mapId < b.mapId; });
            if (mapBegin == mapEnd)
            {
                ++stats.without;
                continue;
            }
            auto const middle = std::lower_bound(mapBegin, mapEnd, self, before);
            float best = std::numeric_limits<float>::max();
            std::uint32_t zone = 0;
            auto const consider = [&](Zoned const& other)
            {
                float const dx = other.x - self.x;
                float const dy = other.y - self.y;
                float const square = dx * dx + dy * dy;
                if (square < best || (square == best && other.zone < zone))
                {
                    best = square;
                    zone = other.zone;
                }
            };
            for (auto it = middle; it != mapEnd && (it->x - self.x) * (it->x - self.x) <= best; ++it)
                consider(*it);
            for (auto it = middle; it != mapBegin && (std::prev(it)->x - self.x) * (std::prev(it)->x - self.x) <= best;
                 --it)
                consider(*std::prev(it));
            zones[at] = zone;
            ++stats.fromNearest;
        }
        return zones;
    }

    std::vector<std::uint32_t> _zones;  // by the graph's node index
    std::vector<std::uint32_t> _areas;  // by the graph's node index
    NodeZoneStats _stats;
};
}  // namespace Planner

#endif
