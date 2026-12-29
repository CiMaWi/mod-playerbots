/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of trips and errands (travel plan WT15, WT.6; the upkeep needs as providers, WU12; bank-mail plan
// WB8): the scenarios of ErrandHarness.h on synthetic bots and stops, each about the stops a trip makes and the
// errands it does or refuses, and a seeded search of the mail and bank invariants. The seed is printed; pass another
// as the first argument to search elsewhere. Then the order of a stop's tasks and what each adds (ErrandTasks.h), held
// to the rule that worked a stop's flags (ErrandTaskHarness.h), and the whole trip planned from a bot's figures
// (ErrandTrip.h), held to the errand start's own assembly (ErrandTripHarness.h), both with wrong rules that must be
// refused. Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg
// tests/errand-trips-selftest.cpp

#include <cstdio>
#include <cstdlib>

#define ERRAND_TASK_MUTANTS
#include "ErrandHarness.h"
#include "ErrandTaskHarness.h"
#include "ErrandTripHarness.h"

int main(int argc, char** argv)
{
    uint64_t const seed = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : WorldTravel::ErrandHarness::DEFAULT_SEED;
    std::printf("errand trips selftest, seed %llu\n", static_cast<unsigned long long>(seed));
    int passed = 0;
    int failed = 0;
    for (WorldTravel::ErrandHarness::Check const& check : WorldTravel::ErrandHarness::SyntheticChecks(seed))
    {
        std::printf("%s %s: %s\n", check.pass ? "PASS" : "FAIL", check.name.c_str(), check.text.c_str());
        (check.pass ? passed : failed)++;
    }
    for (WorldTravel::ErrandHarness::Check const& check : WorldTravel::ErrandHarness::TaskChecks(seed))
    {
        std::printf("%s %s: %s\n", check.pass ? "PASS" : "FAIL", check.name.c_str(), check.text.c_str());
        (check.pass ? passed : failed)++;
    }
    for (WorldTravel::ErrandHarness::Check const& check : WorldTravel::ErrandHarness::TripChecks(seed))
    {
        std::printf("%s %s: %s\n", check.pass ? "PASS" : "FAIL", check.name.c_str(), check.text.c_str());
        (check.pass ? passed : failed)++;
    }
    std::printf("%s\n", WorldTravel::ErrandHarness::TripStatsLine(seed, 2000).c_str());
    std::printf("errand trips selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
