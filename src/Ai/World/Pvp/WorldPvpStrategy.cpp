/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WorldPvpStrategy.h"

#include "AiObjectContext.h"
#include "FleeAttackersAction.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "TestConstraints.h"
#include "WorldPvp.h"

void WorldPvpStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("world pvp retreat", {NextAction("flee attackers", ACTION_EMERGENCY + 1.0f)}));
    // Open-world fights VW13: below the defensives that save a life now, above everything else
    triggers.push_back(new TriggerNode("attacker at hand", {NextAction("hold off", ACTION_EMERGENCY + 0.5f)}));
}

bool WorldPvpRetreatTrigger::IsActive()
{
    if (!flight)
        flight = &context->GetValue<FleeRules::Flight&>("flee flight")->Get();
    bool const wants =
        botAI->GetBot()->IsAlive() && (TestConstraints::Flees(botAI->testConstraints) || WorldPvp::LeavesFlee(botAI));
    return FleeAttackersAction::Due(botAI, *flight, wants);
}
