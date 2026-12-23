/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericWarriorNonCombatStrategy.h"

#include "Playerbots.h"

GenericWarriorNonCombatStrategy::GenericWarriorNonCombatStrategy(PlayerbotAI* botAI) : NonCombatStrategy(botAI) {}

void GenericWarriorNonCombatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    NonCombatStrategy::InitTriggers(triggers);

    triggers.push_back(new TriggerNode("vigilance", {NextAction("vigilance", 10.0f)}));
    // above the target pick ("dps assist", 50): the stance stands before the approach starts (KC.247)
    triggers.push_back(new TriggerNode("charge stance", {NextAction("battle stance", 60.0f)}));
    triggers.push_back(new TriggerNode("fear sleep sap", {NextAction("berserker rage", ACTION_EMERGENCY + 1)}));
}
