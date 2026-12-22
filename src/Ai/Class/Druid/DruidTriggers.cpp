/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DruidTriggers.h"
#include "DynamicObject.h"
#include "Player.h"
#include "Playerbots.h"
#include "ServerFacade.h"
#include "TargetValue.h"

bool MarkOfTheWildTrigger::IsActive()
{
    return BuffTrigger::IsActive() && !botAI->HasAura("gift of the wild", GetTarget());
}

bool ThornsTrigger::IsActive() { return BuffTrigger::IsActive() && !botAI->HasAura("thorns", GetTarget()); }

bool TreeFormTrigger::IsActive()
{
    return !bot->HasAura(SPELL_TREE_OF_LIFE);
}

bool HealerShouldAttackAndNotBlanketingTrigger::IsActive()
{
    if (bot->GetGroup() && bot->HasSpell(SPELL_TREE_OF_LIFE) && botAI->HasStrategy("blanketing", BOT_STATE_COMBAT))
        return false;

    return HealerShouldAttackTrigger::IsActive();
}

Unit* BlanketHotTrigger::GetTarget() { return botAI->GetUnit(AI_VALUE2(ObjectGuid, "blanket hot target", _spell)); }

bool BlanketHotTrigger::IsActive()
{
    if (!bot->GetGroup() || !botAI->HasStrategy("resto", BOT_STATE_COMBAT))
        return false;

    return GetTarget();
}

bool AquaticFormTrigger::IsActive()
{
    return !bot->IsInCombat() && !botAI->HasAura("aquatic form", bot) &&
           bot->GetLiquidData().Status == LIQUID_MAP_UNDER_WATER;
}

bool ProwlTrigger::IsActive()
{
    if (botAI->HasAura("prowl", bot) || bot->IsInCombat())
        return false;

    if (!botAI->HasSpell("prowl"))
        return false;

    uint32 const prowlId = AI_VALUE2(uint32, "spell id", "prowl");
    if (bot->HasSpellCooldown(prowlId))
        return false;

    float distance = 30.f;

    // Questing-3 QT35: the enemy the bot is about to engage, whoever chose the fight (a quest order too)
    Unit* target = AI_VALUE(Unit*, "engage target");
    if (target && !target->IsInWorld())
        return false;
    if (!target)
        return false;

    if (target && target->GetVictim())
        distance -= 10;
    if (target->isMoving() && target->GetVictim())
        distance -= 10;
    if (bot->InBattleground())
        distance += 15;
    if (bot->InArena())
        distance += 15;

    return target && ServerFacade::instance().GetDistance2d(bot, target) < distance;
}

namespace
{
constexpr uint32 SPELL_ECLIPSE_SOLAR = 48517;
constexpr uint32 SPELL_ECLIPSE_LUNAR = 48518;
// the talent's three ranks (Spell.dbc: proc chance 33, 66, 100)
constexpr uint32 SPELL_ECLIPSE_RANKS[] = {48516, 48521, 48525};
}  // namespace

bool EclipseTurnTrigger::IsActive()
{
    Value<uint32>* const last = context->GetValue<uint32>("last eclipse");
    if (bot->HasAura(SPELL_ECLIPSE_LUNAR))
        last->Set(SPELL_ECLIPSE_LUNAR);
    else if (bot->HasAura(SPELL_ECLIPSE_SOLAR))
        last->Set(SPELL_ECLIPSE_SOLAR);

    bool const afterLunar = last->Get() == SPELL_ECLIPSE_LUNAR;
    if (starfireTurn)
        return afterLunar;

    if (afterLunar)
        return false;

    for (uint32 const rank : SPELL_ECLIPSE_RANKS)
        if (bot->HasAura(rank))
            return true;

    return false;
}
