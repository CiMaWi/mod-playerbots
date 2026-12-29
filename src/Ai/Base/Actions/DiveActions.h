/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DIVEACTIONS_H
#define _PLAYERBOT_DIVEACTIONS_H

#include "Action.h"
#include "Trigger.h"

class PlayerbotAI;

// Water movement WM8b: a row of the bot's dive is due, or the bot has to come off its mount before it goes under
class DiveTrigger : public Trigger
{
public:
    DiveTrigger(PlayerbotAI* botAI) : Trigger(botAI, "dive") {}

    bool IsActive() override;
};

// Writes the row (`trip dive`); takes the tick only for a dismount
class DiveAction : public Action
{
public:
    DiveAction(PlayerbotAI* botAI) : Action(botAI, "dive") {}

    bool Execute(Event event) override;
};

#endif
