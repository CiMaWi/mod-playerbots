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

// The keys of the removed tactics Interrupt and FocusTarget
constexpr std::array<Row, 41> RetiredInterruptRows = {{
    RetiredRow("Enable"),
    RetiredRow("Scope"),
    RetiredRow("KnownFromSkill"),
    RetiredRow("UseChanceAtSkill1"),
    RetiredRow("UseChanceAtSkill99"),
    RetiredRow("HealSharePctAtSkill1"),
    RetiredRow("HealSharePctAtSkill99"),
    RetiredRow("DamageSharePct"),
    RetiredRow("CcSharePct"),
    RetiredRow("MaxSharePct"),
    RetiredRow("SigmaPctAtSkill1"),
    RetiredRow("SigmaPctAtSkill99"),
    RetiredRow("UrgentHpPct"),
    RetiredRow("CancelSharePct"),
    RetiredRow("CancelMinCasts"),
    RetiredRow("PatienceSharePct"),
    RetiredRow("HoldForHealer"),
    RetiredRow("HealerCacheMs"),
    RetiredRow("UsePctAtSkill1"),
    RetiredRow("UsePctAtSkill99"),
    RetiredRow("AttentionMsAtSkill1"),
    RetiredRow("AttentionMsAtSkill99"),
    RetiredRow("HoldPolicy"),
    RetiredRow("HoldKnowPctAtKnowledge1"),
    RetiredRow("HoldKnowPctAtKnowledge99"),
    RetiredRow("HoldAssumedCastMs"),
    RetiredRow("HoldInstantSeenMs"),
    RetiredRow("HoldHpHighPct"),
    RetiredRow("HoldHpLowPct"),
    RetiredRow("HoldRecentCastHealMs"),
    RetiredRow("HoldRecentHpShiftPct"),
    RetiredRow("HoldInstantCoverPct"),
    RetiredRow("HoldWindowMarginMs"),
    RetiredRow("HoldMotivationPctAtKnowledge1"),
    RetiredRow("HoldMotivationPctAtKnowledge99"),
    RetiredRow("HoldMsAtPatience0"),
    RetiredRow("HoldMsAtPatience100"),
    RetiredRow("HoldResetMs"),
    RetiredRow("HoldTrendHorizonMs"),
    RetiredRow("HoldTrendPctAtKnowledge1"),
    RetiredRow("HoldTrendPctAtKnowledge99"),
}};

// The gate of the removed tactic Dispel
constexpr std::array<Row, 5> RetiredDispelRows = {{
    RetiredRow("Enable"),
    RetiredRow("Scope"),
    RetiredRow("KnownFromSkill"),
    RetiredRow("UseChanceAtSkill1"),
    RetiredRow("UseChanceAtSkill99"),
}};

constexpr std::array<Row, 8> RetiredFocusTargetRows = {{
    RetiredRow("Enable"),
    RetiredRow("Scope"),
    RetiredRow("KnownFromSkill"),
    RetiredRow("UseChanceAtSkill1"),
    RetiredRow("UseChanceAtSkill99"),
    RetiredRow("MoonPctAtTeamwork1"),
    RetiredRow("MoonPctAtTeamwork99"),
    RetiredRow("KickBonus"),
}};
}  // namespace

ConfigFamily<FocusConfig> const RetiredHoldFamily{"Playerbots.Tactics.Hold.", RetiredHoldRows};
ConfigFamily<FocusConfig> const RetiredPlanFamily{"Playerbots.Tactics.Plan.", RetiredPlanRows};
ConfigFamily<FocusConfig> const RetiredFocusFamily{"Playerbots.Tactics.Focus.", RetiredFocusRows};
ConfigFamily<FocusConfig> const RetiredDispelFamily{"Playerbots.Tactics.Dispel.", RetiredDispelRows};
ConfigFamily<FocusConfig> const RetiredInterruptFamily{"Playerbots.Tactics.Interrupt.", RetiredInterruptRows};
ConfigFamily<FocusConfig> const RetiredFocusTargetFamily{"Playerbots.Tactics.FocusTarget.", RetiredFocusTargetRows};

FocusConfig& FocusConfigStorage()
{
    static FocusConfig values;
    return values;
}
