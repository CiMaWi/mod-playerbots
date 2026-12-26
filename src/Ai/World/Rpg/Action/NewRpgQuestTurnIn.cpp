/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "CheckMountStateAction.h"
#include "EventLog.h"
#include "HandInRoomRules.h"
#include "InventorySlots.h"
#include "ItemAnswerRules.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "NewRpgAction.h"
#include "NewRpgBaseAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "ObjectMgr.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestItemUse.h"
#include "RoomCandidates.h"
#include "StatsWeightCalculator.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "WorldPacket.h"
#include "WorldSession.h"

bool NewRpgBaseAction::TurnInQuest(Quest const* quest, ObjectGuid guid)
{
    uint32 questID = quest->GetQuestId();

    if (bot->GetQuestRewardStatus(questID))
    {
        return false;
    }

    if (!bot->CanRewardQuest(quest, false))
    {
        return false;
    }

    CheckMountStateAction::LeaveTravelForm(bot);
    bot->PlayDistanceSound(621);

    WorldPacket p(CMSG_QUESTGIVER_CHOOSE_REWARD);
    p << guid << quest->GetQuestId();
    if (quest->GetRewChoiceItemsCount() <= 1)
    {
        p << 0;
        bot->GetSession()->HandleQuestgiverChooseRewardOpcode(p);
    }
    else
    {
        uint32 bestId = BestRewardIndex(quest);
        p << bestId;
        bot->GetSession()->HandleQuestgiverChooseRewardOpcode(p);
    }

    return true;
}

// questing WQ43 (WQ.49): room before a hand-in (HandInRoomRules.h). Run only at a hand-in the game refuses; a bot of
// the living world (KeepsLogRule) whose bags alone refuse the reward destroys the stacks worth least of those it may
// lose (RoomCandidates.h, as for loot: CN.39) until the reward's items fit, one Inventory destroyed_for_hand_in row
// each (id the item, amount the stack's worth). Nothing goes when the stacks that may go cannot make the room: the
// order then ends `bags`
bool NewRpgBaseAction::MakeRoomForHandIn(Quest const* quest)
{
    uint32 const choice = quest->GetRewChoiceItemsCount() > 1 ? BestRewardIndex(quest) : 0;
    if (bot->CanRewardQuest(quest, choice, false))
        return true;
    // A case bot's trace: why a full bot's hand-in makes room or not
    if (TestProbe::On(botAI->testConstraints))
    {
        auto const store = [this](uint32 itemId, uint32 count)
        {
            ItemPosCountVec dest;
            return itemId ? static_cast<int>(bot->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, itemId, count)) : -1;
        };
        LOG_INFO("playerbots",
                 "[Probe] {} hand-in room quest {} choice {} rewardable {} log rule {} destroys {} refuses {} "
                 "store choice {} fixed {} {} {} {}, free {}",
                 bot->GetName(), quest->GetQuestId(), choice, bot->CanRewardQuest(quest, false),
                 NewRpgHelpers::KeepsLogRule(botAI), TestConstraints::DestroysForSpace(botAI->testConstraints),
                 NewRpgHelpers::RoomRefusesReward(bot, quest, choice),
                 choice < QUEST_REWARD_CHOICES_COUNT
                     ? store(quest->RewardChoiceItemId[choice], quest->RewardChoiceItemCount[choice])
                     : -2,
                 store(quest->RewardItemId[0], quest->RewardItemIdCount[0]),
                 store(quest->RewardItemId[1], quest->RewardItemIdCount[1]),
                 store(quest->RewardItemId[2], quest->RewardItemIdCount[2]),
                 store(quest->RewardItemId[3], quest->RewardItemIdCount[3]), WorldTravel::FreeGeneralSlots(bot));
    }
    if (!NewRpgHelpers::HandInRewardable(bot, quest, choice, botAI->testConstraints))
        return false;
    uint32 needed = 0;
    auto const takes = [this, &needed](uint32 itemId, uint32 count)
    {
        ItemTemplate const* const proto = itemId ? sObjectMgr->GetItemTemplate(itemId) : nullptr;
        if (proto)
            needed += Planner::HandInRoom::SlotsFor(count, proto->GetMaxStackSize(), bot->GetItemCount(itemId, false));
    };
    if (quest->GetRewChoiceItemsCount() > 0 && choice < QUEST_REWARD_CHOICES_COUNT)
        takes(quest->RewardChoiceItemId[choice], quest->RewardChoiceItemCount[choice]);
    for (uint32 i = 0; i < QUEST_REWARDS_COUNT; ++i)
        takes(quest->RewardItemId[i], quest->RewardItemIdCount[i]);
    // The game said the bags are full: at least one slot is short, whatever the count of stacks found
    uint32 const slotsShort =
        std::max<uint32>(1, Planner::HandInRoom::SlotsShort(needed, WorldTravel::FreeGeneralSlots(bot)));

    WorldTravel::RoomCandidates const carried = WorldTravel::CarriedCandidates(botAI);
    std::vector<ItemAnswer::SlotWorth> stacks;
    stacks.reserve(carried.stacks.size());
    for (WorldTravel::SpaceCandidate const& candidate : carried.stacks)
        stacks.push_back({.copper = candidate.Worth, .untouchable = WorldTravel::Stays(candidate)});

    std::vector<std::size_t> const victims = ItemAnswer::SlotsToGive(stacks, slotsShort);
    if (TestProbe::On(botAI->testConstraints))
    {
        std::size_t const kept =
            std::count_if(stacks.begin(), stacks.end(), [](ItemAnswer::SlotWorth const& s) { return s.untouchable; });
        LOG_INFO("playerbots", "[Probe] {} hand-in room needed {} short {} stacks {} kept {} victims {}",
                 bot->GetName(), needed, slotsShort, stacks.size(), kept, victims.size());
    }
    for (std::size_t const at : victims)
    {
        Item* const item = carried.items[at];
        uint32 const itemId = item->GetEntry();
        // Destroyed units are no use: the use measure does not count them (NE8a)
        uint16 const nonUse = Planner::NonUseKindsOf(botAI, item->GetTemplate());
        uint32 const units = item->GetCount();
        bot->DestroyItem(item->GetBagSlot(), item->GetSlot(), true);
        Planner::NoteNonUse(botAI, nonUse, units);
        EventLog::Emit(bot, EventLog::EventType::Inventory, "destroyed_for_hand_in", itemId,
                       static_cast<int64>(stacks[at].copper));
    }
    if (!victims.empty())
        LOG_DEBUG("playerbots", "[Quest] {} destroyed {} stacks for the reward of quest {}", bot->GetName(),
                  victims.size(), quest->GetQuestId());
    return bot->CanRewardQuest(quest, choice, false);
}

