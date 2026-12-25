/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <memory>
#include <optional>
#include <string_view>
#include <vector>

#include "Creature.h"
#include "GameObject.h"
#include "Item.h"
#include "ItemUse.h"
#include "ItemUseIndex.h"
#include "Log.h"
#include "NewRpgAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInternal.h"
#include "ObjectDefines.h"
#include "ObjectMgr.h"
#include "ObjectUse.h"
#include "Opcodes.h"
#include "PlannerIndexViews.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestCallRules.h"
#include "QuestDef.h"
#include "QuestIndex.h"
#include "QuestLogWalk.h"
#include "QuestPlaceGate.h"
#include "QuestUseExecRules.h"
#include "RpgMemos.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"
#include "WorldPacket.h"
#include "WorldSession.h"

// Questing-coverage (`ender_by_script`, `giver_by_script`): the person who takes or gives a quest stands nowhere until
// an item from the bags or an object calls it. The bot calls it, waits a few seconds, and the giver search finds it as
// any other giver. The calls come from the quest index (Planner::GatherCalls). An ender that lies dead at its spawn is
// called alike: the bot walks up and uses the item that revives it (QuestCall::revives)
namespace
{
constexpr uint32 CALL_LOOK_MS = 3 * IN_MILLISECONDS;  // between two looks for someone to call
constexpr uint32 CALL_WAIT_MS = 8 * IN_MILLISECONDS;  // the stand after a call, for the person to come
constexpr float CALL_OBJECT_YARDS = 40.0f;            // an object this near is walked to and clicked
constexpr float CALL_PERSON_YARDS = 50.0f;            // a person this near is not called again

// Whether the object itself takes or gives the quest; one that only calls the person does not
bool ServesItself(uint32 object, uint32 questId, bool ender)
{
    QuestRelationBounds const quests =
        ender ? sObjectMgr->GetGOQuestInvolvedRelationBounds(object) : sObjectMgr->GetGOQuestRelationBounds(object);
    for (auto row = quests.first; row != quests.second; ++row)
        if (row->second == questId)
            return true;
    return false;
}

// Whether the bot would hand the quest in, or take it, if the person stood there: the giver search's own tests
class Wants
{
public:
    explicit Wants(PlayerbotAI* botAI) : _botAI(botAI), _bot(botAI->GetBot())
    {
        if (NewRpgHelpers::KeepsLogRule(botAI))
            _take.emplace(_bot);
    }

    bool operator()(uint32 questId, bool ender)
    {
        Quest const* const quest = sObjectMgr->GetQuestTemplate(questId);
        if (!quest)
            return false;
        QuestStatus const status = _bot->GetQuestStatus(questId);
        if (ender)
            return status == QUEST_STATUS_COMPLETE &&
                   NewRpgHelpers::HandInRewardable(_bot, quest, NewRpgHelpers::AskedChoice(_bot, quest),
                                                   _botAI->testConstraints);
        if (status != QUEST_STATUS_NONE || !TestConstraints::GiverSought(false, true, _botAI->testConstraints))
            return false;
        return _take ? _take->Allows(quest) && _bot->CanAddQuest(quest, false)
                     : NewRpgHelpers::FreeBotTakes(_bot, quest);
    }

private:
    PlayerbotAI* _botAI;
    Player* _bot;
    std::optional<NewRpgHelpers::LogAccept> _take;
};

// The first option of the object's own talk, once the click has opened one; the click may be a cast that takes a while
bool PickOption(Player* bot, ObjectGuid const& object)
{
    GossipMenu const& menu = bot->PlayerTalkClass->GetGossipMenu();
    if (menu.Empty() || menu.GetSenderGUID() != object)
        return false;
    WorldPacket packet(CMSG_GOSSIP_SELECT_OPTION, 8 + 4 + 4);
    packet << object << menu.GetMenuId() << menu.GetMenuItems().begin()->first;
    bot->GetSession()->HandleGossipSelectOptionOpcode(packet);
    return true;
}

// The use of the call's item: on the dead ender when its spell takes a target, else at the bot; the spell then finds
// the ender by itself
ItemUse::Request RequestFor(Player* bot, Item* item, Creature* lying)
{
    if (lying)
        for (ItemUse::Record const& record : ItemUseIndex::Get().OfItem(item->GetEntry()))
            if (Planner::QuestExec::AimOf(record.shape) == Planner::QuestExec::UseAim::Unit)
                return ItemUse::OnUnit(item, lying, ItemUse::Caller::Quest);
    return NewRpgInternal::RequestAtSelf(bot, item);
}
}  // namespace

bool NewRpgBaseAction::AwaitsCalled(uint32 questId) const
{
    return Planner::QuestCalls::Awaits(botAI->rpgMemos.calls, questId, getMSTime());
}

