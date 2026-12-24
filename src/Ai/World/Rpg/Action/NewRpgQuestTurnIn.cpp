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

#include "BroadcastHelper.h"
#include "CheckMountStateAction.h"
#include "EventLog.h"
#include "HandInRoomRules.h"
#include "InventorySlots.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "Log.h"
#include "NewRpgAction.h"
#include "NewRpgBaseAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestDef.h"
#include "QuestExecRules.h"
#include "QuestIndex.h"
#include "QuestItemUse.h"
#include "QuestPlaceGate.h"
#include "RoomCandidates.h"
#include "RpgMemos.h"
#include "StatsWeightCalculator.h"
#include "TestConstraints.h"
#include "TestProbe.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

// WT35h: a complete quest's turn-in. The bot walks to the nearest ender of the quest it has not tried in this run
// (QuestExecRules.h NextEnder) through WalkOn, whose watch tries an ender the walk gains nothing on while another is
// left (StallTries; the last one's walk starts again, the order's give-up clock its bound); near the ender the
// giver search at the top of Execute hands the quest in (TurnInQuest, its packets; the reward choice is its own). An
// ender it is not handed in at within a look (not there, hostile, in another phase) is tried as well, and when none is
// left the order ends no_ender. After mod-playerbots PR #3031 (head 52a77ddc: the turn-in at the ender's spawn) and
// PR #2632 (head d4e5d110: the rotation over enders), without their fallbacks
namespace
{
constexpr float ENDER_ARRIVE_YARDS = 10.0f;             // the walk ends this near the ender's spawn
constexpr uint32 ENDER_LOOK_MS = 60 * IN_MILLISECONDS;  // at the ender this long, the quest not handed in: tried

// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
}

// The ender behind a turn-in place key (the index's Turnin area): its template and 1 for an object, else 0, 0
std::pair<uint32, bool> EnderAt(uint32 questId, Planner::QuestExec::PlaceKey key)
{
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    Planner::QuestRecord const* record = index ? index->Find(questId) : nullptr;
    uint32 const objective = Planner::QuestExec::ObjectiveOf(key);
    uint32 const area = key & 0xFFu;
    if (!record || objective >= record->objectives.size() || area >= record->objectives[objective].areas.size())
        return {0, false};
    Planner::AreaPoint const& at = record->objectives[objective].areas[area];
    return {at.ender, at.enderObject};
}

// The places the run tried, and those the bot's quests keep closed (QuestPlaceGate.h): no walk to an ender in a phase
// the bot is not in, while another of the quest's places is open. All of them closed: only those tried
std::vector<Planner::QuestExec::PlaceKey> TriedOrClosed(Player* bot, NewRpgInfo::DoQuest const& data,
                                                        Planner::QuestIndex const& index)
{
    std::vector<Planner::QuestExec::PlaceKey> left = data.tried;
    Planner::QuestRecord const* const record = index.Find(data.questId);
    if (!record)
        return left;
    bool open = false;
    for (uint32 i = 0; i < record->objectives.size(); ++i)
        for (uint32 a = 0;
             record->objectives[i].kind == Planner::ObjectiveKind::Turnin && a < record->objectives[i].areas.size();
             ++a)
        {
            Planner::AreaPoint const& area = record->objectives[i].areas[a];
            bool const closed = std::any_of(record->enders.begin(), record->enders.end(),
                                            [bot, &area, &index](uint32 at)
                                            {
                                                Planner::QuestPlace const& place = index.places[at];
                                                return place.entry == area.ender && place.mapId == area.mapId &&
                                                       place.x == area.x && place.y == area.y &&
                                                       !Planner::PlaceGate::OpenFor(bot, place);
                                            });
            if (closed)
                left.push_back(Planner::QuestExec::Key(i, a));
            else
                open = true;
        }
    return open ? left : data.tried;
}
}  // namespace