uint32 NewRpgBaseAction::BestRewardIndex(Quest const* quest)
{
    ItemIds returnIds;
    ItemUsage bestUsage = ITEM_USAGE_NONE;
    if (quest->GetRewChoiceItemsCount() <= 1)
        return 0;
    else if (std::optional<uint32> const outlet = NewRpgHelpers::OutletChoice(botAI, quest))
        return *outlet;
    else
    {
        for (uint8 i = 0; i < quest->GetRewChoiceItemsCount(); ++i)
        {
            if (!NewRpgHelpers::CarriesChoice(bot, quest, i))
                continue;
            ItemUsage usage = AI_VALUE2(ItemUsage, "item usage", quest->RewardChoiceItemId[i]);
            if (usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_REPLACE)
                bestUsage = ITEM_USAGE_EQUIP;
            else if (usage == ITEM_USAGE_BAD_EQUIP && bestUsage != ITEM_USAGE_EQUIP)
                bestUsage = usage;
            else if (usage != ITEM_USAGE_NONE && bestUsage == ITEM_USAGE_NONE)
                bestUsage = usage;
        }
        StatsWeightCalculator calc(bot);
        std::vector<Planner::QuestExec::RewardChoice> choices;
        for (uint8 i = 0; i < quest->GetRewChoiceItemsCount(); ++i)
        {
            if (!NewRpgHelpers::CarriesChoice(bot, quest, i))
                continue;
            ItemUsage usage = AI_VALUE2(ItemUsage, "item usage", quest->RewardChoiceItemId[i]);
            if (usage == bestUsage || usage == ITEM_USAGE_REPLACE)
            {
                uint32 const itemId = quest->RewardChoiceItemId[i];
                ItemTemplate const* rewardProto = sObjectMgr->GetItemTemplate(itemId);
                uint8 rewardSlot = NULL_SLOT;
                if (rewardProto)
                    rewardSlot = botAI->FindEquipSlot(rewardProto, NULL_SLOT, true);
                choices.push_back(
                    {i, calc.CalculateItem(itemId, 0, rewardSlot), rewardProto ? rewardProto->SellPrice : 0});
            }
        }
        return choices.empty() ? NewRpgHelpers::AskedChoice(bot, quest) : Planner::QuestExec::PickReward(choices);
    }
}
