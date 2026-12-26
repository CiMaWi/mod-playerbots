/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TEST_QUESTPLACEFIXTURE_H
#define _PLAYERBOT_TEST_QUESTPLACEFIXTURE_H

#include <cmath>
#include <cstdint>

#include "QuestExecRules.h"
#include "QuestIndex.h"

// How the selftests read a quest's places and works out of an index: the nearest usable area of an objective, and the
// nearest open objective with the work the rules name for it. A reader for the checks, no rule of the module
namespace QuestPlaceFixture
{
// The objective's nearest area on the map that the side and the skills can use; nullptr when it has none there
template <typename HasSkill>
Planner::AreaPoint const* PlaceOf(Planner::QuestObjective const& objective, std::uint32_t mapId, float x, float y,
                                  std::uint8_t team, HasSkill hasSkill)
{
    Planner::AreaPoint const* best = nullptr;
    float bestYards = 0.0f;
    for (Planner::AreaPoint const& area : objective.areas)
    {
        float const yards = std::hypot(area.x - x, area.y - y);
        if (area.mapId != mapId || !AreaUsable(area, team, hasSkill) || (best && yards >= bestYards))
            continue;
        best = &area;
        bestYards = yards;
    }
    return best;
}

// The turn-in's place: PlaceOf of the quest's Turnin objective
inline Planner::AreaPoint const* TurnInPlace(Planner::QuestRecord const& quest, std::uint32_t mapId, float x, float y,
                                             std::uint8_t team)
{
    for (Planner::QuestObjective const& objective : quest.objectives)
        if (objective.kind == Planner::ObjectiveKind::Turnin)
            return PlaceOf(objective, mapId, x, y, team, [](std::uint16_t, std::uint16_t) { return true; });
    return nullptr;
}

// The nearest open objective of a quest, or its refusal; neither: nothing open has a place
struct Found
{
    bool refused{false};
    bool works{false};
    Planner::QuestExec::Work work{Planner::QuestExec::Work::Count};
    std::uint32_t objective{0};
    Planner::AreaPoint const* place{nullptr};
};

// `open(slot)`: whether the objective of that quest-log slot still needs progress (StartRefusal's)
template <typename Open>
Found Nearest(Planner::QuestRecord const& quest, Open open, std::uint32_t mapId, float x, float y, std::uint8_t team)
{
    using namespace Planner::QuestExec;
    if (Step const refused = StartRefusal(quest, team, open); refused.act == Act::Refused)
        return {true, false, refused.work, refused.objective};
    Found found;
    float best = 0.0f;
    for (std::uint32_t i = 0; i < ObjectiveCount(quest); ++i)
    {
        Planner::QuestObjective const& objective = ObjectiveAt(quest, i);
        Work const work = WorkOf(objective, team);
        if (work == Work::Count || !open(objective.poiIndex) || Planner::WaitsForSlot(objective, open))
            continue;
        Planner::AreaPoint const* const place =
            PlaceOf(objective, mapId, x, y, team, [](std::uint16_t, std::uint16_t) { return true; });
        float const yards = place ? std::hypot(place->x - x, place->y - y) : 0.0f;
        if (!place || (found.works && yards >= best))
            continue;
        found = {false, true, work, i, place};
        best = yards;
    }
    return found;
}
}  // namespace QuestPlaceFixture

#endif
