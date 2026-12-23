/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "CureTriggers.h"

#include "DispelFacts.h"
#include "GroupClaimsBot.h"
#include "PartyMemberToDispel.h"
#include "Playerbots.h"
#include "SpellMgr.h"
#include "WorldBuffAction.h"

bool NeedCureTrigger::IsActive()
{
    Unit* target = GetTarget();
    return target && target->IsInWorld() && botAI->HasAuraToDispel(target, dispelType);
}

bool NeedCureTrigger::Claimed()
{
    Unit* target = GetTarget();
    return target && GroupClaims::SeenDispel(botAI, target, dispelType);
}

bool TargetAuraDispelTrigger::IsActive()
{
    Unit* target = GetTarget();
    if (!target || !target->IsInWorld())
        return false;
    SpellInfo const* const cast = sSpellMgr->GetSpellInfo(AI_VALUE2(uint32, "spell id", spell));
    return DispelFacts::Due(botAI, DispelFacts::WorstTier(botAI, target, dispelType, cast));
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
    if (!target || !target->IsInWorld())
        return false;
    PartyMemberToDispel* const value = dynamic_cast<PartyMemberToDispel*>(GetTargetValue());
    return !value || DispelFacts::Due(botAI, value->PickRank().tier);
}

bool NeedWorldBuffTrigger::IsActive() { return !WorldBuffAction::NeedWorldBuffs(bot).empty(); }
