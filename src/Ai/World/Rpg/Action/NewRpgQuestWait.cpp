/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Awareness AW54d (AW.42 (b), DP.23): the quest executor's hold off, awareness's body behind questing's seam (one
// declaration in NewRpgAction.h, one call in DoOrder after the look and before the step to the aim). It reads three of
// questing's stamps: run.arrivedAt, run.lastLeft (QuestFieldExec::NoteJudged on a Left judgement) and data.lastScan
// (set before LookOrder); a change to any of them is a change to this seam

#include <string_view>

#include "Awareness.h"
#include "AwarenessRules.h"
#include "BotTravel.h"
#include "NewRpgAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "Object.h"
#include "ObjectGuid.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Position.h"
#include "QuestFieldExec.h"
#include "QuestOrderTypes.h"
#include "UnitDefines.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

namespace
{
// A quest_exec decision row (world-log.md): ref is the quest
void Trace(Player* bot, std::string_view choice, std::string_view reason, float value, uint32 questId,
           WorldLogFormat::Alternatives const& alternatives = {})
{
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::QuestExec, choice, reason, value, alternatives, questId);
    // A transition of the executor: its next step in the same check when this one took no time (questing WQ55)
    if (PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot))
        botAI->ChainOn();
}
}  // namespace

// An arrived order whose latest look left a creature and holds none waits at awareness's clear point on the grind's
// wait clock (Awareness::HoldOff; the wait is this order's, the grind never walks to it): it walks there and looks on
// every QUEST_SCAN_MS, the first takeable one held ends the wait (PickTarget's take); `crowded` is awareness's
// `wait_out` danger raised for this order (AS.37, HoldOff), on which the order ends `danger` with DoOrder's end lines.
// False: nothing was left, the order goes on to its aim or sits out at its point as before
bool NewRpgDoQuestAction::WaitAside(NewRpgInfo::DoQuest& data)
{
    Planner::QuestOrderRun const& run = *data.order;
    bool const left = AwarenessRules::LeftInLatestLook(run.arrivedAt, run.lastLeft, data.lastScan);
    Position point;
    switch (Awareness::HoldOff(botAI, left, data.lastScan, run.startedAt, point))
    {
        case AwarenessRules::HoldAct::Wait:
            NewRpgHelpers::StandFromOrderWait(botAI, "wait");
            if (data.walkDest != WorldPosition())
                ResetWalk(data);
            if (bot->GetExactDist2d(point.GetPositionX(), point.GetPositionY()) > AwarenessRules::WAIT_ARRIVED_YARDS)
                MoveTo(bot->GetMapId(), point.GetPositionX(), point.GetPositionY(), point.GetPositionZ());
            return true;
        case AwarenessRules::HoldAct::Crowded:
        {
            Planner::QuestOrderEnd const end = Planner::QuestOrderEnd::Danger;
            Awareness::SpendOrderDanger(botAI);
            NewRpgHelpers::StandFromOrderWait(botAI, Planner::QuestOrderEndName(end));
            ClearTarget(data);
            RpgStatus::End(botAI, Planner::QuestFieldExec::OutcomeOf(end), {.word = Planner::QuestOrderEndName(end)});
            return true;
        }
        default:
            return false;
    }
}

// Planner-3 PV4: a walk to a target that gains nothing, once per walk: which branch of Approach answers for it, and
// whether that branch is this target's (`same`) and the status's own trip (`held`; `end_yd` bot to its end, `tgt_yd`
// its end to the target, -1 none)
void NewRpgDoQuestAction::TraceGoing(NewRpgInfo::DoQuest& data, bool there, float yards, uint32 entry)
{
    ApproachView const walk = ApproachState();
    BotTravel& travel = botAI->GetTravel();
    HeldTrip const* const trip = travel.Trip();
    bool const held = trip && travel.TripHolder() == static_cast<uint32>(botAI->rpgInfo.GetStatus());
    WorldObject const* const object = botAI->GetWorldObject(data.held.targetGuid);
    char const* branch = "local";
    if (there)
        branch = "there";
    else if (bot->IsInFlight() || bot->GetTransport() || bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT))
        branch = "ride";
    else if (!walk.awaited.IsEmpty())
        branch = "await";
    else if (walk.byTrip)
        branch = "trip";
    bool const same = (walk.awaited.IsEmpty() ? walk.object : walk.awaited) == data.held.targetGuid;
    Trace(bot, "going", branch, yards, data.questId,
          {{"same", same ? 1.0f : 0.0f},
           {"held", held ? 1.0f : 0.0f},
           {"end_yd", held ? bot->GetExactDist(trip->dest) : -1.0f},
           {"tgt_yd", held && object ? trip->dest.GetExactDist2d(object) : -1.0f},
           {"entry", static_cast<float>(entry)}});
}

void NewRpgDoQuestAction::LeavePlace(NewRpgInfo::DoQuest& data)
{
    ClearTarget(data);
    data.lastReachPOI = 0;
    data.pos = WorldPosition();
    data.objectiveIdx = 0;
}
