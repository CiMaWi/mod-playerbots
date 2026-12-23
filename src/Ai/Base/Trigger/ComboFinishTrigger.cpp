/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ComboFinishTrigger.h"

#include "ComboFinishRules.h"
#include "Playerbots.h"
#include "SpellMgr.h"
#include "World.h"

bool ComboFinishTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target || !target->IsAlive() || !target->IsInWorld())
        return false;

    ComboFinishRules::Facts facts;
    facts.comboPoints = AI_VALUE2(uint8, "combo", "current target");
    if (!facts.comboPoints)
        return false;

    // The class's builder: the first of the list the bot knows
    uint32 builder = 0;
    for (char const* name : builders)
        if ((builder = AI_VALUE2(uint32, "spell id", name)))
            break;
    SpellInfo const* info = builder ? sSpellMgr->GetSpellInfo(builder) : nullptr;
    if (!info)
        return false;

    facts.targetHealth = static_cast<float>(target->GetHealth());
    facts.groupDps = AI_VALUE(float, "estimated group dps");
    facts.energy = static_cast<float>(bot->GetPower(POWER_ENERGY));
    facts.builderCost = static_cast<float>(std::max(0, info->CalcPowerCost(bot, info->GetSchoolMask())));
    // The core's income (Player::Regenerate): 10 per second plus the regen modifiers, times the energy rate
    facts.energyPerSecond =
        (10.0f + bot->GetFloatValue(UNIT_FIELD_POWER_REGEN_FLAT_MODIFIER + AsUnderlyingType(POWER_ENERGY))) *
        sWorld->getRate(RATE_POWER_ENERGY);
    return ComboFinishRules::DiesBeforeNextPoint(facts);
}
