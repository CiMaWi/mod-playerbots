/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_DKTRIGGERS_H
#define PLAYERBOTS_DKTRIGGERS_H

#include "DeathKnightRuneRules.h"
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

// Pestilence has something to spread (PestilenceRules.h); it walks the bot's attackers, so twice a second at most
class DiseasesToSpreadTrigger : public Trigger
{
public:
    DiseasesToSpreadTrigger(PlayerbotAI* botAI) : Trigger(botAI, "diseases to spread", 500) {}
    bool IsActive() override;

private:
    uint32 radiusId = 0;  // the Pestilence rank `radius` was read for
    float radius = 0.0f;
};

class StrangulateInterruptSpellTrigger : public InterruptSpellTrigger
{
public:
    StrangulateInterruptSpellTrigger(PlayerbotAI* botAI) : InterruptSpellTrigger(botAI, "strangulate") {}
};

class StrangulateOnEnemyHealerTrigger : public InterruptEnemyHealerTrigger
{
public:
    StrangulateOnEnemyHealerTrigger(PlayerbotAI* botAI) : InterruptEnemyHealerTrigger(botAI, "strangulate") {}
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

// Empower Rune Weapon is worth its 5 minutes: no rune comes back soon, in a fight that asks for a big cooldown (KC.256)
class NoRuneTrigger : public Trigger
{
public:
    NoRuneTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no rune") {}
    bool IsActive() override;
};

// No other row has to leave its runes for Death and Decay (DecayHold)
class NoDecaySoonTrigger : public Trigger
{
public:
    NoDecaySoonTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no decay soon") {}
    bool IsActive() override;

private:
    deathknight::RuneRules::DecayHold hold;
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

// No runic power is saved for Summon Gargoyle (KC.256): Death Coil at 40 would never let it reach the Gargoyle's 60
class NoGargoyleDueTrigger : public Trigger
{
public:
    NoGargoyleDueTrigger(PlayerbotAI* botAI) : Trigger(botAI, "no gargoyle due") {}
    bool IsActive() override;
};

// Between fights: the lasting ghoul of Master of Ghouls is gone. Without the talent a ghoul lives a minute and is no
// companion to keep up
class GhoulMissingTrigger : public Trigger
{
public:
    GhoulMissingTrigger(PlayerbotAI* botAI) : Trigger(botAI, "ghoul missing", 5 * IN_MILLISECONDS) {}
    bool IsActive() override;
};

// Between fights: the presence the bot fights in is not on
class PresenceAtRestTrigger : public Trigger
{
public:
    PresenceAtRestTrigger(PlayerbotAI* botAI) : Trigger(botAI, "presence at rest", 5 * IN_MILLISECONDS) {}
    bool IsActive() override;
};

#endif
