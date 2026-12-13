/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_KILLVALUES_H
#define _PLAYERBOT_KILLVALUES_H

#include <cstdint>
#include <span>
#include <unordered_map>

#include "QuestFields.h"

// What a kill or a use is worth to one bot (questing-2 QS.25, PLAN 3.2): per creature or object kind, the sum over the
// open needs it serves of the chance times the worth of one credit, and what the kill or use costs, counted once
// whatever it serves. Built from a span of needs where the needs are built (a planner job, the bot's thread) and not
// kept up by quest events. Pure; tests/quest-fields-selftest.cpp checks it
namespace Planner
{
namespace QuestFields
{
// Seconds a kill costs, a use on a creature and an item's kill too; an object's use costs the object's seconds
inline float SecondsPerTarget(FieldKind kind)
{
    return kind == FieldKind::Object ? QuestPlan::OBJECT_SECONDS : QuestPlan::KILL_SECONDS;
}

// The same with the bench's factors (questing-3 QT33, RoughFigures); the route's offers price their stays by it
inline float SecondsPerTarget(FieldKind kind, RoughFigures const& rough)
{
    return SecondsPerTarget(kind) * (kind == FieldKind::Object ? rough.objectSeconds : rough.killSeconds);
}

// Whether a need's credits come from killing or using its sources: a hand-in's or take's sources are visits, the
// fieldless kinds have none
inline bool KilledOrUsed(NeedKind kind)
{
    switch (kind)
    {
        case NeedKind::Kill:
        case NeedKind::Loot:
        case NeedKind::Chest:
        case NeedKind::Object:
        case NeedKind::Use:
        case NeedKind::Cast:
            return true;
        default:
            return false;
    }
}

// Grind's order (QS.25, PLAN 3.2 *Which target*): a target with a value goes before one with none, the nearer within
// each; whether one with `hasValue` at `distance` goes before the best so far. The value's size is not compared
inline bool GrindBefore(bool hasValue, float distance, bool bestHasValue, float bestDistance)
{
    return hasValue != bestHasValue ? hasValue : distance < bestDistance;
}

// The values of the needs' kinds, immutable once built; a wide need's kinds are in it (QS.24)
class KillValues
{
public:
    KillValues() = default;

    explicit KillValues(std::span<Need const> needs)
    {
        for (Need const& need : needs)
        {
            if (!need.left || !KilledOrUsed(need.kind))
                continue;
            for (NeedSource const& source : need.sources)
                _values[Key(source.kind, source.entry)] += source.chance * need.worthPerCredit;
        }
    }

    // The worth of one kill or use of the kind, 0 when it serves no open need
    float Of(FieldKind kind, std::uint32_t entry) const
    {
        auto const it = _values.find(Key(kind, entry));
        return it == _values.end() ? 0.0f : it->second;
    }

private:
    static std::uint64_t Key(FieldKind kind, std::uint32_t entry)
    {
        return (static_cast<std::uint64_t>(kind) << 32) | entry;
    }

    std::unordered_map<std::uint64_t, float> _values;
};
}  // namespace QuestFields
}  // namespace Planner

#endif
