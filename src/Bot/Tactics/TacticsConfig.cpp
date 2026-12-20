/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <array>
#include <string>

#include "ConfigTable.h"
#include "TacticIds.h"

namespace
{
using SettingsRow = ConfigRow<TacticSettings>;

constexpr uint32 MaxPercent = 100;

// The five rows of every tactic: Enable and Scope are retired (CF.335: the test constraint row `tactics` switches a
// tactic on, its definition's DefaultScope says where), the skill gate's values are tuning values
constexpr std::array<SettingsRow, 5> TacticRows = {{
    {"Enable", &TacticSettings::Retired, 0, 0, ConfigKind::Retired},
    {"Scope", &TacticSettings::Retired, 0, 0, ConfigKind::Retired},
    {"KnownFromSkill", &TacticSettings::KnownFromSkill, 0, MaxPercent},
    {"UseChanceAtSkill1", &TacticSettings::UseChanceAtSkill1, 0, MaxPercent},
    {"UseChanceAtSkill99", &TacticSettings::UseChanceAtSkill99, 0, MaxPercent},
}};

// The prefixes, defaults and families, built once from TACTIC_DEFINITIONS (the families point into them)
struct TacticFamilies
{
    std::array<std::string, TACTIC_COUNT> Prefixes;
    std::array<TacticSettings, TACTIC_COUNT> Defaults;
    std::array<ConfigFamily<TacticSettings>, TACTIC_COUNT> Families;

    TacticFamilies()
    {
        for (uint32 index = 0; index < TACTIC_COUNT; ++index)
        {
            Prefixes[index] = std::string("Playerbots.Tactics.") + TACTIC_DEFINITIONS[index].ConfigName + ".";
            Families[index].Prefix = Prefixes[index].c_str();
            Families[index].Rows = TacticRows;
            Families[index].Defaults = &Defaults[index];
        }
    }
};
}  // namespace

ConfigFamily<TacticSettings> const& TacticSettingsFamily(uint32 index)
{
    static TacticFamilies const families;
    return families.Families[index];
}

TacticsConfig& TacticsConfigStorage()
{
    static TacticsConfig values;
    return values;
}