bool NewRpgDoQuestAction::DoCompletedQuest(NewRpgInfo::DoQuest& data)
{
    using Planner::QuestExec::Act;
    uint32 const questId = data.questId;
    if (data.objectiveIdx != -1)
    {
        // Complete: QuestReady once, then the turn-in (objectiveIdx -1 marks it for the rest of the run)
        BroadcastHelper::BroadcastQuestUpdateComplete(botAI, bot, data.quest);
        botAI->RecordQuestCompleted(questId);
        EventLog::Emit(bot, EventLog::EventType::QuestReady, "executor", questId, 0);
        ClearTarget(data);
        data.lastReachPOI = 0;
        data.pos = WorldPosition();
        data.objectiveIdx = -1;
    }

    if (data.pos == WorldPosition())
    {
        std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
        if (!index)
            return false;
        Planner::QuestRecord const* record = index->Find(questId);
        Planner::QuestExec::Step const next =
            record
                ? Planner::QuestExec::NextEnder(*record, bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(),
                                                static_cast<uint8>(bot->GetTeamId()), TriedOrClosed(bot, data, *index))
                : Planner::QuestExec::Step{Act::NoPlace};
        if (next.act != Act::TurnIn)
        {
            // The ender may be one that the bot calls to itself, once a fight is over
            if (bot->IsInCombat())
                return false;
            botAI->rpgMemos.callLookAt = 0;
            if (CallQuestPerson())
                return true;
            if (AwaitsCalled(questId))
                return false;
            // No ender on this map (no_place), or every one tried (no_ender): the hook writes the QuestFail row
            RpgStatus::End(botAI, StatusEnd::Outcome::Abandoned, {.word = Planner::QuestExec::EndWord(next)});
            return true;
        }
        data.place = Planner::QuestExec::KeyOf(next);
        data.pos = WorldPosition(bot->GetMapId(), next.place->x, next.place->y, next.place->z);
    }

    // A fight first (the combat actions fight): no walk and no stall counted. Ticks resume after it more than 5 s
    // apart, so the walk's watch takes the fight as a gap (WalkStalled), not as a walk that gained nothing
    if (bot->IsInCombat())
        return false;
    float const yards = bot->GetDistance(data.pos);
    if (!data.lastReachPOI)
    {
        if (yards > ENDER_ARRIVE_YARDS)
            return WalkOn(data, data.pos, yards, false, data.place, ENDER_ARRIVE_YARDS);
        ResetWalk(data);
        data.lastReachPOI = getMSTime();
        auto const [ender, object] = EnderAt(questId, data.place);
        // The giver search may have passed this ender over from afar, where the bot had no way to it (pathing PA199c)
        auto& skipped = botAI->rpgMemos.skippedQuestGivers;
        bool dropped = false;
        for (auto skip = skipped.begin(); skip != skipped.end();)
            if (skip->first.GetEntry() == ender && skip->first.IsGameObject() == object)
            {
                skip = skipped.erase(skip);
                dropped = true;
            }
            else
                ++skip;
        if (dropped)
            context->GetValue<ObjectGuid>("new rpg quest giver")->Reset();
        Trace(bot, "place_reached", "ender", yards, questId,
              {{"place", static_cast<float>(data.place)},
               {"entry", static_cast<float>(ender)},
               {"object", object ? 1.0f : 0.0f}});
        return true;
    }
    if (GetMSTimeDiffToNow(data.lastReachPOI) < ENDER_LOOK_MS)
        return false;
    Trace(bot, "place_tried", "look", yards, questId,
          {{"place", static_cast<float>(data.place)}, {"tried", static_cast<float>(data.tried.size() + 1)}});
    // Planner PT5: the ender is away (dead or despawned, a respawn pending): no ender tried, no failure; the quest is
    // held out of the picks until the respawn and the status ends by its word (the third time in a row is no_ender)
    if (NewRpgInternal::NoteEnderAway(botAI, questId))
    {
        RpgStatus::End(botAI, StatusEnd::Outcome::TimedOut, {.word = "ender_away"});
        return true;
    }
    data.tried.push_back(data.place);
    LeavePlace(data);
    data.objectiveIdx = -1;  // the turn-in goes on at the next ender
    return true;
}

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

    // WQ1's seam row: the giver search can turn in the executor's quest before the executor saw it complete (WT33b's
    // places bring a bot near the ender), so its Ready row is written here then
    // An order writes its quests' Ready rows itself (NoteOrderCredits, questing WQ19a)
    if (auto const* doing = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
        doing && !doing->order && doing->questId == questID && doing->objectiveIdx != -1)
        EventLog::Emit(bot, EventLog::EventType::QuestReady, "executor", questID, 0);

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
// lose (RoomCandidates.h, StaysAtHandIn) until the reward's items fit, one Inventory destroyed_for_hand_in row each (id
// the item, amount the stack's worth). Nothing goes when the stacks that may go cannot make the room: the order then
// ends `bags`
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
    std::vector<Planner::HandInRoom::Stack> stacks;
    stacks.reserve(carried.stacks.size());
    for (WorldTravel::SpaceCandidate const& candidate : carried.stacks)
        stacks.push_back({candidate.Worth, WorldTravel::StaysAtHandIn(candidate)});

    std::vector<std::size_t> const victims = Planner::HandInRoom::Victims(stacks, slotsShort);
    if (TestProbe::On(botAI->testConstraints))
    {
        std::size_t const kept =
            std::count_if(stacks.begin(), stacks.end(), [](Planner::HandInRoom::Stack const& s) { return s.kept; });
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
                       static_cast<int64>(stacks[at].value));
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
