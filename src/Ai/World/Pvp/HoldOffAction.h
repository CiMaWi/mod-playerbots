/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HOLDOFFACTION_H
#define _PLAYERBOT_HOLDOFFACTION_H

#include "Action.h"
#include "Trigger.h"

class PlayerbotAI;

// Open-world fights VW13: an enemy player who fights at hand is on a bot that fights from a distance, and it is
// HinderRules::AGAIN_MS since the bot last held one off. Costs the players in combat with the bot, none for most bots
class AttackerAtHandTrigger : public Trigger
{
public:
    AttackerAtHandTrigger(PlayerbotAI* botAI) : Trigger(botAI, "attacker at hand") {}

    bool IsActive() override;
};

// The answer: one tool that stops, sends away or slows him (HinderRules.h), before any damage. The fight's own rows do
// the rest: the step away from him, the shield, the damage. Who shoots may step away at once; a bot without a ready
// tool fights on at once
class HoldOffAction : public Action
{
public:
    HoldOffAction(PlayerbotAI* botAI) : Action(botAI, "hold off") {}

    bool Execute(Event event) override;
};

// pvp-2 VZ5, VZ6: in an arena beside a healer, an enemy player who fights at hand is on a ranged bot, or on the healer
// or a ranged mate of a damage dealer (HinderRules::SlowRank), with no slow on him, or one about to end, while nothing
// urgent waits (HinderRules::SlowDue). Tune.h, hold.off and slow.mate
class AttackerUnslowedTrigger : public Trigger
{
public:
    AttackerUnslowedTrigger(PlayerbotAI* botAI) : Trigger(botAI, "attacker unslowed") {}

    bool IsActive() override;
};

// A slow or a root at him, nothing else (no fear, stun, daze or knock back: those are the control choice's)
class HoldOffSlowAction : public Action
{
public:
    HoldOffSlowAction(PlayerbotAI* botAI) : Action(botAI, "hold off slow") {}

    bool Execute(Event event) override;
};

#endif
