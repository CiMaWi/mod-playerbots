/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BESET_H
#define PLAYERBOTS_BESET_H

#include "Trigger.h"
#include "Value.h"

// PvP survival (VR17): enemy players beat the bot with weapons (BesetRules.h). False outside fights with players
class BesetValue : public BoolCalculatedValue
{
public:
    BesetValue(PlayerbotAI* botAI) : BoolCalculatedValue(botAI, "beset", IN_MILLISECONDS / 2) {}

    bool Calculate() override;

private:
    bool beset{false};
    uint32 aimedAtMs{0};
};

// The two halves of a choice between a form that protects and one that hurts: "beset" and "not beset"
class BesetTrigger : public Trigger
{
public:
    BesetTrigger(PlayerbotAI* botAI, bool wanted)
        : Trigger(botAI, wanted ? "beset" : "not beset"), wanted(wanted)
    {
    }

    bool IsActive() override;

private:
    bool const wanted;
};

#endif
