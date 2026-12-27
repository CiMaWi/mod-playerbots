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
    // The one function the attack door asks too (CF.89, I-C10): unavailable, nofight, left_alone, range, then the
    // predicate
    Unit* target = AI_VALUE(Unit*, qualifier);
    CombatTarget::Cause const cause = CombatTarget::InvalidCause(botAI, target);
    if (!cause)
        return false;

    // The enemy player target stays through the predicate's refusals while the bot perceives it (its value reads empty
    // for a hidden one, whatever refusal comes first), and every held target through a loss of line of sight (CF.110:
    // choosing and the attack door ask it, holding does not). Both only narrow the value: the door, which asks
    // neither, refuses every cause and so admits nothing the value drops
    bool enemyPlayer = false;
    if (cause.clause == CombatTarget::Clause::Predicate)
    {
        Unit* enemy = AI_VALUE(Unit*, "enemy player target");
        enemyPlayer = enemy && target == enemy && target->IsAlive();
    }

    return CombatTarget::DropsHeld(cause, enemyPlayer);
}
