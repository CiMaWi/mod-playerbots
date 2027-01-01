/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LootNonCombatStrategy.h"
#include "Playerbots.h"

void LootNonCombatStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(new TriggerNode("loot available", { NextAction("loot", 6.0f) }));
    triggers.push_back(
        new TriggerNode("far from loot target", { NextAction("move to loot", 7.0f) }));
    triggers.push_back(new TriggerNode("can loot", { NextAction("open loot", 8.0f) }));
    // The scans come before the walk to the loot, which keeps the turn while it runs (planner PX4): a target on the way
    // is judged again (GatherPassBy::Settle) and an entry kept. A scan that adds nothing leaves the turn to the walk
    triggers.push_back(new TriggerNode("loot scan", {NextAction("add all loot", 7.5f)}));
    // A chest a bot at work sees and can open is a target at once (QT41): once a second, no chance
    triggers.push_back(new TriggerNode("timer", {NextAction("add chest loot", 7.5f)}));
    // Logic cost LI27g: a thing that came into sight and woke the bot is scanned for in that check
    triggers.push_back(
        new TriggerNode("wanted in sight", {NextAction("add all loot", 7.5f), NextAction("add chest loot", 7.5f)}));
}

void GatherStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    // Before the walk to the loot, as the scans above (planner PX4)
    triggers.push_back(new TriggerNode("timer", {NextAction("add gathering loot", 7.5f)}));
    triggers.push_back(new TriggerNode("wanted in sight", {NextAction("add gathering loot", 7.5f)}));
}

void RevealStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
    triggers.push_back(
        new TriggerNode("often", { NextAction("reveal gathering item", 50.0f) }));
}

void UseBobberStrategy::InitTriggers(std::vector<TriggerNode*>& triggers)
{
     triggers.push_back(
        new TriggerNode("can use fishing bobber", { NextAction("use fishing bobber", 20.0f) }));
    triggers.push_back(
        new TriggerNode("random", { NextAction("remove bobber strategy", 20.0f) }));
}
