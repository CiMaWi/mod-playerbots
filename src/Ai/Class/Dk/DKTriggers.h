/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DKTRIGGERS_H
#define PLAYERBOTS_DKTRIGGERS_H

#include "GenericTriggers.h"

class PlayerbotAI;

BUFF_TRIGGER(HornOfWinterTrigger, "horn of winter");
BUFF_TRIGGER(BoneShieldTrigger, "bone shield");
class PestilenceGlyphTrigger : public SpellTrigger
{
public:
    PestilenceGlyphTrigger(PlayerbotAI* botAI) : SpellTrigger(botAI, "pestilence") {}
    virtual bool IsActive() override;
};

class StrangulateInterruptSpellTrigger : public InterruptSpellTrigger
{
public:
    StrangulateInterruptSpellTrigger(PlayerbotAI* botAI) : InterruptSpellTrigger(botAI, "strangulate") {}
};

class KillingMachineTrigger : public BoostTrigger
{
public:
    KillingMachineTrigger(PlayerbotAI* botAI) : BoostTrigger(botAI, "killing machine") {}
};

class StrangulateOnEnemyHealerTrigger : public InterruptEnemyHealerTrigger
{
public:
    StrangulateOnEnemyHealerTrigger(PlayerbotAI* botAI) : InterruptEnemyHealerTrigger(botAI, "strangulate") {}
};

class HighBloodRuneTrigger : public Trigger
{
public:
    HighBloodRuneTrigger(PlayerbotAI* botAI) : Trigger(botAI, "high blood rune") {}
    bool IsActive() override;
};

class HighFrostRuneTrigger : public Trigger
{
public:
    HighFrostRuneTrigger(PlayerbotAI* botAI) : Trigger(botAI, "high frost rune") {}
    bool IsActive() override;
};

class HighUnholyRuneTrigger : public Trigger
{
public:
    HighUnholyRuneTrigger(PlayerbotAI* botAI) : Trigger(botAI, "high unholy rune") {}
    bool IsActive() override;
};

// The rune conditions of the tables, by the kind a rune has now (DeathKnightRuneRules.h)
class BloodRuneReadyTrigger : public Trigger
{
public:
    BloodRuneReadyTrigger(PlayerbotAI* botAI) : Trigger(botAI, "blood rune ready") {}
    bool IsActive() override;
};

class BloodRuneCoolingTrigger : public Trigger
{
public:
    BloodRuneCoolingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "blood rune cooling") {}
    bool IsActive() override;
};

class FrostPairReadyTrigger : public Trigger
{
public:
    FrostPairReadyTrigger(PlayerbotAI* botAI) : Trigger(botAI, "frost pair ready") {}
    bool IsActive() override;
};

class UnholyPairReadyTrigger : public Trigger
{
public:
    UnholyPairReadyTrigger(PlayerbotAI* botAI) : Trigger(botAI, "unholy pair ready") {}
    bool IsActive() override;
};

class NoRuneTrigger : public Trigger
{
public:
    NoRuneTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no rune") {}
    bool IsActive() override;
};

class DesolationTrigger : public BuffTrigger
{
public:
    DesolationTrigger(PlayerbotAI* botAI) : BuffTrigger(botAI, "desolation", 1, false, true, 10000) {}
    bool IsActive() override;
};

class DeathAndDecayCooldownTrigger : public SpellCooldownTrigger
{
public:
    DeathAndDecayCooldownTrigger(PlayerbotAI* botAI) : SpellCooldownTrigger(botAI, "death and decay") {}
    bool IsActive() override;
};

// The enemy `relieve target` picked for Chains of Ice goes for a group member, not for the bot
class ChaserOfAMemberTrigger : public Trigger
{
public:
    ChaserOfAMemberTrigger(PlayerbotAI* botAI) : Trigger(botAI, "chaser of a member") {}
    bool IsActive() override;
};

// Death Grip may bring the target: a player's side, or any creature while the bot has no group (in a group the grip
// takes a creature from the tank)
class GripWantedTrigger : public Trigger
{
public:
    GripWantedTrigger(PlayerbotAI* botAI) : Trigger(botAI, "grip wanted") {}
    bool IsActive() override;
};

// The target leaves the bot's melee reach and nothing slows it: a player, or a creature that runs from the fight
class TargetGetsAwayTrigger : public Trigger
{
public:
    TargetGetsAwayTrigger(PlayerbotAI* botAI) : Trigger(botAI, "target gets away") {}
    bool IsActive() override;
};

#endif
