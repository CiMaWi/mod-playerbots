/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RogueTriggers.h"
#include "GenericTriggers.h"
#include "Playerbots.h"
#include "RogueFinishRules.h"
#include "ServerFacade.h"
#include "SpellAuras.h"

namespace
{
constexpr uint32 SPELL_STEALTH = 1784;
constexpr uint32 SPELL_SPRINT_RANK_1 = 2983;
constexpr uint32 SPELL_HUNGER_FOR_BLOOD = 51662;
constexpr uint32 SPELL_HUNGER_FOR_BLOOD_AURA = 63848;
// Hunger for Blood is renewed in its last 5 s (upstream's HFB_REFRESH_EARLY_MS)
constexpr int32 HUNGER_FOR_BLOOD_RENEW_MS = 5 * IN_MILLISECONDS;
}  // namespace

bool RuptureForHungerTrigger::IsActive()
{
    if (!bot->HasSpell(SPELL_HUNGER_FOR_BLOOD))
        return false;

    Aura const* hunger = bot->GetAura(SPELL_HUNGER_FOR_BLOOD_AURA, bot->GetGUID());
    if (hunger && hunger->GetDuration() > HUNGER_FOR_BLOOD_RENEW_MS)
        return false;

    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target || !target->IsAlive() || target->HasAuraState(AURA_STATE_BLEEDING))
        return false;

    return AI_VALUE2(uint8, "combo", "current target") > 0;
}

// bool AdrenalineRushTrigger::isPossible()
// {
//     return !botAI->HasAura("stealth", bot);
// }

bool UnstealthTrigger::IsActive()
{
    if (!botAI->HasAura("stealth", bot))
        return false;

    if (!AI_VALUE2(bool, "moving", "self target"))
        return false;

    if (!AI_VALUE(uint8, "attacker count"))
        return true;

    return botAI->GetMaster() &&
           ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", "group leader"), 10.0f) &&
           AI_VALUE2(bool, "moving", "group leader");
}

bool StealthTrigger::IsActive()
{
    if (bot->HasAura(SPELL_STEALTH) || bot->IsInCombat() || bot->HasSpellCooldown(SPELL_STEALTH))
        return false;

    float distance = 30.f;

    // Questing-3 QT35: the enemy the bot is about to engage, whoever chose the fight (a quest order too)
    Unit* target = AI_VALUE(Unit*, "engage target");
    if (target && !target->IsInWorld())
    {
        return false;
    }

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

bool SprintTrigger::IsPossible() { return bot->HasSpell(SPELL_SPRINT_RANK_1); }

bool SprintTrigger::IsActive()
{
    if (bot->HasSpellCooldown(SPELL_SPRINT_RANK_1))
        return false;

    float distance = botAI->GetMaster() ? 45.0f : 35.0f;
    if (botAI->HasAura("stealth", bot))
        distance -= 10;

    bool targeted = false;

    Unit* dps = AI_VALUE(Unit*, "dps target");
    Unit* enemyPlayer = AI_VALUE(Unit*, "enemy player target");

    if (enemyPlayer && !enemyPlayer->IsInWorld())
    {
        return false;
    }
    if (dps)
        targeted = (dps == AI_VALUE(Unit*, "current target"));

    if (enemyPlayer && !targeted)
        targeted = (enemyPlayer == AI_VALUE(Unit*, "current target"));

    if (!targeted)
        return false;

    if ((dps && dps->IsInCombat()) || enemyPlayer)
        distance -= 10;

    return AI_VALUE2(bool, "moving", "self target") &&
           (AI_VALUE2(bool, "moving", "dps target") || AI_VALUE2(bool, "moving", "enemy player target")) && targeted &&
           (ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", "dps target"), distance) ||
            ServerFacade::instance().IsDistanceGreaterThan(AI_VALUE2(float, "distance", "enemy player target"), distance));
}

bool TargetDiesBeforeNextPointTrigger::IsActive()
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target || !target->IsAlive() || !target->IsInWorld())
        return false;

    RogueFinishRules::Facts facts;
    facts.comboPoints = AI_VALUE2(uint8, "combo", "current target");
    if (!facts.comboPoints)
        return false;

    // The spec's builder by known spell: Mutilate, else Hemorrhage, else Sinister Strike
    uint32 builder = 0;
    for (char const* name : {"mutilate", "hemorrhage", "sinister strike"})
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
    return RogueFinishRules::DiesBeforeNextPoint(facts);
}
