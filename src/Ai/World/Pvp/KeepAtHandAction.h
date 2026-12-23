/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_KEEPATHANDACTION_H
#define _PLAYERBOT_KEEPATHANDACTION_H

#include "Action.h"
#include "HinderRules.h"
#include "Trigger.h"

class PlayerbotAI;

// Open-world fights VW14: a bot that fights at hand has a player who fights from a distance as its target, and has a
// ready tool that brings the two together or slows him (HinderRules::Closer). O(1), nothing without a player as target
class EnemyKeepsAwayTrigger : public Trigger
{
public:
    EnemyKeepsAwayTrigger(PlayerbotAI* botAI) : Trigger(botAI, "enemy keeps away") {}

    bool IsActive() override;
};

// The answer: out of its reach the bot jumps to him or pulls him, near him it slows him, once per slow
class KeepAtHandAction : public Action
{
public:
    KeepAtHandAction(PlayerbotAI* botAI) : Action(botAI, "keep at hand") {}

    bool Execute(Event event) override;
};

#endif
