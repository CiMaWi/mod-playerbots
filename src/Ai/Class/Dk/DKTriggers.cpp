/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "DKTriggers.h"

#include <string>

#include "GenericTriggers.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "ThreatValues.h"

namespace
{
// spell_dk_death_grip refuses a player nearer than this (its CheckCast, which the cast gate does not run)
constexpr float GRIP_PLAYER_MIN_YARDS = 8.0f;

// A creature that runs from the fight: in panic, or to fetch help
bool RunsAway(Unit* unit)
{
    MovementGeneratorType const type = unit->GetMotionMaster()->GetCurrentMovementGeneratorType();
    return ThreatFleeing(unit) || type == ASSISTANCE_MOTION_TYPE;
}
}  // namespace

bool PestilenceGlyphTrigger::IsActive()
{
    if (!SpellTrigger::IsActive())
    {
        return false;
    }
    if (!bot->HasAura(63334))
    {
        return false;
    }
    Aura* blood_plague = botAI->GetAura("blood plague", GetTarget(), true, true);
    Aura* frost_fever = botAI->GetAura("frost fever", GetTarget(), true, true);
    if ((blood_plague && blood_plague->GetDuration() <= 3000) || (frost_fever && frost_fever->GetDuration() <= 3000))
    {
        return true;
    }
    return false;
}

// Based on runeSlotTypes
bool HighBloodRuneTrigger::IsActive()
{
    return bot->GetRuneCooldown(0) <= 2000 && bot->GetRuneCooldown(1) <= 2000;
}

bool HighFrostRuneTrigger::IsActive()
{
    return bot->GetRuneCooldown(4) <= 2000 && bot->GetRuneCooldown(5) <= 2000;
}

bool HighUnholyRuneTrigger::IsActive()
{
    return bot->GetRuneCooldown(2) <= 2000 && bot->GetRuneCooldown(3) <= 2000;
}

bool NoRuneTrigger::IsActive()
{
    for (uint32 i = 0; i < MAX_RUNES; ++i)
    {
        if (!bot->GetRuneCooldown(i))
            return false;
    }
    return true;
}

bool DesolationTrigger::IsActive()
{
    return bot->HasAura(66817) && BuffTrigger::IsActive();
}

bool DeathAndDecayCooldownTrigger::IsActive()
{
    uint32 spellId = AI_VALUE2(uint32, "spell id", name);
    if (!spellId)
        return true;

    return bot->GetSpellCooldownDelay(spellId) >= 2000;
}

bool ChaserOfAMemberTrigger::IsActive()
{
    Unit* const chaser = AI_VALUE2(Unit*, "relieve target", "chains of ice");
    return chaser && chaser->GetVictim() && chaser->GetVictim() != bot;
}

bool GripWantedTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;
    if (target->IsPlayer())
        return bot->GetExactDist(target) >= GRIP_PLAYER_MIN_YARDS;
    return !bot->GetGroup() || target->GetCharmerOrOwnerPlayerOrPlayerItself();
}

bool TargetGetsAwayTrigger::IsActive()
{
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (!target || bot->IsWithinMeleeRange(target))
        return false;
    // a feared enemy is held already
    bool const leaves = target->IsPlayer() || (RunsAway(target) && !target->HasAuraType(SPELL_AURA_MOD_FEAR));
    return leaves && !target->HasAuraType(SPELL_AURA_MOD_ROOT) && !target->HasAuraType(SPELL_AURA_MOD_DECREASE_SPEED);
}
