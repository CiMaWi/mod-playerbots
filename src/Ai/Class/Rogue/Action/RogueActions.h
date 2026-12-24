/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROGUEACTIONS_H
#define PLAYERBOTS_ROGUEACTIONS_H

#include "GenericSpellActions.h"
#include "UseItemAction.h"

class PlayerbotAI;

class CastEvasionAction : public CastBuffSpellAction
{
public:
    CastEvasionAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "evasion") {}
};

class CastCloakOfShadowsAction : public CastBuffSpellAction
{
public:
    CastCloakOfShadowsAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "cloak of shadows") {}
};

class CastHungerForBloodAction : public CastBuffSpellAction
{
public:
    CastHungerForBloodAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "hunger for blood") {}

    std::string const GetTargetName() override { return "current target"; }
    bool isUseful() override;
};

class CastSprintAction : public CastBuffSpellAction
{
public:
    CastSprintAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "sprint") {}

    std::string const GetTargetName() override { return "self target"; }
};

class CastStealthAction : public CastBuffSpellAction
{
public:
    CastStealthAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "stealth") {}

    bool isUseful() override;
    bool isPossible() override;
    std::string const GetTargetName() override { return "self target"; }
};

class UnstealthAction : public Action
{
public:
    UnstealthAction(PlayerbotAI* botAI) : Action(botAI, "unstealth") {}

    bool Execute(Event event) override;
};

class CastKickAction : public CastSpellAction
{
public:
    CastKickAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "kick") {}
};

// KC.202: Feint lowers the bot's threat on its current target, in melee reach (a Shed row, as the druid's Cower)
class CastFeintAction : public CastMeleeSpellAction
{
public:
    CastFeintAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "feint") {}
    bool isUseful() override;
};

class CastColdBloodAction : public CastBuffSpellAction
{
public:
    CastColdBloodAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "cold blood") {}
};

// KC16e-4: Dismantle, a Defensive row's cast, useful only on a current target that wields a weapon and is not yet
// disarmed (the core's own check of a disarm, SpellInfo.cpp: a mechanic disarm needs a weapon to take)
class CastDismantleAction : public CastSpellAction
{
public:
    CastDismantleAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "dismantle") {}

    bool isUseful() override;
};

class CastDistractAction : public CastSpellAction
{
public:
    CastDistractAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "distract") {}
};

class CastVanishAction : public CastBuffSpellAction
{
public:
    CastVanishAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "vanish") {}

    bool isUseful() override;
};

class CastBlindAction : public CastDebuffSpellAction
{
public:
    CastBlindAction(PlayerbotAI* botAI) : CastDebuffSpellAction(botAI, "blind") {}
};

// The hold rows' pair (KC.203): on the extra enemy of `cc target`. The plain ones go to the bot's own target
class CastBlindCcAction : public CastCrowdControlSpellAction
{
public:
    CastBlindCcAction(PlayerbotAI* botAI) : CastCrowdControlSpellAction(botAI, "blind") {}
};

class CastGougeCcAction : public CastCrowdControlSpellAction
{
public:
    CastGougeCcAction(PlayerbotAI* botAI) : CastCrowdControlSpellAction(botAI, "gouge") {}
};

class CastBladeFlurryAction : public CastBuffSpellAction
{
public:
    CastBladeFlurryAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "blade flurry") {}
};

class CastAdrenalineRushAction : public CastBuffSpellAction
{
public:
    CastAdrenalineRushAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "adrenaline rush") {}
};

class CastKillingSpreeAction : public CastMeleeSpellAction
{
public:
    CastKillingSpreeAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "killing spree") {}
};

class CastKickOnEnemyHealerAction : public CastSpellOnEnemyHealerAction
{
public:
    CastKickOnEnemyHealerAction(PlayerbotAI* botAI) : CastSpellOnEnemyHealerAction(botAI, "kick") {}
};

class CastEnvenomAction : public CastMeleeSpellAction
{
public:
    CastEnvenomAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "envenom") {}

    bool isUseful() override;
};

class CastTricksOfTheTradeOnMainTankAction : public BuffOnMainTankAction
{
public:
    CastTricksOfTheTradeOnMainTankAction(PlayerbotAI* botAI) : BuffOnMainTankAction(botAI, "tricks of the trade", true)
    {
    }

    bool isUseful() override;
};

// KC16e-4: the group's damage dealer in reach (20 yd) other than the bot, the first by the group's order
class TricksDpsTargetValue : public UnitCalculatedValue
{
public:
    TricksDpsTargetValue(PlayerbotAI* botAI) : UnitCalculatedValue(botAI, "tricks dps target") {}

    Unit* Calculate() override;
};

// Tricks of the Trade on a damage dealer (its row: below the tank's Redirect row); the cast is the same spell
class CastTricksOfTheTradeOnDpsAction : public CastBuffSpellAction
{
public:
    CastTricksOfTheTradeOnDpsAction(PlayerbotAI* botAI)
        : CastBuffSpellAction(botAI, "tricks of the trade", true), actionName("tricks of the trade on dps")
    {
    }

    Value<Unit*>* GetTargetValue() override;
    std::string const GetTargetName() override { return "tricks dps target"; }
    std::string const& getName() override { return actionName; }
    bool isUseful() override;

private:
    std::string actionName;
};

class FanOfKnivesAction : public CastMeleeSpellAction
{
public:
    FanOfKnivesAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "fan of knives") {}

    ActionThreatType getThreatType() override { return ActionThreatType::Aoe; }
};

// KC16e-1, Subtlety: Hemorrhage is the builder of the tree, in melee reach
class CastHemorrhageAction : public CastMeleeSpellAction
{
public:
    CastHemorrhageAction(PlayerbotAI* botAI) : CastMeleeSpellAction(botAI, "hemorrhage") {}
};

// Premeditation gives two combo points on the current target: useful with none held (the spell's own range gate)
class CastPremeditationAction : public CastSpellAction
{
public:
    CastPremeditationAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "premeditation") {}

    bool isUseful() override;
};

// Preparation resets the escapes: useful only while Evasion or Vanish is on cooldown
class CastPreparationAction : public CastBuffSpellAction
{
public:
    CastPreparationAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "preparation") {}

    bool isUseful() override;
};

// Shadowstep closes on the current target
class CastShadowstepAction : public CastSpellAction
{
public:
    CastShadowstepAction(PlayerbotAI* botAI) : CastSpellAction(botAI, "shadowstep") {}
};

class CastShadowDanceAction : public CastBuffSpellAction
{
public:
    CastShadowDanceAction(PlayerbotAI* botAI) : CastBuffSpellAction(botAI, "shadow dance") {}
};

#endif
