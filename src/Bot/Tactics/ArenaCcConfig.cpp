/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaCcConfig.h"

#include <array>
#include <cstdint>

#include "ConfigTable.h"

namespace
{
using Row = ConfigRow<CcConfig>;

// A removed key that an old config may still set
constexpr Row RetiredRow(char const* key) { return {key, &CcConfig::Retired, 0, 0, ConfigKind::Retired}; }

// The caps of the old reads (a larger value is capped, now with a warning)
constexpr uint32 MaxMs = 120000;
constexpr uint32 MaxPct = 100;
constexpr uint32 MaxSkill = 100;  // 100: no bot below full ability
constexpr uint32 MaxSwitch = 1;

constexpr std::array<Row, 14> CcRows = {{
    {"DrAwareFromSkill", &CcConfig::CcDrAwareFromSkill, 0, MaxSkill},
    {"MinExpectedMs", &CcConfig::CcMinExpectedMs, 0, MaxMs},
    {"DrMissPctAtSkill1", &CcConfig::CcDrMissPctAtSkill1, 0, MaxPct},
    {"DrMissPctAtSkill99", &CcConfig::CcDrMissPctAtSkill99, 0, MaxPct},
    {"WrongTargetPctAtSkill1", &CcConfig::CcWrongTargetPctAtSkill1, 0, MaxPct},
    {"WrongTargetPctAtSkill99", &CcConfig::CcWrongTargetPctAtSkill99, 0, MaxPct},
    {"PatientHoldMs", &CcConfig::CcPatientHoldMs, 0, MaxMs},
    {"OpponentMemoryEnable", &CcConfig::CcOpponentMemoryEnable, 0, MaxSwitch},
    // The control chains
    RetiredRow("ChainsFromSkill"),
    RetiredRow("ChainLeadMsAtSkill1"),
    RetiredRow("ChainLeadMsAtSkill99"),
    RetiredRow("ChainEnable"),
    RetiredRow("OpponentMinEvents"),
    RetiredRow("DispelMarginMs"),
}};

constexpr std::array<Row, 10> AvoidRows = {{
    {"OwnBreakPctAtSkill1", &CcConfig::AvoidOwnBreakPctAtSkill1, 0, MaxPct},
    {"OwnBreakPctAtSkill99", &CcConfig::AvoidOwnBreakPctAtSkill99, 0, MaxPct},
    {"OwnBreakNeverFromSkill", &CcConfig::AvoidOwnBreakNeverFromSkill, 0, MaxSkill},
    // The guards of held enemies
    RetiredRow("AoeGuardEnable"),
    RetiredRow("AoeGuardMarginYards"),
    RetiredRow("DotGuardEnable"),
    RetiredRow("AoeGuardExemptClasses"),
    RetiredRow("DotGuardExemptClasses"),
    RetiredRow("PetCallOffEnable"),
    RetiredRow("ExcludeFightEnemies"),
}};
}  // namespace

ConfigFamily<CcConfig> const CcFamily{"Playerbots.Tactics.Cc.", CcRows};
ConfigFamily<CcConfig> const AvoidFamily{"Playerbots.Tactics.Avoid.", AvoidRows};

CcConfig& CcConfigStorage()
{
    static CcConfig values;
    return values;
}
