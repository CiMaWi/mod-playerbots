/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RtiTriggers.h"
#include "Playerbots.h"

bool NoRtiTrigger::IsActive()
{
    // Do not auto-react to raid icons while out of combat.
    // Out-of-combat RTI usage (explicit chat commands) is handled by chat triggers,
    // not by this generic trigger.
    if (!bot->IsInCombat())
        return false;

    Unit* target = AI_VALUE(Unit*, "rti target");
    return target == nullptr;
}
