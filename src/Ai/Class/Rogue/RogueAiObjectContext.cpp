/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RogueAiObjectContext.h"

#include "AiObjectContext.h"
#include "ComboFinishTrigger.h"
#include "GenericRogueNonCombatStrategy.h"
#include "NamedObjectContext.h"
#include "Playerbots.h"
#include "PullStrategy.h"
#include "RogueActions.h"
#include "RogueAssassinationTable.h"
#include "RogueCombatTable.h"
#include "RogueComboActions.h"
#include "RogueFinishingActions.h"
#include "RogueOpeningActions.h"
#include "RogueOpeningRules.h"
#include "RogueSubtletyTable.h"
#include "RogueTriggers.h"
#include "SpecTableStrategy.h"
#include "Strategy.h"

class RogueStrategyFactoryInternal : public NamedObjectContext<Strategy>
{
public:
    RogueStrategyFactoryInternal()
    {
        creators["nc"] = &RogueStrategyFactoryInternal::nc;
        creators["pull"] = &RogueStrategyFactoryInternal::pull;
        creators["aoe"] = &RogueStrategyFactoryInternal::aoe;
        creators["boost"] = &RogueStrategyFactoryInternal::boost;
    }

private:
    static Strategy* boost(PlayerbotAI* botAI) { return new OptionStrategy(botAI, "boost"); }
    static Strategy* aoe(PlayerbotAI* botAI) { return new OptionStrategy(botAI, "aoe"); }
    static Strategy* nc(PlayerbotAI* botAI) { return new GenericRogueNonCombatStrategy(botAI); }
    static Strategy* pull(PlayerbotAI* botAI) { return new PullStrategy(botAI, "shoot"); }
};

class RogueCombatStrategyFactoryInternal : public NamedObjectContext<Strategy>
{
public:
    RogueCombatStrategyFactoryInternal() : NamedObjectContext<Strategy>(false, true)
    {
        creators["combat"] = &RogueCombatStrategyFactoryInternal::combat;
        creators["assassin"] = &RogueCombatStrategyFactoryInternal::assassin;
        creators["subtlety"] = &RogueCombatStrategyFactoryInternal::subtlety;
    }

private:
    static Strategy* combat(PlayerbotAI* botAI) { return new SpecTableStrategy(botAI, rogue::CombatTable.View()); }
    static Strategy* assassin(PlayerbotAI* botAI)
    {
        return new SpecTableStrategy(botAI, rogue::AssassinationTable.View());
    }
    static Strategy* subtlety(PlayerbotAI* botAI) { return new SpecTableStrategy(botAI, rogue::SubtletyTable.View()); }
};

class RogueTriggerFactoryInternal : public NamedObjectContext<Trigger>
{
public:
    RogueTriggerFactoryInternal()
    {
        creators["kick"] = &RogueTriggerFactoryInternal::kick;
        creators["riposte"] = &RogueTriggerFactoryInternal::riposte;
        creators["finishing stun"] = &RogueTriggerFactoryInternal::finishing_stun;
        creators["points for slice and dice"] = &RogueTriggerFactoryInternal::slice_points;
        creators["second opening"] = &RogueTriggerFactoryInternal::second_opening;
        creators["target dies before next point"] = &RogueTriggerFactoryInternal::target_dies_before_next_point;
        creators["rupture for hunger"] = &RogueTriggerFactoryInternal::rupture_for_hunger;
        creators["target lives for rupture"] = &RogueTriggerFactoryInternal::target_lives_for_rupture;
        creators["kick on enemy healer"] = &RogueTriggerFactoryInternal::kick_on_enemy_healer;
        creators["unstealth"] = &RogueTriggerFactoryInternal::unstealth;
        creators["knives not due"] = &RogueTriggerFactoryInternal::knives_not_due;
    }

private:
    static Trigger* kick(PlayerbotAI* botAI) { return new KickInterruptSpellTrigger(botAI); }
    static Trigger* riposte(PlayerbotAI* botAI) { return new RiposteAvailableTrigger(botAI); }
    static Trigger* finishing_stun(PlayerbotAI* botAI) { return new FinishingStunTrigger(botAI); }
    static Trigger* slice_points(PlayerbotAI* botAI) { return new SlicePointsTrigger(botAI); }
    static Trigger* second_opening(PlayerbotAI* botAI) { return new SecondOpeningTrigger(botAI); }
    static Trigger* target_dies_before_next_point(PlayerbotAI* botAI)
    {
        return new ComboFinishTrigger(botAI, {"mutilate", "hemorrhage", "sinister strike"});
    }
    static Trigger* rupture_for_hunger(PlayerbotAI* botAI) { return new RuptureForHungerTrigger(botAI); }
    static Trigger* target_lives_for_rupture(PlayerbotAI* botAI) { return new RuptureLifeTrigger(botAI); }
    static Trigger* kick_on_enemy_healer(PlayerbotAI* botAI) { return new KickInterruptEnemyHealerSpellTrigger(botAI); }
    static Trigger* unstealth(PlayerbotAI* botAI) { return new UnstealthTrigger(botAI); }
    static Trigger* knives_not_due(PlayerbotAI* botAI) { return new KnivesNotDueTrigger(botAI); }
};

