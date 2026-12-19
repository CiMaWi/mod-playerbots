/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CureTriggers.h"
#include "DispelFacts.h"
#include "GroupClaimsBot.h"
#include "Playerbots.h"
#include "WorldBuffAction.h"

bool NeedCureTrigger::IsActive()
{
    Unit* target = GetTarget();
    return target && target->IsInWorld() && botAI->HasAuraToDispel(target, dispelType);
}

bool TargetAuraDispelTrigger::IsActive()
{
    Unit* target = GetTarget();
    return target && target->IsInWorld() &&
           DispelFacts::WorstTier(botAI, target, dispelType) != DispelRules::Tier::None &&
           !GroupClaims::SeenDispel(botAI, target, dispelType);
}

Value<Unit*>* PartyMemberNeedCureTrigger::GetTargetValue()
{
    if (!pick)
        pick = context->GetValue<Unit*>("party member to dispel", std::to_string(dispelType) + " " + spell);
    return pick;
}

bool PartyMemberNeedCureTrigger::IsActive()
{
    Unit* target = GetTarget();
    return target && target->IsInWorld() && !GroupClaims::SeenDispel(botAI, target, dispelType);
}

bool NeedWorldBuffTrigger::IsActive() { return !WorldBuffAction::NeedWorldBuffs(bot).empty(); }
