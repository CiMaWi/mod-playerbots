/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TAXIGRAPH_H
#define PLAYERBOTS_TAXIGRAPH_H

#include "Define.h"
#include <functional>
#include <map>
#include <unordered_map>
#include <vector>

// The game's flight paths as a graph of taxi nodes: every shortest path is searched once at startup and only read
// afterwards; a path through chosen nodes alone is searched when asked
class TaxiGraph
{
public:
    static TaxiGraph& instance()
    {
        static TaxiGraph instance;

        return instance;
    }

    void InitTaxiGraph();
    std::vector<uint32> FindTaxiPath(uint32 fromNode, uint32 toNode);
    // The fewest hops through usable nodes alone (the start need not be one), searched at each call
    std::vector<uint32> FindTaxiPath(uint32 fromNode, uint32 toNode, std::function<bool(uint32)> const& usable) const;

private:
    TaxiGraph() = default;
    ~TaxiGraph() = default;

    TaxiGraph(TaxiGraph const&) = delete;
    TaxiGraph& operator=(TaxiGraph const&) = delete;

    TaxiGraph(TaxiGraph&&) = delete;
    TaxiGraph& operator=(TaxiGraph&&) = delete;

    void BuildTaxiGraph();
    void ComputeAllPaths();
    std::unordered_map<uint32, uint32> BFS(uint32 startNode, std::function<bool(uint32)> const& usable = {}) const;
    std::vector<uint32> BuildPath(uint32 fromNode, uint32 toNode,
                                  std::unordered_map<uint32, uint32> const& parentMap) const;

    std::unordered_map<uint32, std::vector<uint32>> taxiGraph;
    std::map<uint32, std::map<uint32, std::vector<uint32>>> taxiPathCache;
};

#endif