class RogueAiObjectContextInternal : public NamedObjectContext<Action>
{
public:
    RogueAiObjectContextInternal()
    {
        creators["riposte"] = &RogueAiObjectContextInternal::riposte;
        creators["mutilate"] = &RogueAiObjectContextInternal::mutilate;
        creators["sinister strike"] = &RogueAiObjectContextInternal::sinister_strike;
        creators["gouge"] = &RogueAiObjectContextInternal::gouge;
        creators["gouge on cc"] = &RogueAiObjectContextInternal::gouge_on_cc;
        creators["kidney shot"] = &RogueAiObjectContextInternal::kidney_shot;
        creators["kidney shot on snare target"] = &RogueAiObjectContextInternal::kidney_shot_on_snare_target;
        creators["rupture"] = &RogueAiObjectContextInternal::rupture;
        creators["slice and dice"] = &RogueAiObjectContextInternal::slice_and_dice;
        creators["hunger for blood"] = &RogueAiObjectContextInternal::hunger_for_blood;
        creators["eviscerate"] = &RogueAiObjectContextInternal::eviscerate;
        creators["vanish"] = &RogueAiObjectContextInternal::vanish;
        creators["evasion"] = &RogueAiObjectContextInternal::evasion;
        creators["cloak of shadows"] = &RogueAiObjectContextInternal::cloak_of_shadows;
        creators["kick"] = &RogueAiObjectContextInternal::kick;
        creators["feint"] = &RogueAiObjectContextInternal::feint;
        creators["backstab"] = &RogueAiObjectContextInternal::backstab;
        creators["expose armor"] = &RogueAiObjectContextInternal::expose_armor;
        creators["kick on enemy healer"] = &RogueAiObjectContextInternal::kick_on_enemy_healer;
        creators["blade flurry"] = &RogueAiObjectContextInternal::blade_flurry;
        creators["adrenaline rush"] = &RogueAiObjectContextInternal::adrenaline_rush;
        creators["ambush"] = &RogueAiObjectContextInternal::ambush;
        creators["stealth"] = &RogueAiObjectContextInternal::stealth;
        creators["sprint"] = &RogueAiObjectContextInternal::sprint;
        creators["garrote"] = &RogueAiObjectContextInternal::garrote;
        creators["cheap shot"] = &RogueAiObjectContextInternal::cheap_shot;
        creators["blind"] = &RogueAiObjectContextInternal::blind;
        creators["blind on cc"] = &RogueAiObjectContextInternal::blind_on_cc;
        creators["unstealth"] = &RogueAiObjectContextInternal::unstealth;
        creators["envenom"] = &RogueAiObjectContextInternal::envenom;
        creators["tricks of the trade on dps"] = &RogueAiObjectContextInternal::tricks_of_the_trade_on_dps;
        creators["dismantle"] = &RogueAiObjectContextInternal::dismantle;
        creators["tricks of the trade on main tank"] = &RogueAiObjectContextInternal::tricks_of_the_trade_on_main_tank;
        creators["fan of knives"] = &RogueAiObjectContextInternal::fan_of_knives;
        creators["killing spree"] = &RogueAiObjectContextInternal::killing_spree;
        creators["cold blood"] = &RogueAiObjectContextInternal::cold_blood;
        creators["hemorrhage"] = &RogueAiObjectContextInternal::hemorrhage;
        creators["premeditation"] = &RogueAiObjectContextInternal::premeditation;
        creators["preparation"] = &RogueAiObjectContextInternal::preparation;
        creators["shadowstep"] = &RogueAiObjectContextInternal::shadowstep;
        creators["shadow dance"] = &RogueAiObjectContextInternal::shadow_dance;
        creators["sap"] = &RogueAiObjectContextInternal::sap;
        creators["reach sap target"] = &RogueAiObjectContextInternal::reach_sap_target;
    }

private:
    static Action* adrenaline_rush(PlayerbotAI* botAI) { return new CastAdrenalineRushAction(botAI); }
    static Action* blade_flurry(PlayerbotAI* botAI) { return new CastBladeFlurryAction(botAI); }
    static Action* riposte(PlayerbotAI* botAI) { return new CastRiposteAction(botAI); }
    static Action* mutilate(PlayerbotAI* botAI) { return new CastMutilateAction(botAI); }
    static Action* sinister_strike(PlayerbotAI* botAI) { return new CastSinisterStrikeAction(botAI); }
    static Action* gouge(PlayerbotAI* botAI) { return new CastGougeAction(botAI); }
    static Action* gouge_on_cc(PlayerbotAI* botAI) { return new CastGougeCcAction(botAI); }
    static Action* kidney_shot(PlayerbotAI* botAI) { return new CastKidneyShotAction(botAI); }
    static Action* kidney_shot_on_snare_target(PlayerbotAI* botAI) { return new CastKidneyShotReliefAction(botAI); }
    static Action* rupture(PlayerbotAI* botAI) { return new CastRuptureAction(botAI); }
    static Action* slice_and_dice(PlayerbotAI* botAI) { return new CastSliceAndDiceAction(botAI); }
    static Action* hunger_for_blood(PlayerbotAI* botAI) { return new CastHungerForBloodAction(botAI); }
    static Action* eviscerate(PlayerbotAI* botAI) { return new CastEviscerateAction(botAI); }
    static Action* vanish(PlayerbotAI* botAI) { return new CastVanishAction(botAI); }
    static Action* evasion(PlayerbotAI* botAI) { return new CastEvasionAction(botAI); }
    static Action* cloak_of_shadows(PlayerbotAI* botAI) { return new CastCloakOfShadowsAction(botAI); }
    static Action* kick(PlayerbotAI* botAI) { return new CastKickAction(botAI); }
    static Action* feint(PlayerbotAI* botAI) { return new CastFeintAction(botAI); }
    static Action* backstab(PlayerbotAI* botAI) { return new CastBackstabAction(botAI); }
    static Action* expose_armor(PlayerbotAI* botAI) { return new CastExposeArmorAction(botAI); }
    static Action* kick_on_enemy_healer(PlayerbotAI* botAI) { return new CastKickOnEnemyHealerAction(botAI); }
    static Action* ambush(PlayerbotAI* botAI) { return new CastAmbushAction(botAI); }
    static Action* stealth(PlayerbotAI* botAI) { return new CastStealthAction(botAI); }
    static Action* sprint(PlayerbotAI* botAI) { return new CastSprintAction(botAI); }
    static Action* garrote(PlayerbotAI* botAI) { return new CastGarroteAction(botAI); }
    static Action* cheap_shot(PlayerbotAI* botAI) { return new CastCheapShotAction(botAI); }
    static Action* blind(PlayerbotAI* botAI) { return new CastBlindAction(botAI); }
    static Action* blind_on_cc(PlayerbotAI* botAI) { return new CastBlindCcAction(botAI); }
    static Action* unstealth(PlayerbotAI* botAI) { return new UnstealthAction(botAI); }
    static Action* envenom(PlayerbotAI* botAI) { return new CastEnvenomAction(botAI); }
    static Action* tricks_of_the_trade_on_main_tank(PlayerbotAI* botAI)
    {
        return new CastTricksOfTheTradeOnMainTankAction(botAI);
    }
    static Action* tricks_of_the_trade_on_dps(PlayerbotAI* botAI) { return new CastTricksOfTheTradeOnDpsAction(botAI); }
    static Action* dismantle(PlayerbotAI* botAI) { return new CastDismantleAction(botAI); }
    static Action* fan_of_knives(PlayerbotAI* botAI) { return new FanOfKnivesAction(botAI); }
    static Action* killing_spree(PlayerbotAI* botAI) { return new CastKillingSpreeAction(botAI); }
    static Action* cold_blood(PlayerbotAI* botAI) { return new CastColdBloodAction(botAI); }
    static Action* hemorrhage(PlayerbotAI* botAI) { return new CastHemorrhageAction(botAI); }
    static Action* premeditation(PlayerbotAI* botAI) { return new CastPremeditationAction(botAI); }
    static Action* preparation(PlayerbotAI* botAI) { return new CastPreparationAction(botAI); }
    static Action* shadowstep(PlayerbotAI* botAI) { return new CastShadowstepAction(botAI); }
    static Action* shadow_dance(PlayerbotAI* botAI) { return new CastShadowDanceAction(botAI); }
    static Action* sap(PlayerbotAI* botAI) { return new CastSapAction(botAI); }
    static Action* reach_sap_target(PlayerbotAI* botAI) { return new ReachSapTargetAction(botAI); }
};

