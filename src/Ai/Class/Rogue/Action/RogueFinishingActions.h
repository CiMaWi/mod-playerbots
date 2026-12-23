/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUEFINISHINGACTIONS_H
#define PLAYERBOTS_ROGUEFINISHINGACTIONS_H

#include "GenericSpellActions.h"

class PlayerbotAI;

class CastEviscerateAction : public CastMeleeSpellAction
{
public:
    CastEviscerateAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "eviscerate") {}
};

class CastSliceAndDiceAction : public CastMeleeSpellAction
{
public:
    CastSliceAndDiceAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "slice and dice") {}
};

class CastExposeArmorAction : public CastDebuffSpellAction
{
public:
    CastExposeArmorAction(PlayerbotAI* botAI) : CastDebuffSpellAction(botAI, "expose armor", false, 25.0f) {}
    // Only for a durable target (KC.204), and no player is one: the base's life time skips players (KC.268)
    bool isUseful() override
    {
        Unit* target = GetTarget();
        return target && !target->IsPlayer() && CastDebuffSpellAction::isUseful();
    }
};

class CastRuptureAction : public CastDebuffSpellAction
{
public:
    CastRuptureAction(PlayerbotAI* botAI) : CastDebuffSpellAction(botAI, "rupture", true, 6.0f) {}
};

class CastKidneyShotAction : public CastMeleeSpellAction
{
public:
    CastKidneyShotAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "kidney shot") {}
};

// KC.202: Kidney Shot as the stun that saves health, on the base's relieve pick (`relieve target`), in melee reach;
// useful only while the pick's victim is below the medium health line: the stun spends the finishers' points
class CastKidneyShotReliefAction : public CastRelieveSpellAction
{
public:
    CastKidneyShotReliefAction(PlayerbotAI* botAI) : CastRelieveSpellAction(botAI, "kidney shot")
    {
        range = ATTACK_DISTANCE;
    }

    bool isUseful() override;
};

#endif
