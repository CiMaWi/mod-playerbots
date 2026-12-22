/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "PossibleTargetsValue.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <string>

#include "AreaDefines.h"
#include "AttackersValue.h"
#include "Awareness.h"
#include "AwarenessRules.h"
#include "CellImpl.h"
#include "DBCStructure.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Log.h"
#include "Map.h"
#include "ObjectAccessor.h"
#include "PerfMonitor.h"
#include "Playerbots.h"
#include "SharedDefines.h"
#include "SpellAuraDefines.h"
#include "SpellAuraEffects.h"
#include "SpellMgr.h"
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
            time_t timeWindow = time(nullptr) / ATTACK_DECISION_TIME_WINDOW;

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

namespace
{
// AU62a's compare (PerfMonitor on; it goes at AU62b): why a unit is in one list and not the other
enum class ShadowCause : std::uint8_t
{
    Age,
    Admission,
    Sight,
    Range,
    Other,
    Count
};

constexpr std::size_t SHADOW_CAUSES = static_cast<std::size_t>(ShadowCause::Count);
constexpr char const* SHADOW_WORDS[SHADOW_CAUSES] = {"age", "admission", "sight", "range", "other"};
// The picture's reach, Awareness.cpp's SIGHT_YARDS: a 2D distance, where the grid measures 3D with both reaches
constexpr float PICTURE_SIGHT_YARDS = 100.0f;
// The first lines per cause and server run that reach the log; the counts go on in the rows
constexpr std::uint32_t SHADOW_LINES = 5;
std::array<std::atomic<std::uint32_t>, SHADOW_CAUSES> shadowLines{};

struct ShadowRows
{
    PerformanceData* timed = nullptr;
    PerformanceData* compared = nullptr;
    PerformanceData* same = nullptr;
    PerformanceData* stale = nullptr;
    PerformanceData* unbuilt = nullptr;
    PerformanceData* instance = nullptr;
    PerformanceData* cap = nullptr;
    PerformanceData* player = nullptr;
    std::array<PerformanceData*, SHADOW_CAUSES> causes{};
};

ShadowRows const& Rows()
{
    static ShadowRows const rows = []()
    {
        auto const row = [](char const* word)
        { return sPerfMonitor.acquire(PERF_MON_TOTAL, std::string("Candidates shadow: ") + word); };
        ShadowRows made;
        made.timed = sPerfMonitor.acquire(PERF_MON_TOTAL, "Candidates shadow");
        made.compared = row("compared");
        made.same = row("same");
        made.stale = row("stale");
        made.unbuilt = row("unbuilt");
        made.instance = row("instance");
        made.cap = row("cap");
        made.player = row("player");
        for (std::size_t i = 0; i < SHADOW_CAUSES; ++i)
            made.causes[i] = row(SHADOW_WORDS[i]);
        return made;
    }();
    return rows;
}

// What the picture's admission (Awareness.cpp, Offer) refuses this unit now
bool PictureRefuses(Player* bot, Unit* unit)
{
    Creature* creature = unit->ToCreature();
    return !unit->InSamePhase(bot) || (creature && creature->IsTrigger()) ||
           unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE) || unit->HasUnitFlag(UNIT_FLAG_NON_ATTACKABLE_2) ||
           (unit->IsCritter() && !unit->IsInCombat()) ||
           !(bot->IsAlive() ? bot->CanSeeOrDetect(unit) : bot->CanSeeOrDetect(unit, false, true));
}
}  // namespace

GuidVector PictureTargetsValue::Calculate()
{
    GuidVector grid = PossibleTargetsValue::Calculate();
    if (PerfMonitor::IsEnabled())
        CompareWithPicture(grid);
    return grid;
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
        if (unit && AcceptUnit(unit) && (ignoreLos || seen.inSight))
            out.push_back(unit->GetGUID());
    }
    return AwarenessRules::GridReason::None;
}