// KC16e-3 (KC.209): the Sap opener's pick
class RogueValueContextInternal : public NamedObjectContext<UntypedValue>
{
public:
    RogueValueContextInternal()
    {
        creators["sap target"] = &RogueValueContextInternal::sap_target;
        creators["opening hold"] = &RogueValueContextInternal::opening_hold;
        creators["tricks dps target"] = &RogueValueContextInternal::tricks_dps_target;
    }

private:
    static UntypedValue* sap_target(PlayerbotAI* botAI) { return new SapTargetValue(botAI); }
    static UntypedValue* opening_hold(PlayerbotAI* botAI)
    {
        return new ManualSetValue<rogue::OpeningHold>(botAI, rogue::OpeningHold{}, "opening hold");
    }
    static UntypedValue* tricks_dps_target(PlayerbotAI* botAI) { return new TricksDpsTargetValue(botAI); }
};

SharedNamedObjectContextList<Strategy> RogueAiObjectContext::sharedStrategyContexts;
SharedNamedObjectContextList<Action> RogueAiObjectContext::sharedActionContexts;
SharedNamedObjectContextList<Trigger> RogueAiObjectContext::sharedTriggerContexts;
SharedNamedObjectContextList<UntypedValue> RogueAiObjectContext::sharedValueContexts;

