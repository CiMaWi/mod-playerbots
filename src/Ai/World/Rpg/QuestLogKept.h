/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTLOGKEPT_H
#define _PLAYERBOT_QUESTLOGKEPT_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "QuestFetchRules.h"
#include "QuestIndex.h"
#include "QuestLogRules.h"

// The log upkeep's "nothing to drop", kept with all it was decided on (logic-cost LH19): while Stays holds, a new pass
// of QuestLog::Abandon over the log drops nothing, so none is made. A new input of Abandon belongs here too. No game
// header: tests/quest-log-kept-selftest.cpp checks it with one mutant per input
namespace Planner
{
namespace QuestLog
{
// What the drop reads of a quest's status
enum class Mark : std::uint8_t
{
    Open,
    Ready,
    Failed
};

// What QuestFields::WorkLeft reads of a slot, but for its fetches
struct KeptWork
{
    std::uint32_t state{0};
    std::array<std::uint16_t, 4> counters{};
    std::array<std::uint16_t, 6> items{};
    bool explored{false};

    bool operator==(KeptWork const&) const = default;
};

struct KeptSlot
{
    std::uint32_t quest{0};  // 0: an empty slot
    std::uint16_t event{0};  // the holiday's game event; it ran when the verdict was kept, unless the quest was ready
    Mark mark{Mark::Open};
    bool worked{false};  // the green rule weighed its work left: its KeptWork is the next of KeptLog::work
};

struct KeptLog
{
    bool kept{false};
    std::uint8_t level{0};
    std::uint32_t yellowTakes{0};
    std::uint32_t craftQuest{0};
    std::vector<KeptSlot> slots;
    std::vector<KeptWork> work;
};

// Whether the kept verdict still holds. `log` answers for the bot now: Level(), YellowTakes(), CraftQuest(), Size()
// (slots), QuestAt(slot), MarkOf(quest), EventRuns(event), EventOf(quest) (0: none), WorkAt(slot, quest)
template <typename Log>
bool Stays(KeptLog const& kept, Log const& log)
{
    if (!kept.kept || kept.level != log.Level() || kept.yellowTakes != log.YellowTakes() ||
        kept.craftQuest != log.CraftQuest() || kept.slots.size() != log.Size())
        return false;
    std::size_t work = 0;
    for (std::size_t i = 0; i < kept.slots.size(); ++i)
    {
        KeptSlot const& slot = kept.slots[i];
        if (slot.quest != log.QuestAt(i))
            return false;
        if (!slot.quest)
            continue;
        if (slot.mark != log.MarkOf(slot.quest))
            return false;
        // a ready quest is never dropped, whatever else changes
        if (slot.mark == Mark::Ready)
            continue;
        if (slot.event && !log.EventRuns(slot.event))
            return false;
        if (slot.worked && kept.work[work++] != log.WorkAt(i, slot.quest))
            return false;
    }
    return true;
}

// Keeps the verdict of a pass that just dropped nothing. `index` is the published quest index, null while it builds.
// Nothing is kept when the green rule waits for the index, or weighed a quest with a fetch: its work left counts the
// bags, and no cheap sign tells that they changed
template <typename Log>
void Keep(KeptLog& kept, Log const& log, QuestIndex const* index)
{
    kept.kept = false;
    kept.level = log.Level();
    kept.yellowTakes = log.YellowTakes();
    kept.craftQuest = log.CraftQuest();
    kept.slots.clear();
    kept.work.clear();
    bool const weighsWork = kept.yellowTakes >= YELLOW_TAKES_IN_REACH;
    for (std::size_t i = 0; i < log.Size(); ++i)
    {
        KeptSlot slot{.quest = log.QuestAt(i)};
        if (slot.quest)
        {
            slot.event = log.EventOf(slot.quest);
            slot.mark = log.MarkOf(slot.quest);
        }
        if (slot.quest && slot.mark != Mark::Ready && weighsWork)
        {
            if (!index)
                return;
            QuestRecord const* const record = index->Find(slot.quest);
            slot.worked = record && GreenWork(*record, kept.level, kept.craftQuest, 1.0f) != 0.0f;
            if (slot.worked && QuestFetch::HasFetch(*record))
                return;
            if (slot.worked)
                kept.work.push_back(log.WorkAt(i, slot.quest));
        }
        kept.slots.push_back(slot);
    }
    kept.kept = true;
}
}  // namespace QuestLog
}  // namespace Planner

#endif
