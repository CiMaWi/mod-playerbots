/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC11b-2 (KC.33): the warlock's one Life Tap rule (src/Ai/Class/Warlock/WarlockTap.h). The health bound
// just below, at and above the medium line (65 %), under a changed line; the non-combat upkeep's trigger (mana below
// 85 %, a mana user, the same bound, not while a rest runs and the bot can drink) and the fight's action reading the
// one bound; Dark Pact only while the tap may not, with a living pet that has mana. Exit code 1 on a failed check.
#include <iostream>
#include <string>

#include "WarlockTap.h"

using namespace WarlockTap;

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
}  // namespace

int main()
{
    // the bound: above the line, never at or below it (the 29 % of the KC11b-1 finding included)
    Check(!HealthAllows(29, 65), "29 % does not tap");
    Check(!HealthAllows(45, 65), "45 % (the old bound) does not tap");
    Check(!HealthAllows(64, 65), "64 % does not tap");
    Check(!HealthAllows(65, 65), "65 % (the line) does not tap");
    Check(HealthAllows(66, 65), "66 % taps");
    Check(HealthAllows(100, 65), "100 % taps");
    Check(HealthAllows(50, 40) && !HealthAllows(40, 40), "the bound follows the configured line");

    // among enemy players only a nearly empty mana bar asks for it
    Check(!ManaAsksAmongPlayers(60) && !ManaAsksAmongPlayers(21), "players about: 60 % and 21 % mana wait");
    Check(ManaAsksAmongPlayers(20) && ManaAsksAmongPlayers(0), "players about: 20 % and no mana tap");

    // the upkeep trigger: both callers read the one bound
    Check(UpkeepDue(90, 65, true, 84, false, false), "upkeep: 84 % mana, 90 % health is due");
    Check(!UpkeepDue(90, 65, true, 85, false, false), "upkeep: 85 % mana is not due");
    Check(!UpkeepDue(90, 65, false, 10, false, false), "upkeep: no mana user is not due");
    Check(!UpkeepDue(50, 65, true, 10, false, false), "upkeep: 50 % health is not due");
    for (int h = 0; h <= 100; ++h)
        Check(UpkeepDue(h, 65, true, 10, false, false) == HealthAllows(h, 65),
              "upkeep and action agree at health " + std::to_string(h));

    // AX18: no tap between two pieces of a meal; without a drink it stays (tap and eat fills the warlock up)
    Check(!UpkeepDue(90, 65, true, 30, true, true), "upkeep: resting with a drink does not tap");
    Check(UpkeepDue(90, 65, true, 30, true, false), "upkeep: resting without a drink taps");
    Check(UpkeepDue(90, 65, true, 30, false, true), "upkeep: a drink in the bags, not resting, taps");

    // Dark Pact: only when the tap may not, a pet alive with mana
    Check(DarkPactAllows(true, 100, 40, 65), "pact: low health, pet with mana");
    Check(!DarkPactAllows(true, 100, 90, 65), "pact: the tap may, so no pact");
    Check(!DarkPactAllows(false, 100, 40, 65), "pact: no pet");
    Check(!DarkPactAllows(true, 0, 40, 65), "pact: the pet has no mana");
    Check(!DarkPactAllows(true, 100, 66, 65) && DarkPactAllows(true, 100, 65, 65), "pact: the boundary is the tap's");

    std::cout << "warlock-tap: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
