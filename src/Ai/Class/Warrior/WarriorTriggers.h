/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARRIORTRIGGERS_H
#define PLAYERBOTS_WARRIORTRIGGERS_H

#include "GenericTriggers.h"
#include "PlayerbotAI.h"

DEBUFF_TRIGGER(SunderArmorDebuffTrigger, "sunder armor");
CAN_CAST_TRIGGER(RevengeAvailableTrigger, "revenge");
CAN_CAST_TRIGGER(OverpowerAvailableTrigger, "overpower");
BUFF_TRIGGER_A(BloodrageBuffTrigger, "bloodrage");
CAN_CAST_TRIGGER(VictoryRushTrigger, "victory rush");
HAS_AURA_TRIGGER(SlamInstantTrigger, "slam!");

// Enraged Regeneration is ready and no Enrage is on the bot (KC.242)
class EnrageWantedTrigger : public Trigger
{
public:
    EnrageWantedTrigger(PlayerbotAI* botAI) : Trigger(botAI, "enrage wanted") {}

    bool IsActive() override;
};

// At rest: Battle Stance for the Charge that opens the next fight (KC.247)
class ChargeStanceTrigger : public Trigger
{
public:
    ChargeStanceTrigger(PlayerbotAI* botAI) : Trigger(botAI, "charge stance") {}

    bool IsActive() override;
};

// Charge is used, cooling, barred by the fight or needs no stance: the spec's stance is due (KC.247)
class ChargeOverTrigger : public Trigger
{
public:
    ChargeOverTrigger(PlayerbotAI* botAI) : Trigger(botAI, "charge over") {}

    bool IsActive() override;
};

class VigilanceTrigger : public BuffTrigger
{
public:
    VigilanceTrigger(PlayerbotAI* botAI) : BuffTrigger(botAI, "vigilance", 5 * IN_MILLISECONDS) {}

    bool IsActive() override;
};

// The current target will live long enough for a debuff to stack or a long cooldown to pay (KC.246)
class LongTargetLifeTrigger : public Trigger
{
public:
    LongTargetLifeTrigger(PlayerbotAI* botAI) : Trigger(botAI, "long target life") {}

    bool IsActive() override;
};

class ShatteringThrowTrigger : public Trigger
{
public:
    ShatteringThrowTrigger(PlayerbotAI* botAI) : Trigger(botAI, "shattering throw trigger") {}

    bool IsActive() override;
};

// class SlamTrigger : public HasAuraTrigger
// {
// public:
//     SlamTrigger(PlayerbotAI* botAI) : HasAuraTrigger(botAI, "slam!") {}
// };

// Heroic Throw may go as a taunt or a closer: not at a player where Gag Order makes it a silence, which waits for a
// cast (class matchups VM10)
class HeroicThrowFreeTrigger : public Trigger
{
public:
    HeroicThrowFreeTrigger(PlayerbotAI* botAI) : Trigger(botAI, "heroic throw free") {}

    bool IsActive() override;
};

#endif
