/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericMageNonCombatStrategy.h"
#include "AiFactory.h"
#include "Playerbots.h"

class GenericMageNonCombatStrategyActionNodeFactory : public NamedObjectFactory<ActionNode>
{
public:
    GenericMageNonCombatStrategyActionNodeFactory()
    {
        creators["ice armor"] = &ice_armor;
    }

private:
    static ActionNode* ice_armor([[maybe_unused]] PlayerbotAI* botAI)
    {
        return new ActionNode("ice armor",
                              /*P*/ {},
                              /*A*/ { NextAction("frost armor") },
                              /*C*/ {});
    }
};

GenericMageNonCombatStrategy::GenericMageNonCombatStrategy(PlayerbotAI* botAI) : NonCombatStrategy(botAI)
{
    actionNodeFactories.Add(new GenericMageNonCombatStrategyActionNodeFactory());
}

void GenericMageNonCombatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    NonCombatStrategy::InitTriggers(triggers);

    triggers.push_back(new TriggerNode("arcane intellect", { NextAction("arcane intellect", 21.0f) }));
    triggers.push_back(new TriggerNode("no focus magic", { NextAction("focus magic on party", 19.0f) }));
    triggers.push_back(new TriggerNode("gates open soon", {NextAction("ice barrier", 40.0f)}));
    triggers.push_back(new TriggerNode("no mana gem", { NextAction("conjure mana gem", 20.0f) }));
    // A mage outside the food cheat makes its own food and water (PLAN 3.6); the triggers stay quiet under the cheat
    // Conjure Refreshment (L75) goes first under "no food" once known (KC.52); unknown, its row is impossible. The bags
    // count its pie and strudel as food only: under "no drink" it was a wasted cast before Conjure Water (KC.55)
    triggers.push_back(new TriggerNode("no drink", { NextAction("conjure water", 16.0f) }));
    triggers.push_back(
        new TriggerNode("no food", {NextAction("conjure refreshment", 15.5f), NextAction("conjure food", 15.0f)}));
    // Item use WI21d: at the group's rest hold or set-out wait, a refreshment table for the group (ItemUse::PlaceFor)
    triggers.push_back(new TriggerNode("ritual of refreshment", { NextAction("ritual of refreshment", 22.0f) }));
    // It hands a bot member that is short a stack (needs and errands NQ28), before it conjures more
    triggers.push_back(new TriggerNode("give water", { NextAction("give water", 18.0f) }));
    triggers.push_back(new TriggerNode("give food", { NextAction("give food", 17.0f) }));
}

void MageCureStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // The factory gives both engines "cure"; every tab cures in combat by its rows (INTERFACE 15.17)
    if (builtFor == BOT_STATE_COMBAT)
        return;

    triggers.push_back(new TriggerNode("remove curse", { NextAction("remove curse", 41.0f) }));
    triggers.push_back(new TriggerNode("remove curse on party", { NextAction("remove curse on party", 40.0f) }));
}

void MageBuffManaStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // The factory gives both engines the armor strategy; every tab renews it in combat by its rows (INTERFACE 15.17)
    if (builtFor == BOT_STATE_COMBAT)
        return;

    triggers.push_back(new TriggerNode("mage armor", { NextAction("mage armor", 19.0f) }));
}

void MageBuffDpsStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (builtFor == BOT_STATE_COMBAT)
        return;

    triggers.push_back(new TriggerNode("molten armor", { NextAction("molten armor", 19.0f) }));
}

void MageBuffStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("arcane intellect on party", { NextAction("arcane intellect on party", 20.0f) }));
}
