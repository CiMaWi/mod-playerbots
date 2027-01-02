/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The quest node targets' server side (questing-2 QS23; the pure part: NodeTargets.h): the startup load of the
// dataset, its build on a planner worker, and the publish once both that build and the travel graph are done,
// whichever comes last. A dataset built for another graph is refused whole and never published

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Log.h"
#include "NodeTargets.h"
#include "NodeZones.h"
#include "PlannerCommands.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerQuestInternal.h"
#include "PlannerService.h"
#include "PlayerbotsDatabase.h"
#include "QueryResult.h"
#include "StringFormat.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "UnreachedSpawns.h"

namespace Planner
{
namespace
{
enum class NodeTargetsState : uint8
{
    NotLoaded,  // before the load, or the planner is off
    NoDataset,  // the tables hold no usable dataset
    Loaded,     // rows held, waiting for the spawns' gather and the build
    WaitingForGraph,
    Refused,
    Ready,
    Failed  // the build threw
};

constexpr double BYTES_PER_MB = 1024.0 * 1024.0;
constexpr std::size_t FAR_NODES_LISTED = 10;

struct LoadedRows
{
    NodeTargetBuildRow build;
    std::vector<NodeTargetRow> rows;
};

std::atomic<NodeTargetsState> nodeState{NodeTargetsState::NotLoaded};
std::atomic<bool> graphFailed{false};  // the travel graph's load failed: the targets never publish
NodeTargetsLatch nodeLatch;
SharedSlot<NodeTargets> nodeBook;
SharedSlot<NodeZones> zoneBook;  // questing-3 QT3b (PublishNodeZones)
std::mutex zoneLock;             // one build of the zones

std::mutex nodeLock;                         // guards everything below
std::unique_ptr<LoadedRows> loaded;          // from the load to the build
std::shared_ptr<NodeTargets> pending;        // from the build to the publish
std::optional<NodeTargetBuildRow> buildRow;  // for status, from the load on
std::optional<NodeTargetsStats> builtStats;  // for status, from the build on
std::size_t builtBytes = 0;
std::string reason;  // why there is no dataset, the refusal or the failure

void SetReason(NodeTargetsState state, std::string why)
{
    {
        std::lock_guard<std::mutex> lock(nodeLock);
        reason = std::move(why);
    }
    nodeState.store(state, std::memory_order_release);
}

// PN44: the field nodes a bot at the node point cannot see all spawns of, the worst named
void LogFarSpawns(NodeTargets const& nodes, TravelGraph const& graph)
{
    FarSpawns const found = nodes.BeyondNodePoint(FIELD_SIGHT_YARDS, FAR_NODES_LISTED,
                                                  [&graph](uint32 id)
                                                  {
                                                      TravelGraphNode const& node = graph.GetNode(graph.IndexOfId(id));
                                                      return Spot{node.x, node.y, node.z};
                                                  });
    std::string worst;
    for (FarNode const& node : found.worst)
        worst += Acore::StringFormat("{}{} {:.0f}-{:.0f} yd {}/{}", worst.empty() ? "" : ", ", node.node, node.nearest,
                                     node.farthest, node.beyond, node.spawns);
    LOG_INFO("playerbots",
             "Quest node field spawns beyond {:.0f} yd of their node point: {} of {} field nodes ({} with every "
             "spawn beyond), {} of {} member spawns; worst (node, nearest-farthest, beyond/spawns): {}",
             FIELD_SIGHT_YARDS, found.nodesBeyond, found.fieldNodes, found.nodesAllBeyond, found.spawnsBeyond,
             found.spawns, worst);
}

// Whoever completed the pair: the refusal against the graph, then the publish
void FinishNodeTargets()
{
    std::shared_ptr<NodeTargets> nodes;
    {
        std::lock_guard<std::mutex> lock(nodeLock);
        nodes = std::move(pending);
    }
    if (!nodes)
        return;
    TravelGraph const& graph = TravelGraph::Instance();
    std::string const refusal = nodes->Refusal(graph.NodeCount(), graph.RoundName(), [&graph](uint32 id)
                                               { return graph.IndexOfId(id) != TravelGraph::NO_NODE; });
    NodeTargetBuildRow const& build = nodes->BuildRow();
    if (!refusal.empty())
    {
        LOG_ERROR(
            "server.playerbots",
            "Playerbots: the quest node targets {} (graph {}) are refused: {}; the planner holds no node targets. "
            "Build rows for this graph with the hub's tools/nav/quest-nodes.js and apply them",
            build.build, build.graphTag, refusal);
        SetReason(NodeTargetsState::Refused, refusal);
        return;
    }
    std::vector<NodePlace> places;
    places.reserve(graph.NodeCount());
    for (uint32 at = 0; at < graph.NodeCount(); ++at)
    {
        TravelGraphNode const& node = graph.GetNode(at);
        places.push_back({node.id, node.mapId, node.x, node.y, node.z});
    }
    nodes->SetNodePlaces(std::move(places));
    NodeTargetsStats const& s = nodes->Stats();
    LOG_INFO("playerbots",
             "Quest node targets {} published: {} nodes with members, {} members ({} creature, {} object, {} "
             "areatrigger, {} floor), {} spawns without a node, {} spawn rows without a spawn, listedLeftOut {} "
             "(unreached spawns), built in {} ms, about {:.1f} MB (estimate)",
             build.build, s.nodes, s.members, s.membersByKind[0], s.membersByKind[1], s.membersByKind[2],
             s.membersByKind[3], s.spawnsWithoutNode, s.rowsWithoutSpawn, s.listedLeftOut, s.buildMs,
             static_cast<double>(nodes->ApproxBytes()) / BYTES_PER_MB);
    LogFarSpawns(*nodes, graph);
    nodeBook.Publish(std::move(nodes));
    nodeState.store(NodeTargetsState::Ready, std::memory_order_release);
    PublishNodeZones();  // questing-3 QT3b: when the quest index came first
}
}  // namespace

NodeTargetTables QueryNodeTargetTables()
{
    NodeTargetTables tables;
    if (QueryResult result = PlayerbotsDatabase.Query(
            "SELECT build, navmesh, graph_tag, graph_nodes, world_fingerprint, reach_yards, row_count, creature_rows, "
            "object_rows, areatrigger_rows, floor_rows FROM playerbots_quest_node_build"))
    {
        do
        {
            Field* fields = result->Fetch();
            NodeTargetBuildRow build;
            build.build = fields[0].Get<std::string>();
            build.navmesh = fields[1].Get<std::string>();
            build.graphTag = fields[2].Get<std::string>();
            build.graphNodes = fields[3].Get<uint32>();
            build.worldFingerprint = fields[4].Get<std::string>();
            build.reachYards = fields[5].Get<uint16>();
            build.rowCount = fields[6].Get<uint32>();
            build.creatureRows = fields[7].Get<uint32>();
            build.objectRows = fields[8].Get<uint32>();
            build.areatriggerRows = fields[9].Get<uint32>();
            build.floorRows = fields[10].Get<uint32>();
            tables.builds.push_back(std::move(build));
        } while (result->NextRow());
    }

    if (tables.builds.size() == 1)
        tables.rows.reserve(tables.builds.front().rowCount);
    if (QueryResult result =
            PlayerbotsDatabase.Query("SELECT node, kind, target_key, walked_yards FROM playerbots_quest_node_target"))
    {
        do
        {
            Field* fields = result->Fetch();
            NodeTargetRow row;
            row.node = fields[0].Get<uint32>();
            row.kind = fields[1].Get<uint8>();
            row.key = fields[2].Get<uint64>();
            row.walkedYards = fields[3].Get<uint16>();
            ++tables.byKind[std::min<std::size_t>(row.kind, NODE_TARGET_KINDS)];
            tables.rows.push_back(row);
        } while (result->NextRow());
    }
    return tables;
}

void LoadNodeTargets()
{
    uint32 const started = getMSTime();
    NodeTargetTables tables = QueryNodeTargetTables();
    std::vector<NodeTargetBuildRow>& builds = tables.builds;
    std::vector<NodeTargetRow>& rows = tables.rows;
    std::array<uint32, NODE_TARGET_KINDS + 1> const& byKind = tables.byKind;

    if (builds.size() != 1 || rows.empty())
    {
        std::string why = Acore::StringFormat(
            "{} build rows and {} target rows (a dataset is one build row and its rows)", builds.size(), rows.size());
        if (builds.empty() && rows.empty())
            LOG_INFO("server.loading",
                     ">> Quest node targets: the tables are empty; the planner holds no node targets");
        else
            LOG_WARN("server.loading", ">> Quest node targets: {}; none loaded, the planner holds no node targets",
                     why);
        SetReason(NodeTargetsState::NoDataset, std::move(why));
        return;
    }

    NodeTargetBuildRow const& build = builds.front();
    LOG_INFO("server.loading",
             ">> Loaded quest node targets {}: navmesh {}, graph {} of {} nodes, reach {} yd, world {}; {} rows of "
             "the build row's {} ({} creature, {} object, {} areatrigger, {} floor, {} of an unknown kind) in {} ms; "
             "built on a planner worker after the quest index's gather",
             build.build, build.navmesh, build.graphTag, build.graphNodes, build.reachYards, build.worldFingerprint,
             rows.size(), build.rowCount, byKind[0], byKind[1], byKind[2], byKind[3], byKind[NODE_TARGET_KINDS],
             GetMSTimeDiffToNow(started));
    {
        std::lock_guard<std::mutex> lock(nodeLock);
        buildRow = build;
        loaded = std::make_unique<LoadedRows>();
        loaded->build = std::move(builds.front());
        loaded->rows = std::move(rows);
    }
    nodeState.store(NodeTargetsState::Loaded, std::memory_order_release);
}

void BuildNodeTargets(std::vector<FieldSpawn>& spawns)
{
    std::unique_ptr<LoadedRows> rows;
    {
        std::lock_guard<std::mutex> lock(nodeLock);
        rows = std::move(loaded);
    }
    if (!rows)
        return;
    auto const start = std::chrono::steady_clock::now();
    try
    {
        // PN43: the spawns no walk reaches are no node's members or supply
        std::uint32_t const listed =
            LeaveOutListed(spawns, [](FieldSpawn const& s)
                           { return !UnreachedSpawns::CauseOfSpawn(static_cast<uint8>(s.kind), s.guid).empty(); });
        auto nodes = std::make_shared<NodeTargets>(NodeTargets::Build(std::move(rows->build), rows->rows, spawns));
        rows.reset();  // the loaded rows are not kept
        nodes->MutableStats().listedLeftOut = listed;
        nodes->MutableStats().buildMs = MsSince(start);
        {
            std::lock_guard<std::mutex> lock(nodeLock);
            builtStats = nodes->Stats();
            builtBytes = nodes->ApproxBytes();
            pending = std::move(nodes);
        }
        // Before the latch: once Built() is marked, the graph's call may finish and store Ready
        nodeState.store(NodeTargetsState::WaitingForGraph, std::memory_order_release);
    }
    catch (std::exception const& e)
    {
        LOG_ERROR("playerbots", "Quest node targets: the build failed: {}; the planner holds no node targets",
                  e.what());
        SetReason(NodeTargetsState::Failed, e.what());
        return;
    }
    if (nodeLatch.Built())
        FinishNodeTargets();
}

void NodeTargetsGraphReady()
{
    if (nodeLatch.GraphReady())
        FinishNodeTargets();
}

std::shared_ptr<NodeTargets const> Nodes() { return nodeBook.Current(); }

void PublishNodeZones()
{
    std::lock_guard<std::mutex> lock(zoneLock);
    if (zoneBook.Current())
        return;
    std::shared_ptr<NodeTargets const> const nodes = Nodes();
    std::shared_ptr<QuestIndex const> const quests = Quests();
    if (!nodes || !quests)
        return;
    auto const start = std::chrono::steady_clock::now();
    try
    {
        auto zones = std::make_shared<NodeZones const>(NodeZones::Build(TravelGraph::Instance(), *nodes, *quests));
        NodeZoneStats const& s = zones->Stats();
        LOG_INFO("playerbots",
                 "Node zones published: {} nodes, {} by their quest places, {} by the nearest zoned node, {} on a map "
                 "without one; built in {} ms. The planner's far routes are on",
                 s.nodes, s.fromPlaces, s.fromNearest, s.without, MsSince(start));
        zoneBook.Publish(std::move(zones));
    }
    catch (std::exception const& e)
    {
        LOG_ERROR("playerbots", "Node zones: the build failed: {}; the planner offers no far route", e.what());
    }
}

std::shared_ptr<NodeZones const> Zones() { return zoneBook.Current(); }

bool NodeTargetsPending()
{
    switch (nodeState.load(std::memory_order_acquire))
    {
        case NodeTargetsState::NotLoaded:
        case NodeTargetsState::Loaded:
        case NodeTargetsState::WaitingForGraph:
            return !graphFailed.load(std::memory_order_acquire);
        default:
            return false;
    }
}

void NodeTargetsGraphFailed() { graphFailed.store(true, std::memory_order_release); }

std::vector<std::string> NodeTargetsStatusLines()
{
    NodeTargetsState const state = nodeState.load(std::memory_order_acquire);
    std::optional<NodeTargetBuildRow> build;
    std::optional<NodeTargetsStats> stats;
    std::size_t bytes = 0;
    std::string why;
    {
        std::lock_guard<std::mutex> lock(nodeLock);
        build = buildRow;
        stats = builtStats;
        bytes = builtBytes;
        why = reason;
    }
    std::vector<std::string> lines;
    if (build)
        lines.push_back(Acore::StringFormat(
            "NODES build {}: navmesh {}, graph {} of {} nodes, reach {} yd, world {}; {} rows ({} creature, {} "
            "object, {} areatrigger, {} floor)",
            build->build, build->navmesh, build->graphTag, build->graphNodes, build->reachYards,
            build->worldFingerprint, build->rowCount, build->creatureRows, build->objectRows, build->areatriggerRows,
            build->floorRows));
    std::string verdict;
    switch (state)
    {
        case NodeTargetsState::NotLoaded:
            verdict = "not loaded (the planner loads them at startup)";
            break;
        case NodeTargetsState::NoDataset:
            verdict = "no dataset: " + why;
            break;
        case NodeTargetsState::Loaded:
            verdict = "loaded, building";
            break;
        case NodeTargetsState::WaitingForGraph:
            verdict = "built, waiting for the graph";
            break;
        case NodeTargetsState::Refused:
            verdict = "refused: " + why;
            break;
        case NodeTargetsState::Ready:
            verdict = "ready";
            break;
        case NodeTargetsState::Failed:
            verdict = "the build failed: " + why;
            break;
    }
    if (!stats)
    {
        lines.push_back("NODES " + verdict);
        return lines;
    }
    lines.push_back(Acore::StringFormat(
        "NODES {}: {} nodes with members, {} members ({} creature, {} object, {} areatrigger, {} floor), {} spawns "
        "without a node, {} spawn rows without a spawn, built in {} ms, {} bytes (about {:.1f} MB)",
        verdict, stats->nodes, stats->members, stats->membersByKind[0], stats->membersByKind[1],
        stats->membersByKind[2], stats->membersByKind[3], stats->spawnsWithoutNode, stats->rowsWithoutSpawn,
        stats->buildMs, bytes, static_cast<double>(bytes) / BYTES_PER_MB));
    return lines;
}
}  // namespace Planner
