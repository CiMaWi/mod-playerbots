/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaDrinkConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using DrinkRow = ConfigRow<DrinkConfig>;

// The caps of the old reads (a larger value is capped, now with a warning)
constexpr uint32 MaxMs = 120000;
constexpr uint32 MaxPct = 100;
constexpr uint32 MaxSkill = 99;    // a skill, 0-99
constexpr uint32 MaxCount = 1000;  // yards

constexpr std::array<DrinkRow, 12> DrinkRows = {{
    {"KnownFromSkill", &DrinkConfig::KnownFromSkill, 0, MaxSkill},
    {"EffortMin", &DrinkConfig::EffortMin, 0, MaxPct},
    {"PrepEffortMin", &DrinkConfig::PrepEffortMin, 0, MaxPct},
    {"PrepBelowPct", &DrinkConfig::PrepBelowPct, 0, MaxPct},
    {"PrepMinLeftMs", &DrinkConfig::PrepMinLeftMs, 0, MaxMs},
    {"SafeBelowPct", &DrinkConfig::SafeBelowPct, 0, MaxPct},
    {"SafeBelowPctHealer", &DrinkConfig::SafeBelowPctHealer, 0, MaxPct},
    {"EnemyYards", &DrinkConfig::EnemyYards, 0, MaxCount},
    {"QuietMs", &DrinkConfig::QuietMs, 0, MaxMs},
    {"PartnerMinHpPct", &DrinkConfig::PartnerMinHpPct, 0, MaxPct},
    {"BreakEnemyYards", &DrinkConfig::BreakEnemyYards, 0, MaxCount},
    {"NoDrinkLogMs", &DrinkConfig::NoDrinkLogMs, 0, MaxMs},
}};
}  // namespace

ConfigFamily<DrinkConfig> const DrinkFamily{"Playerbots.Tactics.Drink.", DrinkRows};

DrinkConfig& DrinkConfigStorage()
{
    static DrinkConfig values;
    return values;
}
