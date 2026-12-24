/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERPCH_H
#define _PLAYERBOT_PLANNERPCH_H

// The precompiled header of the sources that mod-playerbots.cmake names: those of the planner and the dear ones round
// it. Their rule headers hold whole functions, which each of them compiled again (20 s a file, 4 s with this).
// Only headers that a quarter of these sources reach anyway: an edit of any header below recompiles all of them.
#include "ModulesPCH.h"

#include "EventLog.h"
#include "FollowRules.h"
#include "GroundRules.h"
#include "HeldTrip.h"
#include "ItemUseTypes.h"
#include "MovementActions.h"
#include "NewRpgStrategy.h"
#include "PlannerIndexViews.h"
#include "PlannerService.h"
#include "SkillPathRules.h"
#include "TestConstraints.h"
#include "WorldLog.h"
#include "WorldThread.h"

#endif
