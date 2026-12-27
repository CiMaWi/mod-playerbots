/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TRAVELGRAPHSQL_H
#define _PLAYERBOT_TRAVELGRAPHSQL_H

// The offline selftests' travel graph: the INSERT rows of data/sql/playerbots/base/playerbots_travelnode*.sql and of
// the updates under data/sql/playerbots/updates/, or of a graph directory's files alone (a graph that replaces the
// three tables and the crossing table whole), fed into the TravelGraphBuilder the server's loader uses, plus the
// TaxiPath and TaxiNodes DBC
// files the server reads from its stores (tests/travel-graph-selftest.cpp, tests/route-rules-selftest.cpp)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "TravelGraph.h"

namespace TravelGraphSql
{
// The values of one "(1, 'a, b', 2.5)," row, quotes removed; false when the line is no row
inline bool SplitRow(std::string const& line, std::vector<std::string>& values)
{
    values.clear();
    std::size_t const start = line.find_first_not_of(" \t");
    if (start == std::string::npos || line[start] != '(')
        return false;

    std::string value;
    bool quoted = false;
    for (std::size_t i = start + 1; i < line.size(); ++i)
    {
        char const c = line[i];
        if (quoted)
        {
            if (c == '\\' && i + 1 < line.size())
                value += line[++i];
            else if (c == '\'' && i + 1 < line.size() && line[i + 1] == '\'')
                value += line[++i];
            else if (c == '\'')
                quoted = false;
            else
                value += c;
        }
        else if (c == '\'')
            quoted = true;
        else if (c == ',' || c == ')')
        {
            values.push_back(value);
            value.clear();
            if (c == ')')
                return true;
        }
        else if (c != ' ')
            value += c;
    }
    return false;
}

// Calls onRow for each row inserted into table by the file; the rows follow an "INSERT INTO `table`" line
inline std::size_t ReadRows(std::filesystem::path const& file, std::string const& table,
                            std::function<void(std::vector<std::string> const&)> const& onRow)
{
    std::ifstream in(file);
    std::string const insert = "INSERT INTO `" + table + "`";
    std::string line;
    std::vector<std::string> values;
    bool inTable = false;
    std::size_t rows = 0;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.rfind("INSERT INTO", 0) == 0)
        {
            inTable = line.rfind(insert, 0) == 0;
            // A one-line insert carries its row after VALUES
            std::size_t const at = line.find("VALUES");
            if (inTable && at != std::string::npos && SplitRow(line.substr(at + 6), values))
            {
                onRow(values);
                ++rows;
            }
            continue;
        }
        if (inTable && line.rfind("VALUES", 0) == 0)
        {
            if (SplitRow(line.substr(6), values))
            {
                onRow(values);
                ++rows;
            }
            continue;
        }
        if (inTable && SplitRow(line, values))
        {
            onRow(values);
            ++rows;
        }
        else if (!line.empty() && line[0] != '(' && line[0] != ' ')
            inTable = false;
    }
    return rows;
}

inline std::uint32_t U(std::string const& value) { return static_cast<std::uint32_t>(std::stoul(value)); }
inline float F(std::string const& value) { return std::stof(value); }
// The offline twin has no core to read a vessel's period from (the server's loader does): a ship or zeppelin gets
// this one and, with no ride read, half of it for the crossing
constexpr std::uint32_t TEST_VESSEL_PERIOD_MS = 240000;

// The uint32 fields of a WDBC file's records; empty when the file is missing or malformed
inline std::vector<std::vector<std::uint32_t>> ReadDbc(std::filesystem::path const& file)
{
    std::ifstream in(file, std::ios::binary);
    char magic[4]{};
    std::uint32_t header[4]{};  // records, fields, record size, string block size
    in.read(magic, 4);
    in.read(reinterpret_cast<char*>(header), sizeof(header));
    if (!in || std::memcmp(magic, "WDBC", 4) != 0 || header[2] != header[1] * 4)
        return {};

    std::vector<std::vector<std::uint32_t>> records(header[0], std::vector<std::uint32_t>(header[1]));
    for (auto& record : records)
        in.read(reinterpret_cast<char*>(record.data()), static_cast<std::streamsize>(header[2]));
    return in ? records : std::vector<std::vector<std::uint32_t>>{};
}

