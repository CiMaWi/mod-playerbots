/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PossibleTargetsValue.h"

#include "AreaDefines.h"
#include "AttackersValue.h"
#include "Awareness.h"
#include "AwarenessRules.h"
#include "CellImpl.h"
#include "DBCStructure.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "SpellAuraDefines.h"
#include "SpellAuraEffects.h"
#include "SpellMgr.h"
#include "Steering.h"
#include "Timer.h"
#include "Unit.h"
#include "WorldPvp.h"

// Level difference thresholds for attack probability
constexpr int32 EXTREME_LEVEL_DIFF = 5;  // Don't attack if enemy is this much higher
constexpr int32 HIGH_LEVEL_DIFF = 4;     // 25% chance at +/- this difference
constexpr int32 MID_LEVEL_DIFF = 3;      // 50% chance at +/- this difference
constexpr int32 LOW_LEVEL_DIFF = 2;      // 75% chance at +/- this difference

// Time window for deterministic attack decisions
constexpr uint32 ATTACK_DECISION_TIME_WINDOW = 2 * MINUTE;

// 64 bit FNV-1a hash constants
constexpr uint64_t FNV_OFFSET_BASIS = 14695981039346656037ULL;
constexpr uint64_t FNV_PRIME = 1099511628211ULL;

void PossibleTargetsValue::FindUnits(std::list<Unit*>& targets)
{
    Acore::AnyUnfriendlyUnitInObjectRangeCheck u_check(bot, bot, range);
    Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, targets, u_check);
    Cell::VisitObjects(bot, searcher, range);
}

bool PossibleTargetsValue::SeesUnit(Unit* unit)
{
    return unit->IsPlayer() ? Steering::SeesToAct(bot, unit) : NearestUnitsValue::SeesUnit(unit);
}

bool PossibleTargetsValue::AcceptUnit(Unit* unit)
{
    if (!AttackersValue::IsPossibleTarget(unit, bot, range))
        return false;

    // Level-based PvP restrictions
    if (unit->IsPlayer())
    {
        // Self-defense - always allow fighting back
        if (bot->IsInCombat() && bot->GetVictim() == unit)
            return true;  // Already fighting

        Unit* botAttacker = bot->getAttackerForHelper();
        if (botAttacker)
        {
            if (botAttacker == unit)
                return true;  // Enemy attacking

            if (botAttacker->IsPet())
            {
                Unit* petOwner = botAttacker->GetOwner();
                if (petOwner && petOwner == unit)
                    return true;  // Enemy's pet attacking
            }
        }

        // Skip restrictions in BG/Arena
        if (bot->InBattleground() || bot->InArena())
            return true;

        // Skip restrictions if in duel with this player
        if (bot->duel && bot->duel->Opponent == unit)
            return true;
    }

    // A bot begins no fight with a player on a normal realm (AW44), nor with a player's pet
    if (!WorldPvp::MayTake(botAI, unit))
        return false;

    if (unit->IsPlayer())
    {
        // World PvP (WP4, WP23): a bot that starts fights by the rules attacks another player only in a fight it is in
        // or as the enemy it entered on by enthusiasm (its colours replace the level filter below); after it left its
        // fight, not one it leaves alone (WP38a: the target list's refusal; the enemy player value's combat references
        // refuse it too; an attacker passed above)
        if (WorldPvp::StartsByRules(botAI))
            return !WorldPvp::LeftAlone(botAI, unit) &&
                   (bot->IsInCombatWith(unit) || WorldPvp::IsEnteredTarget(botAI, unit));

        // Capital cities - no restrictions
        uint32 zoneId = bot->GetZoneId();
        bool inCapitalCity = (zoneId == AREA_STORMWIND_CITY ||
                            zoneId == AREA_IRONFORGE        ||
                            zoneId == AREA_DARNASSUS        ||
                            zoneId == AREA_THE_EXODAR       ||
                            zoneId == AREA_ORGRIMMAR        ||
                            zoneId == AREA_THUNDER_BLUFF    ||
                            zoneId == AREA_UNDERCITY        ||
                            zoneId == AREA_SILVERMOON_CITY);

        if (inCapitalCity)
            return true;

        // Level difference check
        int32 levelDifference = unit->GetLevel() - bot->GetLevel();
        int32 absLevelDifference = std::abs(levelDifference);

        // Extreme difference - do not attack
        if (levelDifference >= EXTREME_LEVEL_DIFF)
            return false;

        // Calculate attack chance based on level difference
        uint32 attackChance = 100; // Default 100%: Bot and target's levels are very close

        // There's a chance a bot might gank on an extremly low target
        if ((absLevelDifference < EXTREME_LEVEL_DIFF && absLevelDifference >= HIGH_LEVEL_DIFF) ||
            levelDifference <= -EXTREME_LEVEL_DIFF)
            attackChance = 25;

        else if (absLevelDifference < HIGH_LEVEL_DIFF && absLevelDifference >= MID_LEVEL_DIFF)
            attackChance = 50;

        else if (absLevelDifference < MID_LEVEL_DIFF && absLevelDifference >= LOW_LEVEL_DIFF)
            attackChance = 75;

        // If probability check needed, use deterministic hash-based decision
        if (attackChance < 100)
        {
            // Decisions remain stable for ATTACK_DECISION_TIME_WINDOW.
            time_t timeWindow = GetEpochTime().count() / ATTACK_DECISION_TIME_WINDOW;

            // FNV-1a hash used to deterministically convert botGUID, targetGUID, and timeWindow
            // into a consistent percentage chance without needing to cache previous decisions.
            // See: http://www.isthe.com/chongo/tech/comp/fnv/
            uint64_t hash = FNV_OFFSET_BASIS;

            // Diffuse bot GUID, target GUID, and time window into the hash
            hash ^= bot->GetGUID().GetRawValue();
            hash *= FNV_PRIME;
            hash ^= unit->GetGUID().GetRawValue();
            hash *= FNV_PRIME;
            hash ^= static_cast<uint64_t>(timeWindow);
            hash *= FNV_PRIME;

            // Convert hash to 0-99 range and compare against attack chance percentage.
            // Ex: attackChance=75: hash 0-74 = attack (75%), hash 75-99 = don't attack (25%)
            return (hash % 100) < attackChance;
        }
    }

    return true;
}

