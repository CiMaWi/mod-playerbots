/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PaladinTriggers.h"
#include "GenericBuffUtils.h"
#include "PaladinHelper.h"
#include "Playerbots.h"

bool CrusaderAuraTrigger::IsActive()
{
    Unit* target = GetTarget();
    return AI_VALUE2(bool, "mounted", "self target") && !botAI->HasAura("crusader aura", target);
}

bool HandOfFreedomOnPartyTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (!target)
        return false;

    if (bot->GetExactDist2dSq(target->GetPositionX(), target->GetPositionY()) > 30.0f * 30.0f)
        return false;

    if (!botAI->CanCastSpell("hand of freedom", target))
        return false;

    return !ai::paladin::HasAnyPaladinHandFromCaster(target, bot) && botAI->IsMovementImpaired(target);
}

ExorcismByHandTrigger::ExorcismByHandTrigger(PlayerbotAI* botAI)
    : OutOfRangeTrigger(botAI, "exorcism by hand", sPlayerbotAIConfig.MeleeDistance)
{
}

bool ExorcismByHandTrigger::IsActive()
{
    // both ranks of The Art of War
    uint8 const spec = bot->GetActiveSpec();
    return (!bot->HasTalent(53486, spec) && !bot->HasTalent(53488, spec)) || OutOfRangeTrigger::IsActive();
}

bool NotSensingUndeadTrigger::IsActive()
{
    return !botAI->HasAura("sense undead", bot);
}
