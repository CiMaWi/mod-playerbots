/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTITEMUSE_H
#define _PLAYERBOT_QUESTITEMUSE_H

#include "ItemTemplate.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"

// What a bot's quest log wants of an item (questing QU4; the one rule QU14's ownership reads too). Reads only the bot
// and the loaded quest templates.

struct LogItemWant
{
    bool open = false;   // an incomplete quest wants it
    bool ready = false;  // a complete one does
};

// The quest asks for the item: an objective, its source item or an item it drops for an objective
inline bool QuestWantsItem(Quest const& quest, uint32 itemId)
{
    if (quest.GetSrcItemId() == itemId)
        return true;
    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (quest.RequiredItemId[i] == itemId && quest.RequiredItemCount[i])
            return true;
    for (uint8 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
        if (quest.ItemDrop[i] == itemId)
            return true;

    return false;
}

inline LogItemWant LogWantOfItem(Player* bot, uint32 itemId)
{
    LogItemWant want;
    for (uint16 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
    {
        uint32 const questId = bot->GetQuestSlotQuestId(slot);
        Quest const* const quest = questId ? sObjectMgr->GetQuestTemplate(questId) : nullptr;
        if (!quest || !QuestWantsItem(*quest, itemId))
            continue;

        QuestStatus const status = bot->GetQuestStatus(questId);
        want.open = want.open || status == QUEST_STATUS_INCOMPLETE;
        want.ready = want.ready || status == QUEST_STATUS_COMPLETE;
    }

    return want;
}

// The item starts a quest the bot can still take
inline bool StartsTakeableQuest(Player* bot, ItemTemplate const& proto)
{
    Quest const* const quest = proto.StartQuest ? sObjectMgr->GetQuestTemplate(proto.StartQuest) : nullptr;
    return quest && bot->CanTakeQuest(quest, false);
}

#endif
