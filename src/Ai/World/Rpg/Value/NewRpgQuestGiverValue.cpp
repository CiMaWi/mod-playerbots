/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgQuestGiverValue.h"

#include "NewRpgHelpers.h"
#include "PlayerbotAI.h"
#include "TestProbe.h"

ObjectGuid NewRpgQuestGiverValue::Calculate()
{
    // Planner PN45 (diagnosis): a test bot's cost of the search (the value's own PerfMonitor row times it already)
    TestProbe::SectionTimer const findCost(botAI, botAI->testConstraints, TestProbe::Section::Find, nullptr);
    return NewRpgHelpers::FindQuestGiver(botAI, NewRpgHelpers::QUEST_GIVER_SEARCH_DISTANCE);
}
