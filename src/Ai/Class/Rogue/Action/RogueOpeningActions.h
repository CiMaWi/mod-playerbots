/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUEOPENINGACTIONS_H
#define PLAYERBOTS_ROGUEOPENINGACTIONS_H

#include "GenericSpellActions.h"
#include "ReachTargetActions.h"
#include "Value.h"

class PlayerbotAI;
class Unit;

class CastGarroteAction : public CastDebuffSpellAction
{
public:
    CastGarroteAction(PlayerbotAI* botAI) : CastDebuffSpellAction(botAI, "garrote", true, 8.0f) {}
};

class CastCheapShotAction : public CastMeleeSpellAction
{
public:
    CastCheapShotAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "cheap shot") {}
};

class CastAmbushAction : public CastMeleeSpellAction
{
public:
    CastAmbushAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "ambush") {}
};

// KC16e-3 (KC.209): the creature beside the current target that would join the fight (SapRules::Joins), the nearest
// to the bot, read from the cached near list on demand; none while the bot knows no Sap
class SapTargetValue : public UnitCalculatedValue
{
public:
    SapTargetValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "sap target") {}

    Unit* Calculate() override;
};

// The Sap opener: at the sap target, only while the current target is not yet in combat with the bot (SapRules::Due);
// out of the spell's melee reach the bot first walks to the sap target, stealthed (its prerequisite)
class CastSapAction : public CastSpellAction
{
public:
    CastSapAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "sap") {}

    Value<Unit*>* GetTargetValue() override;
    bool isUseful() override;
    std::vector<NextAction> getPrerequisites() override { return {NextAction("reach sap target")}; }
};

// The Sap's walk: to melee reach of the sap target (the fight's steering anchors on the current target, so this walk
// moves as the reaches without a permission do)
class ReachSapTargetAction : public ReachTargetAction
{
public:
    ReachSapTargetAction(PlayerbotAI* botAI);

    std::string const GetTargetName() override { return "sap target"; }
};

#endif
