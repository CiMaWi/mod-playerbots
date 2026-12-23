/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTFETCHRULES_H
#define _PLAYERBOT_QUESTFETCHRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "QuestExecRules.h"
#include "QuestIndex.h"

// Questing-coverage: a use whose item the world must give first. The quest names the item among its ItemDrop items (or
// its required ones) and its creatures or chests hold it. The index gives the quest an own Item objective for an
// ItemDrop item, in a slot the core's log does not have (POI_FIRST_FETCH), and the use waits for the item's slot
// (QuestObjective::needs). So do the parts of an item the bot makes (QuestBring::parts), at their count. No game
// header: tests/quest-fetch-selftest.cpp checks it
namespace Planner
{
namespace QuestFetch
{
constexpr bool IsFetch(std::int32_t slot) { return slot >= POI_FIRST_FETCH && slot < POI_FIRST_FETCH + FETCH_SLOTS; }

// The index of a fetch slot, as of its ItemDrop item
constexpr std::size_t DropOf(std::int32_t slot) { return static_cast<std::size_t>(slot - POI_FIRST_FETCH); }

// The objective of a fetch slot; null without one
inline QuestObjective const* FetchOf(QuestRecord const& quest, std::int32_t slot)
{
    auto const it = std::find_if(quest.objectives.begin(), quest.objectives.end(),
                                 [slot](QuestObjective const& objective) { return objective.poiIndex == slot; });
    return IsFetch(slot) && it != quest.objectives.end() ? &*it : nullptr;
}

// Whether the quest has a fetch: only then do its slots cost a look at the bags
inline bool HasFetch(QuestRecord const& quest)
{
    return std::any_of(quest.objectives.begin(), quest.objectives.end(),
                       [](QuestObjective const& objective) { return IsFetch(objective.poiIndex); });
}

// Whether the item of a fetch slot is still to be fetched: the bot does not hold its count and a use that waits for it
// is open. `open(slot)` answers for the log's own slots
template <typename Open>
bool ToFetch(QuestRecord const& quest, std::int32_t slot, bool holds, Open open)
{
    if (holds || !IsFetch(slot))
        return false;
    for (std::uint32_t i = 0; i < QuestExec::ObjectiveCount(quest); ++i)
        if (QuestObjective const& objective = QuestExec::ObjectiveAt(quest, i);
            NeedsSlot(objective, slot) && open(objective.poiIndex))
            return true;
    return false;
}

// Whether the objective waits for its item: the slot it needs is open
template <typename Open>
bool Waits(QuestObjective const& objective, Open open)
{
    return WaitsForSlot(objective, open);
}
}  // namespace QuestFetch
}  // namespace Planner

#endif
