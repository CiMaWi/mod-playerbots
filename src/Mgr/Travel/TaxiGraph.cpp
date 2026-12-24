/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "TaxiGraph.h"
#include "DBCStores.h"
#include <algorithm>
#include <queue>
#include <set>
#include <unordered_set>

void TaxiGraph::InitTaxiGraph()
{
    BuildTaxiGraph();
    ComputeAllPaths();
}

std::vector<uint32> TaxiGraph::FindTaxiPath(uint32 fromNode, uint32 toNode)
{
    if (fromNode == toNode)
        return {};

    TaxiNodesEntry const* startNode = sTaxiNodesStore.LookupEntry(fromNode);
    TaxiNodesEntry const* endNode = sTaxiNodesStore.LookupEntry(toNode);

    if (!startNode || !endNode)
        return {};

    auto cacheItr = taxiPathCache.find(fromNode);
    if (cacheItr == taxiPathCache.end())
        return {};

    auto toNodeItr = cacheItr->second.find(toNode);
    if (toNodeItr == cacheItr->second.end())
        return {};

    return toNodeItr->second;
}

std::vector<uint32> TaxiGraph::FindTaxiPath(uint32 fromNode, uint32 toNode,
                                            std::function<bool(uint32)> const& usable) const
{
    if (fromNode == toNode)
        return {};

    return BuildPath(fromNode, toNode, BFS(fromNode, usable));
}

void TaxiGraph::BuildTaxiGraph()
{
    taxiGraph.clear();
    std::unordered_map<uint32, std::unordered_set<uint32>> tempGraph;
    for (uint32 i = 0; i < sTaxiPathStore.GetNumRows(); ++i)
    {
        TaxiPathEntry const* path = sTaxiPathStore.LookupEntry(i);
        if (!path)
            continue;

        if (path->to == 0 || path->to == uint32(-1))
            continue;

        tempGraph[path->from].insert(path->to);
    }
    for (auto const& [node, neighbors] : tempGraph)
        taxiGraph[node] = std::vector<uint32>(neighbors.begin(), neighbors.end());
}

void TaxiGraph::ComputeAllPaths()
{
    std::set<uint32> allNodes;
    for (auto const& [source, neighbors] : taxiGraph)
    {
        allNodes.insert(source);
        allNodes.insert(neighbors.begin(), neighbors.end());
    }

    for (uint32 source : allNodes)
    {
        auto parentMap = BFS(source);

        for (uint32 target : allNodes)
        {
            if (source == target)
                continue;

            auto path = BuildPath(source, target, parentMap);
            if (!path.empty())
                taxiPathCache[source][target] = path;
        }
    }
}

std::unordered_map<uint32, uint32> TaxiGraph::BFS(uint32 fromNode, std::function<bool(uint32)> const& usable) const
{
    std::queue<uint32> workQueue;
    std::unordered_set<uint32> visited;
    std::unordered_map<uint32, uint32> parentMap;

    workQueue.push(fromNode);
    visited.insert(fromNode);
    parentMap[fromNode] = 0;

    while (!workQueue.empty())
    {
        uint32 current = workQueue.front();
        workQueue.pop();

        auto graphItr = taxiGraph.find(current);
        if (graphItr == taxiGraph.end())
            continue;

        for (uint32 next : graphItr->second)
        {
            if (visited.count(next) || (usable && !usable(next)))
                continue;

            visited.insert(next);
            parentMap[next] = current;
            workQueue.push(next);
        }
    }
    return parentMap;
}

std::vector<uint32> TaxiGraph::BuildPath(uint32 fromNode, uint32 toNode,
                                         std::unordered_map<uint32, uint32> const& parentMap) const
{
    if (!parentMap.count(toNode))
        return {}; // unreachable

    std::vector<uint32> path;
    uint32 current = toNode;
    while (current != fromNode)
    {
        path.push_back(current);
        auto it = parentMap.find(current);
        if (it == parentMap.end() || it->second == 0)
            break;
        current = it->second;
    }

    path.push_back(fromNode);
    std::reverse(path.begin(), path.end());
    return path;
}
