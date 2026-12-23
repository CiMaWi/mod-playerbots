/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the expected damage (src/Ai/Base/Value/ExpectedDamageRules.h, class-combat KC29i2, KC.267): the
// measured points, the lines between them, the ends and the role shares. Exit code 1 on a failed check.
#include <cmath>
#include <iostream>
#include <string>

#include "ExpectedDamageRules.h"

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

bool Near(float a, float b) { return std::fabs(a - b) < 0.01f; }

using namespace ExpectedDamage;

void CurveChecks()
{
    constexpr Knot MEASURED[] = {{1, 6}, {10, 15}, {30, 55}, {60, 300}, {70, 580}, {80, 950}};
    for (Knot const& point : MEASURED)
        Check(Near(PerSecond(point.level), point.perSecond),
              "level " + std::to_string(static_cast<int>(point.level)) + " gives its measured damage");
    Check(Near(PerSecond(45.0f), 177.5f), "level 45 lies half way between 30 and 60");
    bool rising = true;
    for (int level = 2; level <= 80; ++level)
        rising = rising && PerSecond(static_cast<float>(level)) >= PerSecond(static_cast<float>(level - 1));
    Check(rising, "the damage never falls from level 1 to 80");
    Check(Near(PerSecond(0.0f), 6.0f) && Near(PerSecond(85.0f), 950.0f), "outside the points the ends' values");
}

void ShareChecks()
{
    Check(Near(RoleShare(false, true, false), 0.3f), "a tank's share in a group");
    Check(Near(RoleShare(false, false, true), 0.1f), "a healer's share in a group");
    Check(Near(RoleShare(false, false, false), 1.0f), "a damage dealer's share in a group");
    Check(Near(RoleShare(true, true, false), 1.0f) && Near(RoleShare(true, false, true), 1.0f) &&
              Near(RoleShare(true, false, false), 1.0f),
          "alone every role counts fully");
}
}  // namespace

int main()
{
    CurveChecks();
    ShareChecks();

    std::cout << "expected-damage: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
