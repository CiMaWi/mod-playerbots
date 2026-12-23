/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STRIKETOTEMACTION_H
#define PLAYERBOTS_STRIKETOTEMACTION_H

#include "Action.h"
#include "Trigger.h"
#include "Value.h"

// PvP targets VG24: the enemy totem worth one instant strike now (TotemRules), or none
class TotemToStrikeValue : public ObjectGuidCalculatedValue
{
public:
    TotemToStrikeValue(PlayerbotAI* botAI) : ObjectGuidCalculatedValue(botAI, "totem to strike", 500) {}
    ObjectGuid Calculate() override;
};

class TotemToStrikeTrigger : public Trigger
{
public:
    TotemToStrikeTrigger(PlayerbotAI* botAI) : Trigger(botAI, "totem to strike") {}
    bool IsActive() override;
};

class StrikeTotemAction : public Action
{
public:
    StrikeTotemAction(PlayerbotAI* botAI) : Action(botAI, "strike totem") {}
    bool Execute(Event event) override;
};

#endif
