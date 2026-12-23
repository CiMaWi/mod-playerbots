/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SKILLROLLRULES_H
#define PLAYERBOTS_SKILLROLLRULES_H

#include <algorithm>
#include <cmath>

#include "Define.h"

// The maths of a bot's skill roll and of percentile to skill: pure, so the offline tests run it too
namespace SkillRollRules
{
inline constexpr uint8 MinSkill = 1;
inline constexpr uint8 MaxSkill = 99;
inline constexpr uint64 SkillSeedSalt = 0x5B07A1E5C0FFEE11ULL;
inline constexpr double Pi = 3.14159265358979323846;

// splitmix64 stepping its state (the stateless hash is SplitMix64.h's): a fixed integer mix, so a guid gives the same
// skill on every build and standard library
inline uint64 SplitMix64Next(uint64& state)
{
    state += 0x9E3779B97F4A7C15ULL;
    uint64 z = state;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

// Uniform in [0, 1) from the top 53 bits
inline double Uniform(uint64& state) { return static_cast<double>(SplitMix64Next(state) >> 11) / 9007199254740992.0; }

// Percentiles stay inside (0, 1), so the inverse CDF is finite
inline constexpr double MinPercentile = 1e-15;
inline constexpr double MaxPercentile = 1.0 - 1e-15;

// Box-Muller on two seeded uniforms; std::normal_distribution differs between standard libraries
inline double RollZ(uint32 guid, uint32 version)
{
    uint64 state = ((static_cast<uint64>(guid) << 32) | version) ^ SkillSeedSalt;
    double const u1 = 1.0 - Uniform(state);  // (0, 1], so the log is finite
    double const u2 = Uniform(state);
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * Pi * u2);
}

inline uint8 ClampSkill(double value)
{
    return static_cast<uint8>(std::clamp<long>(std::lround(value), MinSkill, MaxSkill));
}

// The first roll's curve, which the migration and the default distribution keep
inline constexpr double LegacyMean = 50.0;
inline constexpr double LegacyDeviation = 15.0;

// Normal(50, 15) from the seeded (guid, version), clamped
inline uint8 Roll(uint32 guid, uint32 version)
{
    return ClampSkill(LegacyMean + LegacyDeviation * RollZ(guid, version));
}

inline double NormalCdf(double z) { return 0.5 * std::erfc(-z / std::sqrt(2.0)); }

inline double LegacyPercentile(uint32 guid)
{
    return std::clamp(NormalCdf(RollZ(guid, 1)), MinPercentile, MaxPercentile);
}

inline double InverseNormalCdf(double p)
{
    static constexpr double a[] = {-3.969683028665376e+01, 2.209460984245205e+02,  -2.759285104469687e+02,
                                   1.383577518672690e+02,  -3.066479806614716e+01, 2.506628277459239e+00};
    static constexpr double b[] = {-5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02,
                                   6.680131188771972e+01, -1.328068155288572e+01};
    static constexpr double c[] = {-7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00,
                                   -2.549732539343734e+00, 4.374664141464968e+00,  2.938163982698783e+00};
    static constexpr double d[] = {7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00,
                                   3.754408661907416e+00};
    constexpr double Low = 0.02425;

    p = std::clamp(p, MinPercentile, MaxPercentile);
    double x;
    if (p < Low || p > 1.0 - Low)
    {
        double const q = std::sqrt(-2.0 * std::log(p < Low ? p : 1.0 - p));
        x = (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) /
            ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1.0);
        if (p > 1.0 - Low)
            x = -x;
    }
    else
    {
        double const q = p - 0.5;
        double const r = q * q;
        x = (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
            (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1.0);
    }

    // Halley steps on the exact CDF bring the approximation (about 1e-9) to double precision
    for (int step = 0; step < 2; ++step)
    {
        double const e = NormalCdf(x) - p;
        double const u = e * std::sqrt(2.0 * Pi) * std::exp(x * x / 2.0);
        x -= u / (1.0 + x * u / 2.0);
    }

    return x;
}

inline uint8 SkillFromPercentile(double percentile, bool uniform, double mean, double sd, double low, double high)
{
    double const p = std::clamp(percentile, MinPercentile, MaxPercentile);
    if (uniform)
        return ClampSkill(low + p * (high - low));

    return ClampSkill(mean + sd * InverseNormalCdf(p));
}
}  // namespace SkillRollRules

#endif