RogueAiObjectContext::RogueAiObjectContext(PlayerbotAI* botAI)
    : AiObjectContext(botAI, sharedStrategyContexts, sharedActionContexts, sharedTriggerContexts, sharedValueContexts)
{
}

void RogueAiObjectContext::BuildSharedContexts()
{
    BuildSharedStrategyContexts(sharedStrategyContexts);
    BuildSharedActionContexts(sharedActionContexts);
    BuildSharedTriggerContexts(sharedTriggerContexts);
    BuildSharedValueContexts(sharedValueContexts);
}

void RogueAiObjectContext::BuildSharedStrategyContexts(SharedNamedObjectContextList<Strategy>& strategyContexts)
{
    AiObjectContext::BuildSharedStrategyContexts(strategyContexts);
    strategyContexts.Add(new RogueStrategyFactoryInternal());
    strategyContexts.Add(new RogueCombatStrategyFactoryInternal());
}

void RogueAiObjectContext::BuildSharedActionContexts(SharedNamedObjectContextList<Action>& actionContexts)
{
    AiObjectContext::BuildSharedActionContexts(actionContexts);
    actionContexts.Add(new RogueAiObjectContextInternal());
}

void RogueAiObjectContext::BuildSharedTriggerContexts(SharedNamedObjectContextList<Trigger>& triggerContexts)
{
    AiObjectContext::BuildSharedTriggerContexts(triggerContexts);
    triggerContexts.Add(new RogueTriggerFactoryInternal());
}

void RogueAiObjectContext::BuildSharedValueContexts(SharedNamedObjectContextList<UntypedValue>& valueContexts)
{
    AiObjectContext::BuildSharedValueContexts(valueContexts);
    valueContexts.Add(new RogueValueContextInternal());
}