// I2: it writes no value, reads the stored picture as it is (no Look, so no fresher picture than the bot has) and
// sets nothing but its rows and its first lines
void PictureTargetsValue::CompareWithPicture(GuidVector const& grid)
{
    ShadowRows const& rows = Rows();
    PerfMonitorScope scope(rows.timed);
    if (bot->GetMap()->Instanceable())
    {
        PerfMonitor::CountCall(rows.instance);
        return;
    }
    Awareness::Store const* store = botAI->awareness.get();
    if (!store || !store->built)
    {
        PerfMonitor::CountCall(rows.unbuilt);
        return;
    }
    // Fresh as Read judges it for this bot (Awareness.cpp): a fight or a dead bot needs the younger picture
    std::uint32_t const ageMs = getMSTimeDiff(store->picture.builtMs, getMSTime());
    if (!AwarenessRules::IsFresh(ageMs, bot->IsInCombat() || !bot->IsAlive()))
    {
        PerfMonitor::CountCall(rows.stale);
        return;
    }
    GuidVector picked;
    AwarenessRules::GridReason const reason = FromPicture(store->picture, picked);
    if (reason != AwarenessRules::GridReason::None)
    {
        PerfMonitor::CountCall(reason == AwarenessRules::GridReason::Cap ? rows.cap : rows.player);
        return;
    }
    PerfMonitor::CountCall(rows.compared);
    AwarenessRules::Picture const& picture = store->picture;
    bool same = true;
    auto const differ = [&](ObjectGuid guid, bool inGrid)
    {
        same = false;
        Unit* unit = ObjectAccessor::GetUnit(*bot, guid);
        std::uint64_t const raw = guid.GetRawValue();
        AwarenessRules::Seen const* seen = nullptr;
        for (std::size_t i = 0; i < picture.count && !seen; ++i)
            if (picture.units[i].guid == raw)
                seen = &picture.units[i];
        ShadowCause cause = ShadowCause::Age;
        if (!unit)
            cause = ShadowCause::Age;
        else if (inGrid)
        {
            if (!seen && unit->GetExactDist2d(bot) > PICTURE_SIGHT_YARDS)
                cause = ShadowCause::Range;
            else if (!seen && PictureRefuses(bot, unit))
                cause = ShadowCause::Admission;
            else if (seen && !seen->inSight)
                cause = ShadowCause::Sight;
        }
        else if (!bot->IsWithinLOSInMap(unit))
            cause = ShadowCause::Sight;
        else if (!bot->IsWithinDistInMap(unit, range))
            cause = ShadowCause::Range;
        else if (!unit->IsFriendlyTo(bot) && unit->IsAlive() && !unit->IsCritter())
            cause = ShadowCause::Other;
        std::size_t const index = static_cast<std::size_t>(cause);
        PerfMonitor::CountCall(rows.causes[index]);
        if (shadowLines[index].fetch_add(1, std::memory_order_relaxed) >= SHADOW_LINES)
            return;
        LOG_INFO(
            "playerbots",
            "Candidates shadow: {} bot {} unit {} entry {} only in the {} list, 2D {:.1f} yd, 3D {:.1f} yd, picture "
            "age {} ms, in the picture {}, inSight {}, sight now {}",
            SHADOW_WORDS[index], bot->GetName(), raw, unit ? unit->GetEntry() : 0, inGrid ? "grid" : "picture",
            unit ? unit->GetExactDist2d(bot) : -1.0f, unit ? unit->GetExactDist(bot) : -1.0f, ageMs,
            seen ? "yes" : "no", seen ? (seen->inSight ? "yes" : "no") : "-",
            unit ? (bot->IsWithinLOSInMap(unit) ? "yes" : "no") : "-");
    };
    for (ObjectGuid const& guid : grid)
        if (std::find(picked.begin(), picked.end(), guid) == picked.end())
            differ(guid, true);
    for (ObjectGuid const& guid : picked)
        if (std::find(grid.begin(), grid.end(), guid) == grid.end())
            differ(guid, false);
    if (same)
        PerfMonitor::CountCall(rows.same);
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
