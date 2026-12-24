/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ArenaFocusConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using Row = ConfigRow<FocusConfig>;

// The caps of the old reads (a larger value is capped, now with a warning)
constexpr uint32 MaxPct = 100;
constexpr uint32 MaxMargin = 255;

constexpr Row RetiredRow(char const* key) { return {key, &FocusConfig::Retired, 0, 0, ConfigKind::Retired}; }

// The keys of the removed tactics Hold and Plan: the skill gate of each, the numbers of Hold and those of the plan
// (Playerbots.Tactics.Focus.*)
constexpr std::array<Row, 18> RetiredHoldRows = {{
    RetiredRow("Enable"),
    RetiredRow("Scope"),
    RetiredRow("KnownFromSkill"),
    RetiredRow("UseChanceAtSkill1"),
    RetiredRow("UseChanceAtSkill99"),
    RetiredRow("HoldMsAtSkill1"),
    RetiredRow("HoldMsAtSkill99"),
    RetiredRow("HysteresisPctAtSkill1"),
    RetiredRow("HysteresisPctAtSkill99"),
    RetiredRow("ExecPctAtSkill1"),
    RetiredRow("ExecPctAtSkill99"),
    RetiredRow("ExecChanceAtSkill1"),
    RetiredRow("ExecChanceAtSkill99"),
    RetiredRow("FollowChanceAtSkill1"),
    RetiredRow("FollowChanceAtSkill99"),
    RetiredRow("FollowDelayMsAtSkill1"),
    RetiredRow("FollowDelayMsAtSkill99"),
    RetiredRow("LosLostMs"),
}};

constexpr std::array<Row, 5> RetiredPlanRows = {{
    RetiredRow("Enable"),
    RetiredRow("Scope"),
    RetiredRow("KnownFromSkill"),
    RetiredRow("UseChanceAtSkill1"),
    RetiredRow("UseChanceAtSkill99"),
}};

constexpr std::array<Row, 22> RetiredFocusRows = {{
    RetiredRow("PlanIntervalMsAtSkill1"),
    RetiredRow("PlanIntervalMsAtSkill99"),
    RetiredRow("HoldMsAtSkill1"),
    RetiredRow("HoldMsAtSkill99"),
    RetiredRow("HysteresisPctAtSkill1"),
    RetiredRow("HysteresisPctAtSkill99"),
    RetiredRow("ExecPctAtSkill1"),
    RetiredRow("ExecPctAtSkill99"),
    RetiredRow("ExecChanceAtSkill1"),
    RetiredRow("ExecChanceAtSkill99"),
    RetiredRow("RemarkDelayMsAtSkill1"),
    RetiredRow("RemarkDelayMsAtSkill99"),
    RetiredRow("StrongMarginAtSkill1"),
    RetiredRow("StrongMarginAtSkill99"),
    RetiredRow("MinRemarkSeconds"),
    RetiredRow("HumanMarkRespectSeconds"),
    RetiredRow("LosLostMs"),
    RetiredRow("DefensiveSwapPct"),
    RetiredRow("AddonKnowledgeFromSkill"),
    RetiredRow("MoonMode"),
    RetiredRow("MoonGraceMs"),
    RetiredRow("MoonRetryMs"),
}};

constexpr std::array<Row, 3> FocusTargetRows = {{
    {"MoonPctAtTeamwork1", &FocusConfig::FocusTargetMoonPctAtTeamwork1, 0, MaxPct},
    {"MoonPctAtTeamwork99", &FocusConfig::FocusTargetMoonPctAtTeamwork99, 0, MaxPct},
    {"KickBonus", &FocusConfig::FocusTargetKickBonus, 0, MaxMargin},
}};
}  // namespace

ConfigFamily<FocusConfig> const RetiredHoldFamily{"Playerbots.Tactics.Hold.", RetiredHoldRows};
ConfigFamily<FocusConfig> const RetiredPlanFamily{"Playerbots.Tactics.Plan.", RetiredPlanRows};
ConfigFamily<FocusConfig> const RetiredFocusFamily{"Playerbots.Tactics.Focus.", RetiredFocusRows};
ConfigFamily<FocusConfig> const FocusTargetFamily{"Playerbots.Tactics.FocusTarget.", FocusTargetRows};

FocusConfig& FocusConfigStorage()
{
    static FocusConfig values;
    return values;
}
