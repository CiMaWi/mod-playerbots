/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericDKNonCombatStrategy.h"

GenericDKNonCombatStrategy::GenericDKNonCombatStrategy(PlayerbotAI* botAI) : NonCombatStrategy(botAI)
{
    // No custom ActionNodeFactory needed
}

void GenericDKNonCombatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    NonCombatStrategy::InitTriggers(triggers);

    triggers.push_back(
        new TriggerNode("horn of winter", { NextAction("horn of winter", 21.0f) }));
    triggers.push_back(
        new TriggerNode("bone shield", { NextAction("bone shield", 21.0f) }));
    // the ghoul and the presence before the next fight, not in it (KC20d-2)
    triggers.push_back(new TriggerNode("ghoul missing", {NextAction("raise dead", 60.0f)}));
    triggers.push_back(
        new TriggerNode("new pet", {NextAction("set pet stance", 60.0f), NextAction("toggle pet spell", 60.0f)}));
    triggers.push_back(new TriggerNode("presence at rest", {NextAction("presence at rest", 22.0f)}));
}
