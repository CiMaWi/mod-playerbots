/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SEARCHTACTICSTRATEGY_H
#define _PLAYERBOT_SEARCHTACTICSTRATEGY_H

#include <string>
#include <vector>

#include "Action.h"
#include "Strategy.h"
#include "Trigger.h"

class PlayerbotAI;

// The Search tactic (positioning VP22a): a few area casts for an enemy player that hid, at a guess made from the bot's
// memory (HiddenSearchRules.h). In both engines, for the hiding may end the fight. Below heals, above the rotation
class TacticSearchStrategy : public Strategy
{
public:
    TacticSearchStrategy(PlayerbotAI* botAI) : Strategy(botAI) {}

    void InitTriggers(std::vector<TriggerNode*>& triggers) override;
    std::string const getName() override { return "tactic search"; }
};

// The search's next cast is due
class SearchHiddenTrigger : public Trigger
{
public:
    SearchHiddenTrigger(PlayerbotAI* botAI) : Trigger(botAI, "search hidden") {}

    bool IsActive() override;
};

class SearchHiddenAction : public Action
{
public:
    SearchHiddenAction(PlayerbotAI* botAI) : Action(botAI, "search hidden") {}

    bool isUseful() override;
    bool Execute(Event event) override;
};

#endif
