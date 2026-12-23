/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUETRIGGERS_H
#define PLAYERBOTS_ROGUETRIGGERS_H

#include "GenericTriggers.h"

class PlayerbotAI;

class KickInterruptSpellTrigger : public InterruptSpellTrigger
{
public:
    KickInterruptSpellTrigger(PlayerbotAI* botAI) : InterruptSpellTrigger(botAI, "kick") {}
};

class RiposteAvailableTrigger : public SpellCanBeCastTrigger
{
public:
    RiposteAvailableTrigger(PlayerbotAI* botAI) : SpellCanBeCastTrigger(botAI, "riposte") {}
};

// PvP class matchups VM11 (RogueOpeningRules.h). The opening stun on an enemy player it still holds
class OpeningStunTrigger : public Trigger
{
public:
    OpeningStunTrigger(PlayerbotAI* botAI) : Trigger(botAI, "opening stun") {}
    bool IsActive() override;
};

// A hurt rogue under a player's attack: a Vanish gives it a second opening
class SecondOpeningTrigger : public Trigger
{
public:
    SecondOpeningTrigger(PlayerbotAI* botAI) : Trigger(botAI, "second opening") {}
    bool IsActive() override;
};

// The target is a player who strikes someone with the weapon he lives by
class WeaponToTakeTrigger : public Trigger
{
public:
    WeaponToTakeTrigger(PlayerbotAI* botAI) : Trigger(botAI, "weapon to take") {}
    bool IsActive() override;
};

// An arena's gates open in a moment and the bot is not stealthed yet
class GatesOpenSoonTrigger : public Trigger
{
public:
    GatesOpenSoonTrigger(PlayerbotAI* botAI) : Trigger(botAI, "gates open soon") {}
    bool IsActive() override;
};

// A Rupture at low points supplies Hunger for Blood's bleed (KC.205; the port of upstream #3082, a5c2f40e8): Hunger
// for Blood known, its self aura missing or in its last 5 s, the target not bleeding, a point held
class RuptureForHungerTrigger : public Trigger
{
public:
    RuptureForHungerTrigger(PlayerbotAI* botAI) : Trigger(botAI, "rupture for hunger") {}

    bool IsActive() override;
};

class KickInterruptEnemyHealerSpellTrigger : public InterruptEnemyHealerTrigger
{
public:
    KickInterruptEnemyHealerSpellTrigger(PlayerbotAI* botAI) : InterruptEnemyHealerTrigger(botAI, "kick") {}
};

class UnstealthTrigger : public BuffTrigger
{
public:
    UnstealthTrigger(PlayerbotAI* botAI) : BuffTrigger(botAI, "stealth", 3) {}

    bool IsActive() override;
};

#endif
