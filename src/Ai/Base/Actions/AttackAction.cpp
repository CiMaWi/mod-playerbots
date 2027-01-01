/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "AttackAction.h"

#include <algorithm>

#include "Awareness.h"
#include "BotMotion.h"
#include "CheckMountStateAction.h"
#include "CombatRecord.h"
#include "CombatTarget.h"
#include "CreatureAI.h"
#include "Event.h"
#include "LastMovementValue.h"
#include "LootObjectStack.h"
#include "NaturalTurn.h"
#include "PlayerTargetPick.h"
#include "PlayerbotAI.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "PvpValues.h"
#include "ServerFacade.h"
#include "Steering.h"
#include "Unit.h"
#include "WaitForAttackStrategy.h"

bool AttackAction::Execute(Event /*event*/)
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    if (!target->IsInWorld())
        return false;

    return Attack(target);
}

bool AttackMyTargetAction::Execute(Event /*event*/)
{
    Player* master = GetMaster();
    if (!master)
        return false;

    ObjectGuid guid = master->GetTarget();
    if (!guid)
    {
        if (verbose)
            botAI->TellError(
                PlayerbotTextMgr::instance().GetBotTextOrDefault("pull_no_target_error", "You have no target", {}));

        return false;
    }

    botAI->GetAiObjectContext()->GetValue<GuidVector>("prioritized targets")->Set({guid});
    // The master's explicit order (CF.88): its unit is exempt from the control clause and the drop's mark
    if (AI_VALUE(ObjectGuid, "ordered target") != guid)
        Steering::NoteOrder(botAI, getName());
    context->GetValue<ObjectGuid>("ordered target")->Set(guid);
    bool result = Attack(botAI->GetUnit(guid));
    if (result)
        context->GetValue<ObjectGuid>("pull target")->Set(guid);

    return result;
}

bool AttackAction::ExecuteExactTarget(Unit* target)
{
    verbose = false;
    return Attack(target, true, true);
}

bool AttackAction::EnterFight(Unit* target)
{
    verbose = false;
    return Attack(target, true, false);
}

bool AttackAction::StepUp(Unit* target)
{
    _stepsUp = true;
    bool const took = EnterFight(target);
    _stepsUp = false;
    return took;
}

