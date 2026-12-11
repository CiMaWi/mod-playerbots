/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The offline selftests' portal gates (questing-3 QT45b): the facts the server's loader reads from the core's stores
// for each portal link (TravelGraph::ReadPortalFacts), here from a folder of two world database exports and the DBCs,
// put through the server's own PortalGate. Without them TravelGraphSql::Load opens every portal to both sides at every
// level (e.g. a level 12 bot through a capital's portal to the Blasted Lands, which wants level 58).
//   <dir>/objects.tsv: entry, faction, level of the static portal objects (gameobject_template_addon.faction; the
//     level condition, source 17, on the object's spell)
//   <dir>/triggers.tsv: ID, target_map, target x, target y, smart (an areatrigger_scripts SmartTrigger row), level
//     (dungeon_access_template.min_level), keyed (dungeon_access_requirements rows) of every areatrigger_teleport row
// Both start with a header line and are tab separated (`ac.js db query world`; the queries are in the QT45b notes).
// The DBCs: AreaTrigger (id, map), Map (id, instance type), FactionTemplate (id, hostile mask)

#ifndef PLAYERBOTS_PORTALGATEFILES_H
#define PLAYERBOTS_PORTALGATEFILES_H

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "TravelGraphSql.h"
#include "TravelLegRules.h"

namespace PortalGateFiles
{
struct Trigger
{
    std::uint32_t targetMap{0};
    float targetX{0.0f};
    float targetY{0.0f};
    bool smart{false};
    std::uint32_t level{0};
    bool keyed{false};
};

struct StaticPortal
{
    std::uint32_t faction{0};
    std::uint32_t level{0};
};

struct Facts
{
    std::unordered_map<std::uint32_t, Trigger> triggers;            // areatrigger_teleport rows by ID
    std::unordered_map<std::uint32_t, StaticPortal> objects;        // by object entry
    std::unordered_map<std::uint32_t, std::uint32_t> triggerMaps;   // AreaTrigger.dbc: id -> map
    std::unordered_set<std::uint32_t> raidMaps;                     // Map.dbc: instance type 2
    std::unordered_map<std::uint32_t, std::uint32_t> hostileMasks;  // FactionTemplate.dbc: id -> hostile mask

    // ReadPortalFacts' facts of one link
    TravelPortalFacts Of(TravelLinkType type, std::uint32_t object) const
    {
        TravelPortalFacts facts;
        if (type == TravelLinkType::Portal)
        {
            facts.trigger = true;
            auto const map = triggerMaps.find(object);
            facts.known = map != triggerMaps.end();
            facts.triggerMap = facts.known ? map->second : 0;
            auto const row = triggers.find(object);
            if (row == triggers.end())
                return facts;
            facts.scripted = row->second.smart;
            facts.hasRow = true;
            facts.targetMap = row->second.targetMap;
            facts.targetX = row->second.targetX;
            facts.targetY = row->second.targetY;
            facts.minLevel = row->second.level;
            facts.keyed = row->second.keyed;
            facts.raid = raidMaps.count(row->second.targetMap) != 0;
            return facts;
        }
        auto const portal = objects.find(object);
        auto const hostile = portal == objects.end() ? hostileMasks.end() : hostileMasks.find(portal->second.faction);
        // FACTION_MASK_ALLIANCE 2, FACTION_MASK_HORDE 4; no faction template: both sides
        bool const known = hostile != hostileMasks.end();
        facts.teams = static_cast<std::uint8_t>((!known || !(hostile->second & 2u) ? TravelGraph::TAXI_ALLIANCE : 0) |
                                                (!known || !(hostile->second & 4u) ? TravelGraph::TAXI_HORDE : 0));
        facts.minLevel = portal == objects.end() ? 0 : portal->second.level;
        return facts;
    }
};

// The rows of a tab-separated export after its header line
inline std::vector<std::vector<std::string>> ReadTsv(std::filesystem::path const& file)
{
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(file);
    std::string line;
    bool header = true;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (header || line.empty())
        {
            header = false;
            continue;
        }
        std::vector<std::string> fields;
        std::istringstream split(line);
        std::string field;
        while (std::getline(split, field, '\t'))
            fields.push_back(field);
        rows.push_back(std::move(fields));
    }
    return rows;
}

// The gates from dir's exports and dbcDir's DBCs; empty with an error when a file is missing or short
inline TravelGraphSql::PortalGateOf Load(std::filesystem::path const& dir, std::filesystem::path const& dbcDir,
                                         std::string& error)
{
    auto facts = std::make_shared<Facts>();
    for (auto const& row : ReadTsv(dir / "triggers.tsv"))
        if (row.size() >= 7)
            facts->triggers[std::stoul(row[0])] = {static_cast<std::uint32_t>(std::stoul(row[1])),
                                                   std::stof(row[2]),
                                                   std::stof(row[3]),
                                                   std::stoul(row[4]) != 0,
                                                   static_cast<std::uint32_t>(std::stoul(row[5])),
                                                   std::stoul(row[6]) != 0};
    for (auto const& row : ReadTsv(dir / "objects.tsv"))
        if (row.size() >= 3)
            facts->objects[std::stoul(row[0])] = {static_cast<std::uint32_t>(std::stoul(row[1])),
                                                  static_cast<std::uint32_t>(std::stoul(row[2]))};
    for (auto const& record : TravelGraphSql::ReadDbc(dbcDir / "AreaTrigger.dbc"))
        if (record.size() > 1)
            facts->triggerMaps[record[0]] = record[1];
    for (auto const& record : TravelGraphSql::ReadDbc(dbcDir / "Map.dbc"))
        if (record.size() > 2 && record[2] == 2)
            facts->raidMaps.insert(record[0]);
    for (auto const& record : TravelGraphSql::ReadDbc(dbcDir / "FactionTemplate.dbc"))
        if (record.size() > 5)
            facts->hostileMasks[record[0]] = record[5];
    if (facts->triggers.empty() || facts->objects.empty() || facts->triggerMaps.empty() || facts->raidMaps.empty() ||
        facts->hostileMasks.empty())
    {
        error = "portal gates: missing or empty triggers.tsv / objects.tsv under " + dir.string() +
                " or AreaTrigger / Map / FactionTemplate DBC under " + dbcDir.string();
        return {};
    }
    return [facts](TravelLinkType type, std::uint32_t object, TravelGraphSql::PortalEnd const& from,
                   TravelGraphSql::PortalEnd const& to)
    { return PortalGate(facts->Of(type, object), from.mapId, to.mapId, to.x, to.y, TravelLegs::PORTAL_EXIT_YARDS); };
}
}  // namespace PortalGateFiles

#endif
