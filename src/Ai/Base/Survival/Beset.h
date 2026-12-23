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

// A member or the bot is in danger in a fight with players and the bot heals: for a moment nothing may stop a cast
class HealsAtRiskTrigger : public Trigger
{
public:
    static constexpr float LIVE_S = 8.0f;
    static constexpr float HEALTH = 50.0f;
    static constexpr float YARDS = 40.0f;

    HealsAtRiskTrigger(PlayerbotAI* botAI) : Trigger(botAI, "heals at risk") {}

    bool IsActive() override;
};

#endif
