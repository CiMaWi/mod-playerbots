/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EngageTargetValue.h"

#include "NewRpgInfo.h"
#include "NewRpgSoughtTarget.h"
#include "Playerbots.h"

Unit* EngageTargetValue::Calculate()
{
    if (Unit* const player = AI_VALUE(Unit*, "enemy player target"))
        return player;
    // The held target is the status's own choice (it may be an object's guid: no unit); grind's pick is empty at a
    // field order's place (QT29), so the order's fight would otherwise open without its stealth
    if (Unit* const held = botAI->GetUnit(SoughtTarget::Held(botAI->rpgInfo)))
        if (held->IsInWorld() && held->IsAlive() && bot->IsValidAttackTarget(held))
            return held;
    if (Unit* const grind = AI_VALUE(Unit*, "grind target"))
        return grind;
    return AI_VALUE(Unit*, "dps target");
}
