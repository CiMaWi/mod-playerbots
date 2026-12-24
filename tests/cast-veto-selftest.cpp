/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the cast veto (src/Ai/Base/Strategy/CastVetoRules.h, combat-foundation CF.82, I-C7): a hard
// cast longer than the target's expected life is vetoed; a bot alone, a channel and an area at a place are not; the
// value is exactly 0 or 1. Exit code 1 on a failed check.
#include <cstdint>
#include <iostream>
#include <string>

#include "CastVetoRules.h"
#include "LifeRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

// The life by the others' damage, as the multiplier asks it
float Life(std::uint64_t health, float othersDps)
{
    return LifeRules::Seconds(static_cast<float>(health), othersDps, false, false, 1);
}
}  // namespace

int main()
{
    using CastVeto::Value;
    using CastVeto::Vetoes;

    // 1000 health, others 500 dps: 2 s to live
    Check(Vetoes(2500, false, false, Life(1000, 500.0f)), "a 2.5 s cast at a target with 2 s to live is vetoed");
    Check(!Vetoes(1500, false, false, Life(1000, 500.0f)), "a 1.5 s cast at a target with 2 s to live plays");
    Check(!Vetoes(2000, false, false, Life(1000, 500.0f)), "a cast landing as the target dies plays (not above)");
    Check(!Vetoes(0, false, false, Life(10, 5000.0f)), "an instant is never vetoed");
    Check(!Vetoes(3000, false, false, Life(10, 0.0f)), "others' damage 0 (the bot alone) vetoes nothing");
    Check(!Vetoes(3000, false, false, Life(10, -50.0f)), "an estimate below the bot's own share vetoes nothing");
    Check(!Vetoes(3000, true, false, Life(10, 5000.0f)), "a channel is not vetoed");
    Check(!Vetoes(3000, false, true, Life(10, 5000.0f)), "an area at a place is not vetoed");
    Check(Vetoes(1, false, false, Life(0, 1.0f)), "a target with no health left vetoes any hard cast");

    // The value: exactly 0 or 1 (R4: no fraction)
    Check(Value(true) == 0.0f && Value(false) == 1.0f, "the value is 0 or 1");

    // I-C7 over a grid: a vetoed cast lands after the expected death; a played one does not, or is exempt
    std::uint32_t const casts[] = {0, 500, 1000, 1500, 2000, 2500, 3000, 3500, 10000};
    std::uint64_t const healths[] = {0, 1, 100, 1000, 5000, 100000};
    float const dpss[] = {-10.0f, 0.0f, 1.0f, 50.0f, 500.0f, 5000.0f};
    for (std::uint32_t const castMs : casts)
        for (std::uint64_t const health : healths)
            for (float const dps : dpss)
                for (int kind = 0; kind < 3; ++kind)
                {
                    bool const channel = kind == 1;
                    bool const area = kind == 2;
                    bool const vetoed = Vetoes(castMs, channel, area, Life(health, dps));
                    float const value = Value(vetoed);
                    Check(value == 0.0f || value == 1.0f, "I-C7: value 0 or 1");
                    if (channel || area || castMs == 0 || dps <= 0.0f)
                        Check(!vetoed, "I-C7: channel, area, instant or no others' damage never vetoed");
                    else
                        Check(vetoed == (static_cast<float>(castMs) > 1000.0f * static_cast<float>(health) / dps),
                              "I-C7: vetoed exactly when the cast lands after the expected death");
                }

    std::cout << "cast-veto selftest: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
