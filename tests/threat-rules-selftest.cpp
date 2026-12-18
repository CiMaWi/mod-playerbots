/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the threat percentage (src/Ai/Base/Value/ThreatRules.h, combat-foundation CFM15): the four
// combinations of tank and bot threat (a tank without threat is never divided by), no tank, a fleeing target and
// the upper bound of the result.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Value tests/threat-rules-selftest.cpp

#include <cstdio>

#include "ThreatRules.h"

namespace
{
using namespace ThreatRules;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAILED: %s\n", what);
}

// Without a living tank ThreatValue passes this as the tank's threat
constexpr float NO_TANK_THREAT = -1.0f;

void TestTankWithoutThreat()
{
    Check(Percent(0.0f, 0.0f, true, true, false) == ABOVE_TANK, "neither has threat, in combat: wait for the tank");
    Check(Percent(0.0f, 0.0f, true, false, false) == 0, "neither has threat, out of combat: nothing to hold back");
    Check(Percent(40.0f, 0.0f, true, true, false) == ABOVE_TANK, "only the bot has threat, in combat: above");
    Check(Percent(40.0f, 0.0f, true, false, false) == ABOVE_TANK, "only the bot has threat, out of combat: above");
}

void TestTankWithThreat()
{
    Check(Percent(0.0f, 200.0f, true, true, false) == 0, "only the tank has threat");
    Check(Percent(100.0f, 200.0f, true, true, false) == 50, "half the tank's threat");
    Check(Percent(300.0f, 200.0f, true, true, false) == 150, "above the tank");
    Check(Percent(1000.0f, 200.0f, true, true, false) == 255, "far above the tank: the highest value");
}

void TestNoTankAndFleeing()
{
    Check(Percent(40.0f, NO_TANK_THREAT, false, true, false) == 0, "no tank");
    Check(Percent(40.0f, NO_TANK_THREAT, false, true, true) == 0, "no tank, fleeing");
    Check(Percent(100.0f, 200.0f, true, true, true) == 0, "fleeing, tank with threat");
    Check(Percent(40.0f, 0.0f, true, true, true) == 0, "fleeing, tank without threat");
}
}  // namespace

int main()
{
    TestTankWithoutThreat();
    TestTankWithThreat();
    TestNoTankAndFleeing();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
