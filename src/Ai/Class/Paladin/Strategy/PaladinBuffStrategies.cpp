/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PaladinBuffStrategies.h"

#include "AiFactory.h"
#include "Playerbots.h"

namespace
{
// The auras and Righteous Fury are rows of the paladin tables in combat (INTERFACE 15.17, 15.25): a tab on its table
// keeps these strategies' nodes for the non-combat engine only
bool TableHoldsCombatNodes(PlayerbotAI* botAI, BotState builtFor)
{
    if (builtFor != BOT_STATE_COMBAT)
        return false;

    uint8 const tab = AiFactory::GetPlayerSpecTab(botAI->GetBot());
    return tab == PALADIN_TAB_RETRIBUTION || tab == PALADIN_TAB_PROTECTION || tab == PALADIN_TAB_HOLY;
}
}  // namespace

void PaladinBuffManaStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bwisdom" signals a forced Wisdom assignment
}

void PaladinBuffHealthStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bsanc" signals a forced Sanctuary assignment
}

void PaladinBuffDpsStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bmight" signals a forced Might assignment
}

void PaladinShadowResistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(
        new TriggerNode("shadow resistance aura",
                        { NextAction("shadow resistance aura", ACTION_NORMAL) }));
}

void PaladinFrostResistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(
        new TriggerNode("frost resistance aura",
                        { NextAction("frost resistance aura", ACTION_NORMAL) }));
}

void PaladinFireResistanceStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(new TriggerNode(
        "fire resistance aura", { NextAction("fire resistance aura", ACTION_NORMAL) }));
}

void PaladinBuffArmorStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(new TriggerNode("devotion aura",
                                       { NextAction("devotion aura", ACTION_NORMAL) }));
}

void PaladinBuffAoeStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(new TriggerNode(
        "retribution aura", { NextAction("retribution aura", ACTION_NORMAL) }));
}

void PaladinBuffCastStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(new TriggerNode(
        "concentration aura", { NextAction("concentration aura", ACTION_NORMAL) }));
}

void PaladinBuffSpeedStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(new TriggerNode(
        "crusader aura", { NextAction("crusader aura", ACTION_NORMAL) }));
}

void PaladinBuffThreatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    if (TableHoldsCombatNodes(botAI, builtFor))
        return;

    triggers.push_back(new TriggerNode(
        "righteous fury", { NextAction("righteous fury", ACTION_HIGH + 8) }));
}

void PaladinBuffStatsStrategy::InitTriggers(std::vector<TriggerNode*>& /*triggers*/)
{
    // Intentionally empty: enabling "bkings" signals a forced Kings assignment
}
