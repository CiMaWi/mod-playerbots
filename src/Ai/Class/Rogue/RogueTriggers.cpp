/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RogueTriggers.h"

#include <algorithm>

#include "Battleground.h"
#include "GenericTriggers.h"
#include "Playerbots.h"
#include "RogueOpeningRules.h"
#include "ServerFacade.h"
#include "SpellAuras.h"

namespace
{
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

bool OpeningStunTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    return target && target->IsPlayer() && target->GetDiminishing(DIMINISHING_OPENING_STUN) < DIMINISHING_LEVEL_3;
}

bool SecondOpeningTrigger::IsActive()
{
    if (!rogue::OpensAgain(bot->GetHealthPct(), true))
        return false;
    return std::ranges::any_of(bot->getAttackers(), [](Unit const* attacker) { return attacker->IsPlayer(); });
}

bool WeaponToTakeTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    Player const* const enemy = target ? target->ToPlayer() : nullptr;
    if (!enemy || !rogue::LivesByWeapon(enemy->getClass()) || enemy->HasUnitState(UNIT_STATE_STUNNED))
        return false;
    Unit* const victim = enemy->GetVictim();
    return victim && enemy->HasUnitState(UNIT_STATE_MELEE_ATTACKING) && enemy->IsWithinMeleeRange(victim);
}

bool GatesOpenSoonTrigger::IsActive()
{
    if (!bot->InArena() || bot->HasStealthAura())
        return false;
    Battleground const* const arena = bot->GetBattleground();
    return arena && arena->GetStatus() == STATUS_WAIT_JOIN &&
           arena->GetStartDelayTime() < rogue::STEALTH_BEFORE_GATES_MS;
}
