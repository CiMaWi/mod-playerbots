/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CombatTarget.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "MotionMaster.h"
#include "NewRpgAction.h"
#include "NewRpgSoughtTarget.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Steering.h"

// Ported/adapted from mod-playerbots PR #2632 (head d4e5d110): the targeted attack, of the quest status's target or
// the gather status's (professions WR20c)
Unit* NewRpgAttackQuestTargetAction::GetTarget()
{
    // Awareness AS18c: the creature the walk attacks (Steering::AttackOnWay), named while the walk's call runs
    ObjectGuid const walk(Steering::AttackOnWay(botAI));
    ObjectGuid const target = !walk.IsEmpty() ? walk : SoughtTarget::Held(botAI->rpgInfo);
    if (!target.IsAnyTypeCreature())
        return nullptr;

    return botAI->GetUnit(target);
}

bool NewRpgAttackQuestTargetAction::Execute(Event /*event*/)
{
    verbose = false;
    if (refusesOwnFight && refusesOwnFight(botAI))
        return false;

    Unit* target = GetTarget();
    if (!target || !target->IsInWorld() || !target->IsAlive())
        return false;

    if (bot->IsFriendlyTo(target) || !bot->IsValidAttackTarget(target))
        return false;

    // Awareness AS18c: the attack door's first test that refuses the target (the same order as Attack); empty: none
    auto const refusal = [this, target]() -> char const*
    {
        CombatTarget::Cause const cause = CombatTarget::InvalidCause(botAI, target);
        if (bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
            return "flight";
        if (cause)
            return cause.Word();
        if (!bot->IsWithinLOSInMap(target))
            return "sight";
        if (botAI->IsInVehicle() && !botAI->IsInVehicle(false, false, true))
            return "vehicle";
        if (AlreadyAttacking(target, AI_VALUE(Unit*, "current target"), ShouldMelee(target)))
            return "already";
        return "";
    };
    // The walk's attack (fix round) asks the door first: one it refuses (no line of sight over a rise, a target the
    // engine dropped) leaves the walk as it was, with no selection, halt or dismount (a halt at every look stopped the
    // walk until its trip gave the leg up, `no_walk`); the walk asks again at its next look
    if (Steering::AttackOnWay(botAI))
        if (char const* why = refusal(); *why)
        {
            Steering::NoteRefusedAttack(botAI, target, why);
            LOG_DEBUG("playerbots", "[New RPG] {} attack quest target {} ({}): refused {}", bot->GetName(),
                      target->GetName(), target->GetGUID().ToString(), why);
            return false;
        }

    bot->SetSelection(target->GetGUID());
    context->GetValue<Unit*>("current target")->Set(target);

    // Halt even when the attack is deferred: the in-flight spline ends on the mob itself.
    LastMovement& lastMovement = AI_VALUE(LastMovement&, "last movement");
    bool moveControlled = bot->GetMotionMaster()->GetMotionSlotType(MOTION_SLOT_CONTROLLED) != NULL_MOTION_TYPE;
    if (bot->isMoving() && lastMovement.priority < MovementPriority::MOVEMENT_COMBAT && !moveControlled)
    {
        lastMovement.clear();
        if (!Steering::Refuses(botAI))
        {
            bot->GetMotionMaster()->Clear(false);
            bot->StopMoving();
        }
    }

    if (bot->IsMounted())
    {
        bot->Dismount();
        return true;
    }

    bool result = Attack(target);
    // Awareness AS18c: a refused attack names the door's first test that refused it
    char const* why = "";
    if (!result)
        if (why = refusal(); !*why)
            why = "other";
    LOG_DEBUG("playerbots", "[New RPG] {} attack quest target {} ({}): {}{}{}", bot->GetName(), target->GetName(),
              target->GetGUID().ToString(), result ? "engaged" : "refused", result ? "" : " ", why);
    return result;
}