bool NewRpgBaseAction::CallQuestPerson()
{
    RpgMemos& memo = botAI->rpgMemos;
    if (bot->IsInCombat() || bot->IsInFlight() || !bot->IsAlive())
        return false;
    if (memo.calledAt && GetMSTimeDiffToNow(memo.calledAt) < CALL_WAIT_MS)
    {
        if (!memo.calledAtObject.IsEmpty() && PickOption(bot, memo.calledAtObject))
        {
            memo.calledAtObject.Clear();
            memo.calledAt = getMSTime();  // the person comes from now on
        }
        else if (ItemUse::Pending(bot))
            memo.calledAt = getMSTime();  // and not before the item's cast is over
        return true;
    }
    if (memo.callLookAt && GetMSTimeDiffToNow(memo.callLookAt) < CALL_LOOK_MS)
        return false;
    memo.callLookAt = getMSTime();
    std::shared_ptr<Planner::QuestIndex const> const index = Planner::Quests();
    if (!index)
        return false;

    Wants wants(botAI);
    auto const due = [&memo](uint32 questId) { return Planner::QuestCalls::Due(memo.calls, questId, getMSTime()); };
    auto const note = [this, &memo](uint32 questId, std::string_view how, uint32 via, bool ender)
    {
        memo.calledAt = getMSTime();
        Planner::QuestCalls::Note(memo.calls, questId, memo.calledAt, false);
        memo.calledAtObject.Clear();
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, "call", how, 0.0f,
                           {{"entry", static_cast<float>(via)}, {"ender", ender ? 1.0f : 0.0f}}, questId);
    };

    for (Planner::QuestCall const& call : index->calls)
    {
        // A cast at a dead ender that was broken off spent nothing: no wait before the next
        bool const again = call.revives && ItemUse::LastInterrupted(bot, call.item);
        if (!bot->HasItemCount(call.item) || !(again || due(call.quest)) || !wants(call.quest, call.ender))
            continue;
        Creature* lying = nullptr;
        if (call.revives)
        {
            lying = bot->FindNearestCreature(call.person, NewRpgHelpers::QUEST_GIVER_SEARCH_DISTANCE);
            if (!lying || lying->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER))
                continue;
            if (!ItemUse::Pending(bot) &&
                Approach(lying->GetGUID(), INTERACTION_DISTANCE, false, true) == ::GoTo::Answer::Going)
            {
                memo.callLookAt = 0;  // the walk goes on at the next tick
                return true;
            }
            if (!lying->IsWithinDistInMap(bot, INTERACTION_DISTANCE))
                continue;
        }
        else if (call.isObject ? bot->FindNearestGameObject(call.person, CALL_PERSON_YARDS, true) != nullptr
                               : bot->FindNearestCreature(call.person, CALL_PERSON_YARDS) != nullptr)
            continue;
        if (ItemUse::Pending(bot))
            return true;
        Item* const item = bot->GetItemByEntry(call.item);
        if (!item)
            continue;
        if (bot->isMoving() && !Steering::Refuses(botAI))
            bot->StopMoving();
        if (bot->IsMounted())
            bot->RemoveAurasByType(SPELL_AURA_MOUNTED);
        ItemUse::UseResult const result = ItemUse::Use(bot, RequestFor(bot, item, lying));
        if (result.outcome != ItemUse::Outcome::Used && result.outcome != ItemUse::Outcome::Pending)
        {
            LOG_DEBUG("playerbots", "[New RPG] {} quest {}: call item {} refused, cause {}", bot->GetName(), call.quest,
                      call.item, ItemUse::CauseWord(result.cause));
            // Asked again as after a call, but with no wait for a person; at a dead ender at the next look, where what
            // refused it passes by itself
            bool const refused = Planner::QuestExec::RefusalOf(result.cause) == Planner::QuestExec::Refusal::GiveUp;
            bool const passes = result.cause != ItemUse::Cause::Engine && result.cause != ItemUse::Cause::Handler;
            if (lying && !refused && passes)
                Planner::QuestCalls::Forget(memo.calls, call.quest);
            else
                Planner::QuestCalls::Note(memo.calls, call.quest, getMSTime(), refused);
            continue;
        }
        note(call.quest, call.revives ? "revive" : "item", call.item, call.ender);
        return true;
    }

    // An object near the bot that calls the ender of a ready quest, else one that calls a giver
    struct Spot
    {
        uint32 object;
        uint32 quest;
        bool ender;
    };
    std::vector<Spot> spots;
    uint8 const team = static_cast<uint8>(bot->GetTeamId());
    auto const look = [&](uint32 at, uint32 questId, bool ender)
    {
        Planner::QuestPlace const& place = index->places[at];
        if (place.isObject && place.mapId == bot->GetMapId() && Planner::EnderUsable(place, team) &&
            bot->GetExactDist(place.x, place.y, place.z) <= CALL_OBJECT_YARDS &&
            !ServesItself(place.entry, questId, ender) && due(questId) && wants(questId, ender))
            spots.push_back({place.entry, questId, ender});
    };
    ForEachLogQuest(bot,
                    [&](uint16 /*slot*/, uint32 questId)
                    {
                        if (Planner::QuestRecord const* const record = index->Find(questId))
                            for (uint32 const at : record->enders)
                                look(at, questId, true);
                    });
    for (uint32 const at :
         index->GiversNear(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), CALL_OBJECT_YARDS))
        if (index->places[at].isObject)
            for (uint32 const questId : index->QuestsGivenAt(at))
                look(at, questId, false);
    for (Spot const& spot : spots)
    {
        GameObject* const object = bot->FindNearestGameObject(spot.object, CALL_OBJECT_YARDS, true);
        if (!object)
            continue;
        ::GoTo::Answer const approach = Approach(object->GetGUID(), INTERACTION_DISTANCE, false, true);
        if (approach == ::GoTo::Answer::Going)
        {
            memo.callLookAt = 0;  // the walk goes on at the next tick
            return true;
        }
        if (!object->IsWithinDistInMap(bot, INTERACTION_DISTANCE))
            continue;
        // Its lock may want an opening spell, as a client casts it
        ObjectUse::State const used = ObjectUse::Use(bot, object, ItemUse::Caller::Quest).state;
        if (used == ObjectUse::State::Locked || used == ObjectUse::State::Refused)
        {
            Planner::QuestCalls::Note(memo.calls, spot.quest, getMSTime(), used == ObjectUse::State::Locked);
            continue;
        }
        note(spot.quest, "object", spot.object, spot.ender);
        if (!PickOption(bot, object->GetGUID()))
            memo.calledAtObject = object->GetGUID();
        return true;
    }
    return false;
}
