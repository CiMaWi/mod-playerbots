/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUETRIGGERS_H
#define PLAYERBOTS_ROGUETRIGGERS_H

#include <memory>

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

// PvP class matchups VM11 (RogueOpeningRules.h): a hurt rogue under a player's attack, whose Vanish gives it a second
// opening
class SecondOpeningTrigger : public Trigger
{
public:
    SecondOpeningTrigger(PlayerbotAI* botAI) : Trigger(botAI, "second opening") {}
    bool IsActive() override;
};

// Points enough for the stun, and an enemy player it still holds
class FinishingStunTrigger : public Trigger
{
public:
    FinishingStunTrigger(PlayerbotAI* botAI) : Trigger(botAI, "finishing stun") {}
    bool IsActive() override;
};

// Slice and Dice may take the points (KE.2, ComboFinishRules::SliceWorth): on a player below the finisher's count,
// against two or more enemies, against one creature from level 42 when it lives long enough
class SlicePointsTrigger : public Trigger
{
public:
    SlicePointsTrigger(PlayerbotAI* botAI) : Trigger(botAI, "points for slice and dice") {}
    bool IsActive() override;
};

// A finisher's Rupture asks for the target's life (ComboFinishRules::RuptureWorth); players unchanged
class RuptureLifeTrigger : public Trigger
{
public:
    RuptureLifeTrigger(PlayerbotAI* botAI) : Trigger(botAI, "target lives for rupture") {}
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

// Fan of Knives' area row cannot be due: "aoe" off, the spell unknown, or too few enemies in its shape
class KnivesNotDueTrigger : public Trigger
{
public:
    KnivesNotDueTrigger(PlayerbotAI* botAI);

    bool IsActive() override;

private:
    std::unique_ptr<Trigger> knives;
};

#endif
