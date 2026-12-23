/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "QuestGroupConfig.h"

#include <array>

#include "ConfigTable.h"

namespace
{
using QuestGroupRow = ConfigRow<QuestGroupConfig>;

// Every key but PersonReachYards (a value the nights tune) is listed in conf.dist: a scenario overlay sets the clocks
// to seconds. A pair bonus, a join step and a fourth step of at least 1 keep a pair below alone and each seat beyond it
// harder than the one before
constexpr std::array<QuestGroupRow, 19> QuestGroupRows = {{
    {"StayMarginPercent", &QuestGroupConfig::StayMarginPercent, 0, 50, ConfigKind::TuningListed},
    {"MaxStayMarginPercent", &QuestGroupConfig::MaxStayMarginPercent, 0, 50, ConfigKind::TuningListed},
    {"JoinStepPercent", &QuestGroupConfig::JoinStepPercent, 1, 50, ConfigKind::TuningListed},
    {"PairBonusPercent", &QuestGroupConfig::PairBonusPercent, 1, 50, ConfigKind::TuningListed},
    {"FourthStepPercent", &QuestGroupConfig::FourthStepPercent, 1, 50, ConfigKind::TuningListed},
    {"LevelGap", &QuestGroupConfig::LevelGap, 0, 10, ConfigKind::TuningListed},
    {"CloseFriendScore", &QuestGroupConfig::CloseFriendScore, 1, 1000000, ConfigKind::TuningListed},
    {"WaitSeconds", &QuestGroupConfig::WaitSeconds, 1, 3600, ConfigKind::TuningListed},
    {"AwaySeconds", &QuestGroupConfig::AwaySeconds, 1, 86400, ConfigKind::TuningListed},
    {"AskSeconds", &QuestGroupConfig::AskSeconds, 1, 604800, ConfigKind::TuningListed},
    {"EliteFillSeconds", &QuestGroupConfig::EliteFillSeconds, 1, 3600, ConfigKind::TuningListed},
    {"FitHealer", &QuestGroupConfig::FitHealer, 0, 50, ConfigKind::TuningListed},
    {"FitNewClass", &QuestGroupConfig::FitNewClass, 0, 50, ConfigKind::TuningListed},
    {"FitSameSpec", &QuestGroupConfig::FitSameSpec, 0, 50, ConfigKind::TuningListed},
    {"FreeForming", &QuestGroupConfig::FreeForming, 0, 0, ConfigKind::Test},
    {"AskYards", &QuestGroupConfig::AskYards, 5, 100, ConfigKind::TuningListed},
    {"SightSeconds", &QuestGroupConfig::SightSeconds, 1, 600, ConfigKind::TuningListed},
    {"PlanSeconds", &QuestGroupConfig::PlanSeconds, 1, 86400, ConfigKind::TuningListed},
    {"PersonReachYards", &QuestGroupConfig::PersonReachYards, 10, 500, ConfigKind::Tuning},
}};

}  // namespace

ConfigFamily<QuestGroupConfig> const QuestGroupFamily{"Playerbots.QuestGroup.", QuestGroupRows};

namespace
{
using CompanyRow = ConfigRow<CompanyConfig>;

constexpr std::array<CompanyRow, 4> CompanyRows = {{
    {"GraceSeconds", &CompanyConfig::graceSeconds, CompanyRules::GRACE_SECONDS_MIN, CompanyRules::GRACE_SECONDS_MAX,
     ConfigKind::TuningListed},
    {"HoldSeconds", &CompanyConfig::holdSeconds, CompanyRules::HOLD_SECONDS_MIN, CompanyRules::HOLD_SECONDS_MAX,
     ConfigKind::TuningListed},
    {"RaiseSeconds", &CompanyConfig::raiseSeconds, CompanyRules::RAISE_SECONDS_MIN, CompanyRules::RAISE_SECONDS_MAX,
     ConfigKind::TuningListed},
    {"KnowScore", &CompanyConfig::knowScore, CompanyRules::KNOW_SCORE_MIN, CompanyRules::KNOW_SCORE_MAX,
     ConfigKind::TuningListed},
}};
}  // namespace

ConfigFamily<CompanyConfig> const CompanyFamily{"Playerbots.Company.", CompanyRows};

CompanyConfig& CompanyConfigStorage()
{
    static CompanyConfig values;
    return values;
}

QuestGroupConfig& QuestGroupConfigStorage()
{
    static QuestGroupConfig values;
    return values;
}
