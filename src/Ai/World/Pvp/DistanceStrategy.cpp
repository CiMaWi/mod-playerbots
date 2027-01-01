/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DistanceStrategy.h"

void DistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("attacker at hand", {NextAction("hold off", ACTION_EMERGENCY + 0.5f)}));
    // pvp-2 VZ5: below every heal row (30 to 35), so that it costs no heal, and above the rotation
    triggers.push_back(
        new TriggerNode("attacker unslowed", {NextAction("hold off slow", ACTION_CRITICAL_HEAL - 0.5f)}));
    triggers.push_back(new TriggerNode("enemy keeps away", {NextAction("keep at hand", ACTION_INTERRUPT - 0.5f)}));
}
