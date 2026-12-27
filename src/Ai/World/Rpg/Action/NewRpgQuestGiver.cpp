/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <variant>
#include <vector>

#include "Awareness.h"
#include "BlockedWayTypes.h"
#include "BotTravel.h"
#include "Creature.h"
#include "GiverShutRules.h"
#include "GoToRules.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "NewRpgBaseAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "PerfMonitor.h"
#include "PlannerBotState.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "QuestExecRules.h"
#include "RpgMemos.h"
#include "Steering.h"
#include "TestProbe.h"
#include "Timer.h"

namespace
{
// Whether the bot's order hands a quest in here
bool OrdersEnder(NewRpgInfo const& info, WorldObject const& object)
{
    auto const* const data = std::get_if<NewRpgInfo::DoQuest>(&info.data);
    return data && std::ranges::any_of(
                       data->order.order.expected, [&object](Planner::QuestOrderNeed const& need)
                       { return need.objective == Planner::ORDER_HAND_IN && object.hasInvolvedQuest(need.quest); });
}
}  // namespace

bool NewRpgBaseAction::TakeGiverGiveUp(ObjectGuid guid)
{
    if (!approachWalk || approachWalk->byTrip || approachWalk->object != guid)
        return false;
    std::vector<BlockedWay::Spot> shut;
    Position const end = approachWalk->point;
    if (!Steering::TakeBlocked(botAI, nullptr, &shut, &end))
        return false;
    botAI->GetTravel().NoteBlocked(shut);
    return true;
}

// The giver in reach: the search on the way, the walk to it, and what the trip's own giver may answer
bool NewRpgBaseAction::SearchQuestGiverAndAcceptOrReward()
{
    {
        // Logic cost LH11
        PerfMonitorScope const upkeep(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "giver upkeep")
                                                               : nullptr);
        OrganizeQuestLog();
    }
    ObjectGuid npcOrGo = AI_VALUE(ObjectGuid, "new rpg quest giver");
    // A bot on an order: its pickups' plan is due once no giver in reach offers more (questing WQ31)
    if (NewRpgHelpers::OnOrder(botAI))
        Planner::NotePickup(botAI, false, !npcOrGo.IsEmpty());
    if (!npcOrGo)
        return CallQuestPerson();

    WorldObject* object = ObjectAccessor::GetWorldObject(*bot, npcOrGo);
    if (!object)
        return false;

    // The stand rule owns the walk at the giver (questing-2 QS7b): a trip of the bot's status to this giver ends here
    // as arrived once the bot is by the giver (its last link ends on the giver's own point), and the hand-in waits for
    // the approach's end, so the bot hands in from its stand point by the giver, not from wherever the walk passes its
    // reach. Only the trip's end judges its own giver (pathing-3 PD.3, StatusEnd::TripGoalGiver)
    BotTravel& travel = botAI->GetTravel();
    uint32 const status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    HeldTrip const* const trip = travel.Trip();
    bool const ownGoal = trip && travel.TripHolder() == status && !StatusEnd::TripEndsHolder(status) &&
                         object->GetExactDist(trip->dest) <= INTERACTION_DISTANCE;
    RpgMemos& memo = botAI->rpgMemos;
    StatusEnd::GoalGiver const goal = StatusEnd::TripGoalGiver(
        ownGoal, ::GoTo::ArrivedAtGiver(ownGoal, bot->GetExactDist(object)), StatusEnd::GiverWalk::Unasked);
    // A way that failed here is not searched again at every tick
    if (goal == StatusEnd::GoalGiver::Step || (goal == StatusEnd::GoalGiver::Ask && memo.goalGiverRefused == npcOrGo &&
                                               GetMSTimeDiffToNow(memo.goalGiverRefusedMs) < GOAL_GIVER_ASK_MS))
        return false;

    uint32 const now = getMSTime();
    uint32 const opens = AI_VALUE(LootObjectStack*, "available loot")->Opens();
    if (memo.questGiver != npcOrGo)
    {
        memo.questGiver = npcOrGo;
        memo.questGiverSpentMs = 0;
    }
    else
        memo.questGiverSpentMs = Planner::QuestExec::GiverSpent(memo.questGiverSpentMs, memo.questGiverLastTry, now,
                                                                opens != memo.questGiverLootOpens);
    memo.questGiverLastTry = now;
    memo.questGiverLootOpens = opens;

    // Unreachable, or an offer the interaction never clears: let the status action and grinding resume.
    if (memo.questGiverSpentMs > questGiverGiveUpTime)
    {
        LOG_DEBUG("playerbots", "[New RPG] {} gives up on quest giver {}", bot->GetName(), npcOrGo.ToString());
        if (TestProbe::On(botAI->testConstraints))
            LOG_INFO("playerbots", "[Probe] {} giver {} given up: interacts {} at {:.1f} yd", bot->GetName(),
                     object->GetEntry(), bot->CanInteractWithQuestGiver(object), bot->GetDistance(object));
        Planner::NoteGiverSkipped(botAI, npcOrGo);
        memo.questGiver.Clear();
        return false;
    }

    // Quiet: a giver seen in passing is skipped below, and no way from here does not refuse its place, which the
    // status's own trip may still reach from another side (pathing PA199c)
    bool const gaveUp = TakeGiverGiveUp(npcOrGo);
    ::GoTo::Answer const approach = [&]
    {
        if (gaveUp)
            return ::GoTo::Answer::Failed;
        PerfMonitorScope const approachRow(
            PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "giver approach") : nullptr);
        return Approach(npcOrGo, INTERACTION_DISTANCE, false, true);
    }();
    if (goal == StatusEnd::GoalGiver::Ask)
    {
        StatusEnd::GiverWalk const walk = approach == ::GoTo::Answer::Failed ? StatusEnd::GiverWalk::Failed
                                          : approach == ::GoTo::Answer::Going && GiverApproachByTrip()
                                              ? StatusEnd::GiverWalk::ByTrip
                                              : StatusEnd::GiverWalk::Feet;
        if (StatusEnd::TripGoalGiver(true, true, walk) == StatusEnd::GoalGiver::Step)
        {
            // No skip: the trip goes on to its end, and the holder asks again from there
            DropApproach();
            memo.questGiver.Clear();
            memo.goalGiverRefused = npcOrGo;
            memo.goalGiverRefusedMs = getMSTime();
            return false;
        }
        RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Arrived);
    }
    if (approach == ::GoTo::Answer::Going)
        return true;
    if (bot->CanInteractWithQuestGiver(object))
    {
        InteractWithNpcOrGameObjectForQuest(npcOrGo);
        ForceToWait(5000);
        return true;
    }
    if (approach != ::GoTo::Answer::Failed)
        return true;
    // Someone the bot called is still in the air: the bot stays and looks again
    if (!gaveUp && AwaitsCalled() && object->IsCreature() && !object->ToCreature()->GetSpawnId())
        return true;
    // Its stand point is not carried, or a creature shuts the way: skipped as a giver given up on
    StatusEnd::GiverShut const shut =
        StatusEnd::GiverShutOf(gaveUp, OrdersEnder(botAI->rpgInfo, *object), travel.Trip() != nullptr);
    if (shut != StatusEnd::GiverShut::No)
        DropApproach();
    if (shut == StatusEnd::GiverShut::Skip)
        Awareness::RaiseWalkDanger(botAI);
    enderShut = shut == StatusEnd::GiverShut::EndsOrder;
    Planner::NoteGiverSkipped(botAI, npcOrGo);
    memo.questGiver.Clear();
    return false;
}
