/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTITEMUSE_H
#define _PLAYERBOT_QUESTITEMUSE_H

#include "ItemTemplate.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "QuestDef.h"
#include "QuestIndex.h"
#include "QuestItemRules.h"
#include "QuestLogWalk.h"
#include "SpellInfo.h"
#include "SpellMgr.h"

// What a bot's quest log wants of an item (questing QU4) and whether the bot owns it as a quest item (QU14: the rule
// in QuestItemRules.h, read by the item's usage, the room before a hand-in, the planner's snapshot and the hourly
// Carry row). Reads only the bot and the loaded quest, item and spell templates.

struct LogItemWant
{
    bool open = false;   // an incomplete quest wants it
    bool ready = false;  // a complete one does
};

// The item's spell makes an item an objective of the quest asks for: a quest tool
inline bool MakesObjectiveItem(Quest const& quest, ItemTemplate const& proto)
{
    for (uint8 i = 0; i < MAX_ITEM_SPELLS; ++i)
    {
        SpellInfo const* const spell =
            proto.Spells[i].SpellId ? sSpellMgr->GetSpellInfo(proto.Spells[i].SpellId) : nullptr;
        if (!spell)
            continue;
        for (uint8 effect = 0; effect < MAX_SPELL_EFFECTS; ++effect)
        {
            uint32 const made =
                spell->Effects[effect].Effect == SPELL_EFFECT_CREATE_ITEM ? spell->Effects[effect].ItemType : 0;
            for (uint8 j = 0; made && j < QUEST_ITEM_OBJECTIVES_COUNT; ++j)
                if (quest.RequiredItemId[j] == made && quest.RequiredItemCount[j])
                    return true;
        }
    }

    return false;
}

// The quest asks for the item: an objective, its source item, an item it drops for an objective, or a tool
inline bool QuestWantsItem(Quest const& quest, ItemTemplate const& proto)
{
    uint32 const itemId = proto.ItemId;
    if (quest.GetSrcItemId() == itemId)
        return true;
    for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; ++i)
        if (quest.RequiredItemId[i] == itemId && quest.RequiredItemCount[i])
            return true;
    for (uint8 i = 0; i < QUEST_SOURCE_ITEM_IDS_COUNT; ++i)
        if (quest.ItemDrop[i] == itemId)
            return true;

    return MakesObjectiveItem(quest, proto);
}

inline LogItemWant LogWantOfItem(Player* bot, ItemTemplate const& proto)
{
    LogItemWant want;
    // The item that calls or revives a quest's ender is in no field of the quest
    std::shared_ptr<Planner::QuestIndex const> const index =
        proto.Class == ITEM_CLASS_QUEST ? Planner::Quests() : nullptr;
    ForEachLogQuest(
        bot,
        [&](uint16 /*slot*/, uint32 questId)
        {
            Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
            if (!quest || (!QuestWantsItem(*quest, proto) && !(index && index->CallsEnder(questId, proto.ItemId))))
                return;

            QuestStatus const status = bot->GetQuestStatus(questId);
            want.open = want.open || status == QUEST_STATUS_INCOMPLETE;
            want.ready = want.ready || status == QUEST_STATUS_COMPLETE;
        });

    return want;
}

// A quest item by its template: of the class "quest", bound as one, or a starter
inline bool IsQuestItem(ItemTemplate const& proto)
{
    return proto.Class == ITEM_CLASS_QUEST || proto.Bonding == BIND_QUEST_ITEM || proto.StartQuest;
}

// The item's ties to the bot, the log's want already read. A starter's quest is done when it is rewarded and not
// repeatable (a seasonal one comes again with its season), barred when the bot's class or race can never take it
inline WorldTravel::QuestItemTie QuestItemTieOf(Player* bot, ItemTemplate const& proto, LogItemWant const& want)
{
    WorldTravel::QuestItemTie tie;
    tie.wantedByLog = want.open || want.ready;
    Quest const* const starts = proto.StartQuest ? sObjectMgr->GetQuestTemplate(proto.StartQuest) : nullptr;
    tie.startsQuest = starts != nullptr;
    tie.starterDone =
        starts && !starts->IsSeasonal() && bot->GetQuestStatus(starts->GetQuestId()) == QUEST_STATUS_REWARDED;
    tie.starterBarred = starts && (!bot->SatisfyQuestClass(starts, false) || !bot->SatisfyQuestRace(starts, false));
    return tie;
}

// The bot owns the item as a quest item (WorldTravel::OwnedQuestItem). A persistent bot may sell or destroy the units
// beyond what its quests count (ItemAnswer::RoomRulesOf); any other bot sells and destroys none
inline bool OwnsQuestItem(Player* bot, ItemTemplate const& proto)
{
    return WorldTravel::OwnedQuestItem(QuestItemTieOf(bot, proto, LogWantOfItem(bot, proto)));
}

#endif
