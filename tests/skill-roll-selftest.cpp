/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the skill roll's maths (src/Bot/SkillRollRules.h): today's skills under the default, the order
// across distributions, the migration and the inverse CDF. Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "SkillRollRules.h"

using SkillRollRules::InverseNormalCdf;
using SkillRollRules::LegacyPercentile;
using SkillRollRules::MaxSkill;
using SkillRollRules::MinSkill;
using SkillRollRules::NormalCdf;
using SkillRollRules::Roll;
using SkillRollRules::SkillFromPercentile;

namespace
{
constexpr double SkillMean = SkillRollRules::LegacyMean;
constexpr double SkillDeviation = SkillRollRules::LegacyDeviation;

uint32 checks = 0;
uint32 failures = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;

    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
}
}  // namespace

int main()
{
    // 1. Today's skills: the default (normal 50/15) maps a bot's percentile to exactly its old first roll
    constexpr uint32 Sample = 20000;
    uint32 differ = 0;
    for (uint32 guid = 1; guid <= Sample; ++guid)
        differ += SkillFromPercentile(LegacyPercentile(guid), false, 50.0, 15.0, 1.0, 99.0) != Roll(guid, 1) ? 1 : 0;

    Check(differ == 0, std::format("normal 50/15 gives Roll(guid, 1) for guids 1-{} ({} differ)", Sample, differ));

    // 2. The order: sorted by percentile, the skills never fall under any distribution
    std::vector<std::pair<double, uint32>> ranked;
    ranked.reserve(Sample);
    for (uint32 guid = 1; guid <= Sample; ++guid)
        ranked.emplace_back(LegacyPercentile(guid), guid);

    std::sort(ranked.begin(), ranked.end());
    struct Shape
    {
        char const* Name;
        bool Uniform;
        double Mean;
        double Sd;
        double Low;
        double High;
    };
    std::array<Shape, 5> const shapes{{{"normal 50/15", false, 50.0, 15.0, 1.0, 99.0},
                                       {"normal 60/5", false, 60.0, 5.0, 1.0, 99.0},
                                       {"normal 50/40", false, 50.0, 40.0, 1.0, 99.0},
                                       {"uniform 1-99", true, 50.0, 15.0, 1.0, 99.0},
                                       {"uniform 30-70", true, 50.0, 15.0, 30.0, 70.0}}};
    for (Shape const& shape : shapes)
    {
        uint32 inversions = 0;
        uint8 previous = MinSkill;
        for (auto const& entry : ranked)
        {
            uint8 const skill =
                SkillFromPercentile(entry.first, shape.Uniform, shape.Mean, shape.Sd, shape.Low, shape.High);
            inversions += skill < previous ? 1 : 0;
            previous = skill;
        }

        Check(inversions == 0,
              std::format("{}: the skills keep the percentile order ({} inversions)", shape.Name, inversions));
    }

    // Uniform 1-99 spreads evenly: p 0.1 and 0.9 land near skill 11 and 89
    uint32 const tenth = SkillFromPercentile(0.1, true, 50.0, 15.0, 1.0, 99.0);
    uint32 const ninth = SkillFromPercentile(0.9, true, 50.0, 15.0, 1.0, 99.0);
    Check(tenth >= 10 && tenth <= 12 && ninth >= 88 && ninth <= 90,
          std::format("uniform 1-99: p 0.1 -> {}, p 0.9 -> {}", tenth, ninth));

    // 3. The migration: a skill's percentile under the old curve maps back to the same skill
    uint32 back = 0;
    for (uint32 skill = MinSkill; skill <= MaxSkill; ++skill)
    {
        double const p = std::clamp(NormalCdf((skill - SkillMean) / SkillDeviation), 1e-6, 1.0 - 1e-6);
        back += SkillFromPercentile(p, false, 50.0, 15.0, 1.0, 99.0) == skill ? 1 : 0;
    }

    Check(back == MaxSkill - MinSkill + 1, std::format("migration maps {} of 99 skills back to themselves", back));

    // 4. The inverse CDF is the CDF's inverse
    double worst = 0.0;
    for (int step = -600; step <= 600; ++step)
    {
        double const z = step / 100.0;
        worst = std::max(worst, std::abs(InverseNormalCdf(NormalCdf(z)) - z));
    }

    Check(worst < 1e-8, std::format("InverseNormalCdf(NormalCdf(z)) = z within {:.2e} for z in -6..6", worst));
    std::printf("skill-roll: %u passed, %u failed\n", checks - failures, failures);
    return failures ? 1 : 0;
}
