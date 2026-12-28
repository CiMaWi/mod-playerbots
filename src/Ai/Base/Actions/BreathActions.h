/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BREATHACTIONS_H
#define _PLAYERBOT_BREATHACTIONS_H

#include "MovementActions.h"
#include "Trigger.h"

class PlayerbotAI;

// Water movement WM2: asks Breath::Decide every tick, in every state of the bot, and notes where the bot had air
class BreathTrigger : public Trigger
{
public:
    BreathTrigger(PlayerbotAI* botAI) : Trigger(botAI, "breath") {}

    bool IsActive() override;
};

// Swims up for air (a forced move) and keeps the tick until the breath is full
class BreathAction : public MovementAction
{
public:
    BreathAction(PlayerbotAI* botAI) : MovementAction(botAI, "breath") {}

    Steering::Raw WalkKind() const override { return Steering::Raw::Order; }
    bool Execute(Event event) override;
};

#endif