struct LoadInfo
{
    std::size_t rows[3]{};  // nodes, links, points read
    std::size_t crossingRows{0};
    std::size_t taxiNodes{0};
    std::size_t taxiPaths{0};
    std::uint32_t loadMs{0};
    std::size_t portalsLeftOut{0};  // with a PortalGateOf: the portal links the gate leaves out, as the server's loader
    std::size_t portalsGated{0};    // and those it keeps for one side or from a level only
};

// One end of a portal link, as PortalGate reads it
struct PortalEnd
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
};

// A portal link's gate as the server's loader sets it (TravelGraph.cpp: ReadPortalFacts, PortalGate), from the
// caller's copy of the core's facts (tests/PortalGateFiles.h). None: every portal link stays in, open to both sides at
// every level, which the server's graph is not
using PortalGateOf = std::function<TravelPortalGate(TravelLinkType type, std::uint32_t object, PortalEnd const& from,
                                                    PortalEnd const& to)>;

// The .sql files of dir in name (date) order
inline std::vector<std::filesystem::path> SqlFiles(std::filesystem::path const& dir)
{
    std::vector<std::filesystem::path> files;
    for (auto const& entry : std::filesystem::directory_iterator(dir))
        if (entry.path().extension() == ".sql")
            files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    return files;
}

// True when file deletes every row of table before its first INSERT (a graph build's "DELETE FROM `table`;")
inline bool EmptiesTable(std::filesystem::path const& file, std::string const& table)
{
    std::ifstream in(file, std::ios::binary);
    std::string const statement = "DELETE FROM `" + table + "`;";
    std::string line;
    while (std::getline(in, line) && line.rfind("INSERT", 0) != 0)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line == statement)
            return true;
    }
    return false;
}

// GP8: a synthetic zone stands in for the engine's area lookup, which the server's loader asks
// on the world thread (the real zones are proven live by global progression GP11): on map 530 the Isle of Quel'Danas
// east of x 11500, the blood elf and draenei lands south of y -4000, Outland elsewhere. Every other map: no zone
constexpr std::uint32_t OUTLAND_MAP = 530;
constexpr std::uint32_t NORTHREND_MAP = 571;
constexpr std::uint32_t HELLFIRE = 3483;
constexpr std::uint32_t ISLE = 4080;
constexpr std::uint32_t EVERSONG = 3430;
constexpr std::uint32_t AZUREMYST = 3524;

inline std::uint32_t TestZone(TravelGraphNode const& node)
{
    if (node.mapId != OUTLAND_MAP)
        return 0;
    if (node.x > 11500.0f)
        return ISLE;
    if (node.y < -4000.0f)
        return node.x > 0.0f ? EVERSONG : AZUREMYST;
    return HELLFIRE;
}

// Tier 1 as global progression closes it (GP2): Northrend, the four later raids of the old world, every dungeon and
// raid of the two later expansions (the module takes them from the map store), Outland's zones and the Isle, and the
// four ships and zeppelins to Northrend. Its quests and loot do not touch the graph
inline ContentLocks::LockSet TierOne()
{
    ContentLocks::LockSet set;
    set.tier = 1;
    set.maps = {NORTHREND_MAP, 469, 309, 509, 531, 269, 532, 534, 540, 542, 543, 544, 545, 546, 547, 548, 550, 552,
                553,           554, 555, 556, 557, 558, 560, 564, 565, 568, 580, 585, 533, 574, 575, 576, 578, 595,
                599,           600, 601, 602, 603, 604, 608, 615, 616, 619, 624, 631, 632, 649, 650, 658, 668, 724};
    for (std::uint32_t const zone : {HELLFIRE, 3518u, 3519u, 3520u, 3521u, 3522u, 3523u, 3703u, 3917u, ISLE})
        set.CloseZone(OUTLAND_MAP, zone);
    set.transports = {181688, 181689, 186238, 190536};
    return set;
}

