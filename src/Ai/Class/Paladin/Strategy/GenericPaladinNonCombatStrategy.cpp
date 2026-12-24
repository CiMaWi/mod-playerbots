/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GenericPaladinNonCombatStrategy.h"
#include "GenericPaladinStrategyActionNodeFactory.h"
#include "Playerbots.h"

GenericPaladinNonCombatStrategy::GenericPaladinNonCombatStrategy(PlayerbotAI* botAI) : NonCombatStrategy(botAI)
{
    actionNodeFactories.Add(new GenericPaladinStrategyActionNodeFactory());
}

void GenericPaladinNonCombatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    NonCombatStrategy::InitTriggers(triggers);

    triggers.push_back(new TriggerNode("party member dead", { NextAction("redemption", ACTION_CRITICAL_HEAL + 10) }));
    triggers.push_back(new TriggerNode("party member almost full health", { NextAction("flash of light on party", ACTION_MEDIUM_HEAL + 5.0f) }));
    triggers.push_back(new TriggerNode("party member medium health", { NextAction("flash of light on party", ACTION_MEDIUM_HEAL + 6.0f) }));
    triggers.push_back(new TriggerNode("party member low health", { NextAction("holy light on party", ACTION_MEDIUM_HEAL + 7.0f) }));
    triggers.push_back(new TriggerNode("party member critical health", { NextAction("holy light on party", ACTION_MEDIUM_HEAL + 8.0f) }));
    triggers.push_back(new TriggerNode("not sensing undead", { NextAction("sense undead", ACTION_IDLE + 1.0f) }));

    // PvP survival VR15: before a fight against players, on the member they will go for
    triggers.push_back(new TriggerNode("ward without beacon of light",
                                       {NextAction("beacon of light on main tank", ACTION_NORMAL + 2)}));
    triggers.push_back(
        new TriggerNode("ward without sacred shield", {NextAction("sacred shield on main tank", ACTION_NORMAL + 1)}));

    triggers.push_back(new TriggerNode("blessing needed",
        { NextAction("cast blessing", ACTION_NORMAL) }));
}

void PaladinCureStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table cures in combat by its rows (INTERFACE 15.17): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("cleanse cure disease", {NextAction("cleanse disease", ACTION_DISPEL + 2)}));
    triggers.push_back(new TriggerNode("cleanse party member cure disease",
                                       {NextAction("cleanse disease on party", ACTION_DISPEL + 1)}));
    triggers.push_back(new TriggerNode("cleanse cure poison", {NextAction("cleanse poison", ACTION_DISPEL + 2)}));
    triggers.push_back(new TriggerNode("cleanse party member cure poison",
                                       {NextAction("cleanse poison on party", ACTION_DISPEL + 1)}));
    triggers.push_back(new TriggerNode("cleanse cure magic", {NextAction("cleanse magic", ACTION_DISPEL + 2)}));
    triggers.push_back(
        new TriggerNode("cleanse party member cure magic", {NextAction("cleanse magic on party", ACTION_DISPEL + 1)}));
}

void PaladinBuffArmorStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("devotion aura", {NextAction("devotion aura", ACTION_NORMAL)}));
}

void PaladinBuffAoeStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("retribution aura", {NextAction("retribution aura", ACTION_NORMAL)}));
}

void PaladinBuffCastStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("concentration aura", {NextAction("concentration aura", ACTION_NORMAL)}));
}

void PaladinBuffSpeedStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("crusader aura", {NextAction("crusader aura", ACTION_NORMAL)}));
}

void PaladinBuffThreatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("righteous fury", {NextAction("righteous fury", ACTION_HIGH + 8)}));
}

void PaladinShadowResistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(
        new TriggerNode("shadow resistance aura", {NextAction("shadow resistance aura", ACTION_NORMAL)}));
}

void PaladinFrostResistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("frost resistance aura", {NextAction("frost resistance aura", ACTION_NORMAL)}));
}

void PaladinFireResistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // A tab on its table plays these in combat by its rows (INTERFACE 15.17, 15.25): the non-combat engine only
    if (builtFor != BOT_STATE_NON_COMBAT)
        return;

    triggers.push_back(new TriggerNode("fire resistance aura", {NextAction("fire resistance aura", ACTION_NORMAL)}));
}
