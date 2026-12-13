/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "InvalidTargetValue.h"

#include "CombatTarget.h"
#include "Playerbots.h"
#include "Unit.h"

bool InvalidTargetValue::Calculate()
{
    // The one function the attack door asks too (CF.89, I-C10): unavailable, nofight, left_alone, then the predicate
    Unit* target = AI_VALUE(Unit*, qualifier);
    CombatTarget::Cause const cause = CombatTarget::InvalidCause(botAI, target);
    if (!cause)
        return false;

    // The enemy player target stays through the predicate's refusals. It only narrows the value: the door, which does
    // not ask it, refuses more and so drops nothing
    if (cause.clause == CombatTarget::Clause::Predicate)
    {
        Unit* enemy = AI_VALUE(Unit*, "enemy player target");
        if (enemy && target == enemy && target->IsAlive())
            return false;
    }

    return true;
}