// Builds and publishes graph from the module at root, or from graphDir's files alone when it is given; dbcDir empty =
// no TaxiPath data (no flight is usable). locks and zoneOf: a tier's closed places, as the server's loader passes them
// (TravelGraphBuilder::SetLocks); none by default. gateOf: the portal links' gates (PortalGateOf); none by default
inline bool Load(std::filesystem::path const& root, std::filesystem::path const& dbcDir, TravelGraph& graph,
                 LoadInfo& info, std::string& error, std::filesystem::path const& graphDir = {},
                 ContentLocks::LockSet const& locks = {}, TravelGraphBuilder::ZoneOf zoneOf = {},
                 PortalGateOf const& gateOf = {})
{
    std::filesystem::path const base = root / "data" / "sql" / "playerbots" / "base";
    std::filesystem::path const updatesDir = root / "data" / "sql" / "playerbots" / "updates";
    if (graphDir.empty() && !std::filesystem::exists(base / "playerbots_travelnode_path.sql"))
    {
        error = "no shipped graph under " + base.string();
        return false;
    }
    if (!graphDir.empty() && !std::filesystem::is_directory(graphDir))
    {
        error = "no graph directory " + graphDir.string();
        return false;
    }

    // Updates apply after the base files, in name (date) order, with their DELETEs ignored: a delete of the shipped
    // updates removes rows the base lacks, and a duplicate node id fails the build. A graph build's files replace
    // the three tables whole (each starts with a DELETE and numbers the nodes anew): a graph directory's are read
    // alone, and a shipped update that empties a table starts that table's list anew
    std::vector<std::filesystem::path> const updates = graphDir.empty() ? SqlFiles(updatesDir) : SqlFiles(graphDir);
    auto const files = [&](char const* table)
    {
        std::vector<std::filesystem::path> list;
        if (graphDir.empty())
            list.push_back(base / (std::string(table) + ".sql"));
        for (auto const& update : updates)
        {
            if (graphDir.empty() && EmptiesTable(update, table))
                list.clear();
            list.push_back(update);
        }
        return list;
    };

    auto const started = std::chrono::steady_clock::now();
    TravelGraphBuilder builder;
    builder.SetLocks(locks, std::move(zoneOf));
    std::unordered_map<std::uint32_t, PortalEnd> ends;  // with gateOf: every node's place, for the portal links
    for (auto const& file : files("playerbots_travelnode"))
        info.rows[0] += ReadRows(file, "playerbots_travelnode",
                                 [&builder, &ends, &gateOf](std::vector<std::string> const& v)
                                 {
                                     if (gateOf)
                                         ends[U(v[0])] = {U(v[2]), F(v[3]), F(v[4])};
                                     // The dated update's rows carry the outdoor flag as an eighth value (NULL = none)
                                     // and a graph build's rows the kind as a ninth (pathing PA117b; none = `old`)
                                     std::int8_t const outdoor = v.size() > 7 && v[7] != "NULL"
                                                                     ? (U(v[7]) ? std::int8_t(1) : std::int8_t(0))
                                                                     : std::int8_t(-1);
                                     builder.AddNode(U(v[0]), v[1], U(v[2]), F(v[3]), F(v[4]), F(v[5]), outdoor,
                                                     v.size() > 8 ? std::string_view(v[8]) : std::string_view());
                                 });
    // The graph round's row comes in the node file, after the node rows: the files that set the node table set it
    for (auto const& file : files("playerbots_travelnode"))
        ReadRows(file, "playerbots_travelnode_round",
                 [&builder](std::vector<std::string> const& v) { builder.SetRound(v[0]); });
    // The vessels' stored crossings (WT70c): no object templates here to check a row's display id against (v[2]), and
    // no core to read a stop's window from
    for (auto const& file : files("playerbots_travelnode_crossing"))
        info.crossingRows += ReadRows(file, "playerbots_travelnode_crossing",
                                      [&builder](std::vector<std::string> const& v)
                                      {
                                          TravelGraphBuilder::CrossingRow row;
                                          row.entry = U(v[0]);
                                          row.guid = U(v[1]);
                                          row.stop = U(v[3]);
                                          row.mapId = U(v[4]);
                                          row.x = F(v[5]);
                                          row.y = F(v[6]);
                                          row.z = F(v[7]);
                                          row.o = F(v[8]);
                                          row.direction = U(v[9]);
                                          row.seq = U(v[10]);
                                          row.kind = U(v[11]);
                                          row.dock = {F(v[12]), F(v[13]), F(v[14])};
                                          row.deck = {F(v[15]), F(v[16]), F(v[17])};
                                          row.gap = F(v[18]);
                                          row.rise = F(v[19]);
                                          builder.AddCrossing(row);
                                      });
    for (auto const& file : files("playerbots_travelnode_link"))
        info.rows[1] +=
            ReadRows(file, "playerbots_travelnode_link",
                     [&builder, &ends, &gateOf, &info](std::vector<std::string> const& v)
                     {
                         TravelGraphBuilder::LinkRow row;
                         row.fromId = U(v[0]);
                         row.toId = U(v[1]);
                         row.type = U(v[2]);
                         row.object = U(v[3]);
                         row.distance = F(v[4]);
                         row.swim = F(v[5]);
                         row.extraCost = F(v[6]);
                         // No core to read a vessel's period from: a fixed test period
                         if (row.type == 3 && row.object && row.extraCost < 1.0f)
                             row.periodMs = TEST_VESSEL_PERIOD_MS;
                         // A portal link's gate, as the server's loader sets it (TravelGraph.cpp)
                         bool const portal = row.type == static_cast<std::uint32_t>(TravelLinkType::Portal) ||
                                             row.type == static_cast<std::uint32_t>(TravelLinkType::StaticPortal);
                         auto const from = ends.find(row.fromId);
                         auto const to = ends.find(row.toId);
                         if (gateOf && portal && from != ends.end() && to != ends.end())
                         {
                             TravelPortalGate const gate =
                                 gateOf(static_cast<TravelLinkType>(row.type), row.object, from->second, to->second);
                             if (gate.use != TravelPortalUse::Usable)
                             {
                                 ++info.portalsLeftOut;
                                 builder.LeaveOut(row.fromId, row.toId);
                                 return;
                             }
                             row.useTeams = gate.teams;
                             row.useLevel = gate.level;
                             row.useRaid = gate.raid;
                             info.portalsGated += gate.teams != TRAVEL_BOTH_TEAMS || gate.level || gate.raid ? 1 : 0;
                         }
                         builder.AddLink(row);
                     });

    if (!dbcDir.empty())
    {
        // TaxiNodes.dbc: field 0 id, 22 MountCreatureID[0] (Horde), 23 MountCreatureID[1] (Alliance);
        // TaxiPath.dbc: id, from, to, price (DBCfmt.h TaxiNodesEntryfmt, TaxiPathEntryfmt)
        auto const nodes = ReadDbc(dbcDir / "TaxiNodes.dbc");
        auto const paths = ReadDbc(dbcDir / "TaxiPath.dbc");
        if (nodes.empty() || nodes.front().size() != 24 || paths.empty() || paths.front().size() != 4)
        {
            error = "no TaxiNodes.dbc / TaxiPath.dbc of the 3.3.5 layout under " + dbcDir.string();
            return false;
        }
        for (auto const& record : nodes)
            builder.AddTaxiNode(record[0], record[23] != 0, record[22] != 0);
        for (auto const& record : paths)
            builder.AddTaxiPath(record[0], record[1], record[2], record[3]);
        info.taxiNodes = nodes.size();
        info.taxiPaths = paths.size();
    }

    if (!builder.EndLinks(error))
        return false;
    for (auto const& file : files("playerbots_travelnode_path"))
        info.rows[2] += ReadRows(file, "playerbots_travelnode_path", [&builder](std::vector<std::string> const& v)
                                 { builder.AddPoint(U(v[0]), U(v[1]), U(v[2]), U(v[3]), F(v[4]), F(v[5]), F(v[6])); });
    if (!builder.Finish(graph, error))
        return false;

    info.loadMs = static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
    graph.Publish(info.loadMs, 0);
    return true;
}
}  // namespace TravelGraphSql

#endif
