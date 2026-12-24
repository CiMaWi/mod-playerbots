/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericHunterNonCombatStrategy.h"

#include "Playerbots.h"

class BuffHunterStrategyActionNodeFactory : public NamedObjectFactory<ActionNode>
{
public:
    BuffHunterStrategyActionNodeFactory()
    {
        creators["aspect of the dragonhawk"] = &aspect_of_the_dragonhawk;
        creators["aspect of the hawk"] = &aspect_of_the_hawk;
        creators["aspect of the pack"] = &aspect_of_the_pack;
    }

private:
    static ActionNode* aspect_of_the_dragonhawk([[maybe_unused]] PlayerbotAI* botAI)
    {
        return new ActionNode("aspect of the dragonhawk",
                              /*P*/ {},
                              /*A*/ {NextAction("aspect of the hawk")},
                              /*C*/ {});
    }
    static ActionNode* aspect_of_the_hawk([[maybe_unused]] PlayerbotAI* botAI)
    {
        return new ActionNode("aspect of the hawk",
                              /*P*/ {},
                              /*A*/ {NextAction("aspect of the monkey")},
                              /*C*/ {});
    }
    static ActionNode* aspect_of_the_pack([[maybe_unused]] PlayerbotAI* botAI)
    {
        return new ActionNode("aspect of the pack",
                              /*P*/ {},
                              /*A*/ {NextAction("aspect of the cheetah")},
                              /*C*/ {});
    }
};

GenericHunterNonCombatStrategy::GenericHunterNonCombatStrategy(PlayerbotAI* botAI) : NonCombatStrategy(botAI)
{
    // No custom ActionNodeFactory needed
}

void GenericHunterNonCombatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    NonCombatStrategy::InitTriggers(triggers);

    triggers.push_back(new TriggerNode("trueshot aura", {NextAction("trueshot aura", 2.0f)}));
    triggers.push_back(new TriggerNode("low ammo", {NextAction("say::low ammo", ACTION_NORMAL)}));
    triggers.push_back(new TriggerNode("no track", {NextAction("track humanoids", ACTION_NORMAL)}));
    triggers.push_back(new TriggerNode("no ammo", {NextAction("equip upgrades packet action", ACTION_HIGH + 1)}));
}

void HunterPetStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("no pet", {NextAction("call pet", 60.0f)}));
    triggers.push_back(new TriggerNode("has pet", {NextAction("toggle pet spell", 60.0f)}));
    triggers.push_back(
        new TriggerNode("new pet", {NextAction("set pet stance", 60.0f), NextAction("toggle pet spell", 60.0f)}));
    triggers.push_back(new TriggerNode("pet not happy", {NextAction("feed pet", 60.0f)}));
    triggers.push_back(new TriggerNode("hunters pet medium health", {NextAction("mend pet", 60.0f)}));
    triggers.push_back(new TriggerNode("hunters pet dead", {NextAction("revive pet", 60.0f)}));
}

HunterBuffDpsStrategy::HunterBuffDpsStrategy(PlayerbotAI* botAI) : Strategy(botAI)
{
    actionNodeFactories.Add(new BuffHunterStrategyActionNodeFactory());
}

void HunterBuffDpsStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(
        new TriggerNode("aspect of the dragonhawk", {NextAction("aspect of the dragonhawk", ACTION_HIGH)}));
}

void HunterNatureResistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("aspect of the wild", {NextAction("aspect of the wild", ACTION_HIGH)}));
}

HunterBuffSpeedStrategy::HunterBuffSpeedStrategy(PlayerbotAI* botAI) : Strategy(botAI)
{
    actionNodeFactories.Add(new BuffHunterStrategyActionNodeFactory());
}

void HunterBuffSpeedStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("aspect of the pack", {NextAction("aspect of the pack", ACTION_HIGH)}));
}
