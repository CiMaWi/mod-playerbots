/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The quest log's slots as the planner and the executor read them, with the fetches the core's log does not have
// (Questing-coverage, QuestFetchRules.h)

#include <algorithm>
#include <memory>

#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "PlannerSnapshot.h"
#include "Player.h"
#include "QuestDef.h"
#include "QuestFetchRules.h"
#include "QuestIndex.h"

namespace Planner
{
namespace
{
// A slot the core's log has: a kill, object or item count, or the event
bool CoreSlotOpen(Quest const* quest, QuestStatusData const& progress, int32 slot)
{
    if (slot == POI_NONE)
        return quest->HasSpecialFlag(QUEST_SPECIAL_FLAGS_EXPLORATION_OR_EVENT) && !progress.Explored;
    if (slot >= 0 && slot < QUEST_OBJECTIVES_COUNT)
        return quest->RequiredNpcOrGo[slot] != 0 &&
               progress.CreatureOrGOCount[slot] < quest->RequiredNpcOrGoCount[slot];
    int32 const item = slot - QUEST_OBJECTIVES_COUNT;
    return item >= 0 && item < QUEST_ITEM_OBJECTIVES_COUNT && quest->RequiredItemId[item] != 0 &&
           progress.ItemCount[item] < quest->RequiredItemCount[item];
}

bool FetchOpen(Player const* bot, Quest const* quest, QuestStatusData const& progress, QuestRecord const& record,
               int32 slot)
{
    QuestObjective const* const fetch = QuestFetch::FetchOf(record, slot);
    return fetch &&
           QuestFetch::ToFetch(record, slot, bot->HasItemCount(fetch->target, std::max<uint32>(fetch->count, 1)),
                               [quest, &progress](int32 other) { return CoreSlotOpen(quest, progress, other); });
}
}  // namespace

bool LogSlotOpen(Player const* bot, Quest const* quest, QuestStatusData const& progress, std::int32_t slot)
{
    if (!QuestFetch::IsFetch(slot))
        return CoreSlotOpen(quest, progress, slot);
    std::shared_ptr<QuestIndex const> const index = Quests();
    QuestRecord const* record = index ? index->Find(quest->GetQuestId()) : nullptr;
    return record && FetchOpen(bot, quest, progress, *record, slot);
}

void FillFetches(Player const* bot, QuestStatusData const& progress, QuestSlot& slot)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    QuestRecord const* record = index ? index->Find(slot.quest) : nullptr;
    if (!record || !QuestFetch::HasFetch(*record))
        return;
    if (Quest const* quest = sObjectMgr->GetQuestTemplate(slot.quest))
        for (std::size_t i = 0; i < QUEST_FETCHES; ++i)
        {
            int32 const at = POI_FIRST_FETCH + static_cast<int32>(i);
            QuestObjective const* const fetch = QuestFetch::FetchOf(*record, at);
            uint32 const wanted = fetch ? std::max<uint32>(fetch->count, 1) : 1;
            slot.items[QUEST_ITEMS + i] = static_cast<uint16>(
                fetch && FetchOpen(bot, quest, progress, *record, at) ? bot->GetItemCount(fetch->target) : wanted);
        }
}

std::uint32_t FetchMark(Player* bot, std::vector<QuestOrderOpen> const& open)
{
    std::shared_ptr<QuestIndex const> const index = Quests();
    std::uint32_t mark = 0;
    std::uint32_t last = 0;
    for (QuestOrderOpen const& need : open)
    {
        // A quest's needs stand together in the count
        QuestRecord const* record = index && need.quest != last ? index->Find(need.quest) : nullptr;
        last = need.quest;
        if (!record || !QuestFetch::HasFetch(*record))
            continue;
        auto const it = bot->getQuestStatusMap().find(need.quest);
        if (it == bot->getQuestStatusMap().end())
            continue;
        Quest const* const quest = sObjectMgr->GetQuestTemplate(need.quest);
        for (std::size_t i = 0; quest && i < QUEST_FETCHES; ++i)
            mark = mark * 31 + need.quest +
                   (FetchOpen(bot, quest, it->second, *record, POI_FIRST_FETCH + static_cast<int32>(i)) ? 2 : 1);
    }
    return mark;
}
}  // namespace Planner
