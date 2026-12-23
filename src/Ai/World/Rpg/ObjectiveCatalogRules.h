/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_OBJECTIVECATALOGRULES_H
#define _PLAYERBOT_OBJECTIVECATALOGRULES_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include "ObjectiveTable.h"

// Whether a row of the objectives' table holds in the loaded world (outdoor-pvp-objectives WOP10). Game-free: the world
// is a type with the lookups below. tests/objective-table-selftest.cpp checks it.
namespace Objectives
{
struct QuestFacts
{
    bool alliance{false};
    bool horde{false};
    bool daily{false};
    std::uint32_t minLevel{0};
};

struct TriggerFacts
{
    std::uint32_t map{0};
    float x{0.0f};
    float y{0.0f};
};

struct Flaw
{
    char const* word;
    std::uint32_t id;
};

constexpr float TRIGGER_YARDS = 5.0f;  // the table's place of a depot lies this near its area trigger

// The first thing of the row that does not hold; empty: the row is usable.
// World: float RadiusOf(entry), 0 when it is no capture point; std::optional<QuestFacts> QuestOf(id);
// std::optional<TriggerFacts> TriggerOf(id); bool HasObject(entry); bool HasCreature(entry);
// bool HasSpell(id)
template <class World>
std::optional<Flaw> FlawOf(AreaRow const& row, World const& world)
{
    for (Point const& point : row.points)
        if (!(world.RadiusOf(point.entry) > 0.0f))
            return Flaw{"capture_point", point.entry};
    std::uint32_t lowest = std::numeric_limits<std::uint32_t>::max();
    for (ObjectiveQuest const& quest : row.quests)
    {
        std::optional<QuestFacts> const facts = world.QuestOf(quest.id);
        if (!facts)
            return Flaw{"quest", quest.id};
        if (!(quest.side == SIDE_ALLIANCE ? facts->alliance : facts->horde))
            return Flaw{"quest_side", quest.id};
        if (facts->daily != quest.repeats)
            return Flaw{"quest_repeats", quest.id};
        lowest = std::min(lowest, facts->minLevel);
    }
    if (!row.quests.empty() && lowest != row.minLevel)
        return Flaw{"level", lowest};
    for (Depot const& depot : row.depots)
    {
        if (!depot.trigger)
            continue;
        std::optional<TriggerFacts> const facts = world.TriggerOf(depot.trigger);
        if (!facts || facts->map != row.map || std::hypot(facts->x - depot.x, facts->y - depot.y) > TRIGGER_YARDS)
            return Flaw{"area_trigger", depot.trigger};
    }
    for (std::uint32_t const entry : {row.load.source, row.load.dropped})
        if (entry && !world.HasObject(entry))
            return Flaw{"load", entry};
    if (row.load.aura && !world.HasSpell(row.load.aura))
        return Flaw{"load_aura", row.load.aura};
    for (std::uint32_t const guard : row.garrison.guards)
        if (guard && !world.HasCreature(guard))
            return Flaw{"guard", guard};
    for (RoostSite const& site : row.garrison.sites)
        for (auto const* const entries : {&site.roost, &site.wagon, &site.destroyed})
            for (std::uint32_t const entry : *entries)
                if (!world.HasObject(entry))
                    return Flaw{"roost", entry};
    if (row.work != Work::Plant)
        return std::nullopt;
    for (Standard const& standard : row.standards)
    {
        if (!world.HasCreature(standard.scout))
            return Flaw{"scout", standard.scout};
        if (!world.HasSpell(standard.aura))
            return Flaw{"standard_aura", standard.aura};
    }
    for (std::uint32_t const banner : row.graveyard.banners)
        if (!world.HasObject(banner))
            return Flaw{"banner", banner};
    return std::nullopt;
}
}  // namespace Objectives

#endif