// Awareness AU62b (§3.10): open-world maps read the stored picture while it is fresh by its own age, never building
// it (Steering's FreshPicture does the same); stale, unbuilt, a picture that left enemies out, or an instance -> the
// grid as before
GuidVector PictureTargetsValue::Calculate()
{
    if (AwarenessRules::Picture const* const picture = Awareness::OpenWorldPicture(botAI))
    {
        GuidVector picked;
        if (FromPicture(*picture, picked) == AwarenessRules::GridReason::None)
        {
            // Count row (PerfMonitor on): the computes the picture answered
            if (PerfMonitor::IsEnabled())
            {
                static PerformanceData* const row = sPerfMonitor.acquire(PERF_MON_TOTAL, "possible targets: picture");
                PerfMonitor::CountCall(row);
            }
            return picked;
        }
    }
    return PossibleTargetsValue::Calculate();
}

AwarenessRules::GridReason PictureTargetsValue::FromPicture(AwarenessRules::Picture const& picture, GuidVector& out)
{
    AwarenessRules::CandidateList const list = AwarenessRules::Candidates(picture);
    if (list.askGrid != AwarenessRules::GridReason::None)
        return list.askGrid;
    for (std::size_t i = 0; i < list.count; ++i)
    {
        AwarenessRules::Seen const& seen = picture.units[list.slots[i]];
        Unit* unit = ObjectAccessor::GetUnit(*bot, ObjectGuid(seen.guid));
        if (!unit || !AcceptUnit(unit))
            continue;
        // The picture's sight is the full one: a player it does not see is asked again where the bot acts by a cast
        if (ignoreLos || seen.inSight || (unit->IsPlayer() && Steering::ActsByCast(bot, unit) && SeesUnit(unit)))
            out.push_back(unit->GetGUID());
    }
    return AwarenessRules::GridReason::None;
}

void PossibleTriggersValue::FindUnits(std::list<Unit*>& targets)
{
    Acore::AnyUnfriendlyUnitInObjectRangeCheck u_check(bot, bot, range);
    Acore::UnitListSearcher<Acore::AnyUnfriendlyUnitInObjectRangeCheck> searcher(bot, targets, u_check);
    Cell::VisitObjects(bot, searcher, range);
}

bool PossibleTriggersValue::AcceptUnit(Unit* unit)
{
    if (!unit->HasUnitFlag(UNIT_FLAG_NOT_SELECTABLE))
        return false;

    Unit::AuraEffectList const& aurasPeriodicTriggerSpell =
        unit->GetAuraEffectsByType(SPELL_AURA_PERIODIC_TRIGGER_SPELL);
    Unit::AuraEffectList const& aurasPeriodicTriggerWithValueSpell =
        unit->GetAuraEffectsByType(SPELL_AURA_PERIODIC_TRIGGER_SPELL_WITH_VALUE);
    for (Unit::AuraEffectList const& list : {aurasPeriodicTriggerSpell, aurasPeriodicTriggerWithValueSpell})
    {
        for (auto i = list.begin(); i != list.end(); ++i)
        {
            AuraEffect* aurEff = *i;
            SpellInfo const* spellInfo = aurEff->GetSpellInfo();
            if (!spellInfo)
                continue;
            SpellInfo const* triggerSpellInfo =
                sSpellMgr->GetSpellInfo(spellInfo->Effects[aurEff->GetEffIndex()].TriggerSpell);
            if (!triggerSpellInfo)
                continue;
            for (int j = 0; j < MAX_SPELL_EFFECTS; j++)
            {
                if (triggerSpellInfo->Effects[j].Effect == SPELL_EFFECT_SCHOOL_DAMAGE)
                    return true;
            }
        }
    }
    return false;
}
