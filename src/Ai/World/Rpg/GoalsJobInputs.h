/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALSJOBINPUTS_H
#define _PLAYERBOT_GOALSJOBINPUTS_H

#include <cstdint>
#include <vector>

#include "GoalInterface.h"
#include "PlannerPoolTypes.h"
#include "SkillPathTypes.h"
#include "UpkeepNeedRules.h"

namespace Planner
{
// Questing-3 QT24: what a goals job is given (PlannerService.h GoalsInputsOf), for the job (SubmitGoals) and for the
// planner's print (`playerbots planner goals <bot>`), which runs the job's compute on these inputs
struct GoalsInputs
{
    Snapshot snapshot;                // with the current goal; no hearthstone while a test keeps the hearth off
    std::vector<std::uint32_t> keep;  // the plan's kept quests, protected
    GoalApply::SeenQuests seen;       // the log's quests with their first sighting, as of now: SubmitGoals keeps it
    std::vector<QuestProgress> progress;
    Goals::Situation situation;  // with the cells a dry order closed to the bot
    UpkeepNeeds::NeedRates rates;
    SkillPath::PathInputs pathInputs;
};
}  // namespace Planner

#endif