bool AttackAction::Attack(Unit* target, bool /*with_pet*/ /*true*/, bool immediate)
{
    if (!target)
    {
        if (verbose)
            botAI->TellError(
                PlayerbotTextMgr::instance().GetBotTextOrDefault("attack_no_target_error", "I have no target", {}));

        return false;
    }

    if (!target->IsInWorld())
    {
        if (verbose)
            botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault("attack_target_not_in_world_error",
                                                                              "%target is no longer in the world.",
                                                                              {{"%target", target->GetName()}}));

        return false;
    }

    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE ||
        bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
    {
        if (verbose)
            botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault("attack_in_flight_error",
                                                                              "I cannot attack in flight", {}));

        return false;
    }

    // Check if bot OR target is in prohibited zone/area (skip for duels)
    if ((target->IsPlayer() || target->IsPet()) && (!bot->duel || bot->duel->Opponent != target) &&
        (sPlayerbotAIConfig.IsPvpProhibited(bot->GetZoneId(), bot->GetAreaId()) ||
         sPlayerbotAIConfig.IsPvpProhibited(target->GetZoneId(), target->GetAreaId())))
    {
        if (verbose)
            botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "attack_pvp_prohibited_error", "I cannot attack other players in PvP prohibited areas.", {}));

        return false;
    }

    if (bot->IsFriendlyTo(target))
    {
        if (verbose)
            botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "attack_target_friendly_error", "%target is friendly to me.", {{"%target", target->GetName()}}));

        return false;
    }

    if (target->isDead())
    {
        if (verbose)
            botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "attack_target_dead_error", "%target is dead.", {{"%target", target->GetName()}}));

        return false;
    }

    // The door asks invalid target's one function for every attack, ordered or not (CF.84, CF.88, CF.89: I-C10), so
    // it admits no unit the value drops a tick later: an order exempts its unit only from the control clause and the
    // drop's mark (CombatTarget::Ordered). It asks the sight too (Steering::SeesToAct): no second one here. A step up
    // passes what a held target does, so the door still admits nothing the value drops
    CombatTarget::Cause const cause = CombatTarget::InvalidCause(botAI, target);
    if (cause && (!_stepsUp || CombatTarget::DropsHeld(cause, false)))
        return false;

    // Infantry attacks are not allowed from vehicles drivers.
    // Check is needed to stop some auto-attack situations.
    if (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true))
        return false;

    Unit* oldTarget = context->GetValue<Unit*>("current target")->Get();
    bool shouldMelee = ShouldMelee(target);

    if (AlreadyAttacking(target, oldTarget, shouldMelee))
    {
        if (verbose)
            botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "attack_already_attacking_error", "I am already attacking %target.", {{"%target", target->GetName()}}));

        return false;
    }

    if (!bot->IsValidAttackTarget(target))
    {
        if (verbose)
            botAI->TellError(PlayerbotTextMgr::instance().GetBotTextOrDefault(
                "attack_invalid_target_error", "I cannot attack an invalid target.", {}));

        return false;
    }

    if (immediate && (!bot->IsInMap(target) || !bot->InSamePhase(target)))
        return false;

    if (!NoteStart(target))
        return false;

    ObjectGuid guid = target->GetGUID();
    // The master's order ends at the bot's own attack on another unit (CF.88)
    ObjectGuid const ordered = AI_VALUE(ObjectGuid, "ordered target");
    if (ordered && !EngineRules::OrderAfterAttack(ordered.GetRawValue(), guid.GetRawValue()))
        context->GetValue<ObjectGuid>("ordered target")->Set(ObjectGuid::Empty);
    bot->SetSelection(target->GetGUID());
    // awareness AW5: the bot's own attack on a target it picked; the fight's enter edge reads the note
    Awareness::NoteAttack(botAI, guid.GetRawValue(), getName());
    // awareness-5 AX7d1: a take that counted a neighbour as held promises that hold
    Awareness::PromiseHold(botAI, guid.GetRawValue());

    context->GetValue<Unit*>("old target")->Set(oldTarget);
    context->GetValue<Unit*>("current target")->Set(target);
    TargetPick::NoteTarget(botAI, target);
    context->GetValue<LootObjectStack*>("available loot")->Get()->Add(guid);

    LastMovement& lastMovement = AI_VALUE(LastMovement&, "last movement");
    bool moveControlled = bot->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE;
    // AU12b: a step the steering layer takes between two casts goes on; "set facing" turns the bot after it
    bool const steps = Steering::StepsBetweenCasts(botAI);
    if (lastMovement.priority < MovementPriority::MOVEMENT_COMBAT && bot->isMoving() && !moveControlled && !steps &&
        BotMotion::Stop(botAI, *bot, BotMotion::Clearing::Active))
    {
        AI_VALUE(LastMovement&, "last movement").clear();
    }

    // G2a: the natural turn where it applies (the swing waits for the core's arc), else the snap
    if (!steps && botAI->CanMove() && !bot->HasInArc(CAST_ANGLE_IN_FRONT, target))
        botAI->Face(TurnGoal::At(target), TurnSnapSite::Attack);

    // Off the mount on the ground before the attack: the core refuses a mounted player's attack (Unit::Attack), so a
    // mounted bot ticked its engine with no victim (CF9d; upstream's commented dismount here). One in the air is left
    // alone: the mount action flies it down first (TravelLegs::FightStepOf, as CheckMountStateAction reads it). A
    // travel form ridden as a mount is left too
    CheckMountStateAction::LeaveTravelForm(bot);
    if (bot->IsMounted())
    {
        bool const flyer = bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura();
        float floorZ = TravelLegs::FLY_NO_GROUND;
        if (flyer)
        {
            auto const [groundZ, waterZ] = CheckMountStateAction::FloorBelow(bot);
            floorZ = std::max(groundZ, waterZ);
        }
        if (TravelLegs::FightStepOf(flyer, bot->GetPositionZ(), floorZ, true, true) == TravelLegs::FightStep::Dismount)
            CheckMountStateAction::Dismount(bot, MountRules::How::Plain);
    }

    // CF.246 (2) ii: a traced bot's attack start at a unit under a control damage breaks
    CombatRecord::AttackTrace(botAI, target);
    botAI->ChangeEngine(BOT_STATE_COMBAT);

    // awareness-6 AY6: the target is taken, the swing waits for the promised hold
    if (Awareness::HoldBars(botAI, 0, target))
        return true;

    if (immediate)
        return bot->Attack(target, shouldMelee);

    if (!WaitForAttackStrategy::ShouldWait(botAI))
        bot->Attack(target, shouldMelee);
    /* prevent pet dead immediately in group */
    // if (bot->GetMap()->IsDungeon() && bot->GetGroup() && !target->IsInCombat())
    // {
    //     with_pet = false;
    // }
    // if (Pet* pet = bot->GetPet())
    // {
    //     if (with_pet)
    //     {
    //         pet->SetReactState(REACT_DEFENSIVE);
    //         pet->SetTarget(target->GetGUID());
    //         pet->GetCharmInfo()->SetIsCommandAttack(true);
    //         pet->AI()->AttackStart(target);
    //     }
    //     else
    //     {
    //         pet->SetReactState(REACT_PASSIVE);
    //         pet->GetCharmInfo()->SetIsCommandFollow(true);
    //         pet->GetCharmInfo()->IsReturning();
    //     }
    // }
    return true;
}

bool AttackAction::ShouldMelee(Unit* target) const
{
    // The first swing would end the stealth before an opener; the "melee" filler starts it after
    if (bot->HasStealthAura())
        return false;
    return bot->IsWithinMeleeRange(target) || PlayerbotAI::IsMelee(bot) || botAI->ChosenNotBegun(target->GetGUID());
}

bool AttackAction::AlreadyAttacking(Unit* target, Unit* currentTarget, bool shouldMelee) const
{
    bool const sameTarget = currentTarget == target && bot->GetVictim() == target;
    bool const inCombat = botAI->GetState() == BOT_STATE_COMBAT;
    bool const sameAttackMode = bot->HasUnitState(UNIT_STATE_MELEE_ATTACKING) == shouldMelee;
    return sameTarget && inCombat && sameAttackMode;
}

bool AttackDuelOpponentAction::isUseful() { return AI_VALUE(Unit*, "duel target"); }

bool AttackDuelOpponentAction::Execute(Event /*event*/) { return Attack(AI_VALUE(Unit*, "duel target")); }

bool MeleeAction::isUseful()
{
    // do not allow if can't attack from vehicle
    if (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true))
        return false;

    // Do not start autoattack while stealthed (rogue stealth, druid prowl): let opener spells break stealth
    // intentionally.
    if (bot->HasStealthAura())
        return false;

    // The filler is useless while its swing runs at the target (CF.80): Attack would refuse it as already attacking,
    // so the engine skips it instead of trying it every tick
    Unit* target = context->GetValue<Unit*>("current target")->Get();
    if (!target || bot->GetVictim() != target)
        return true;

    return !AlreadyAttacking(target, target, ShouldMelee(target));
}
