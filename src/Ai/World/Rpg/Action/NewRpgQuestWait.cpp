/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Awareness AW54d (AW.42 (b), DP.23): the quest executor's hold off, awareness's body behind questing's seam (one
// declaration in NewRpgAction.h, one call in DoOrder after the look and before the step to the aim). It reads three of
// questing's stamps: run.arrivedAt, run.lastLeft (QuestFieldExec::NoteJudged on a Left judgement) and data.lastScan
// (set before LookOrder); a change to any of them is a change to this seam

#include "Awareness.h"
#include "AwarenessRules.h"
#include "NewRpgAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgStatusEnd.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Position.h"
#include "QuestFieldExec.h"
#include "QuestOrderTypes.h"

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
