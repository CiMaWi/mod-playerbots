/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the earning rate's one reader (economy EC3, EC.2, EC.7): the checks of RateShiftHarness.h, and with
// --print <file> [--source <text>] the print of what moves at today's band values, the worlds' measured ones and twice
// those. The seed is printed; pass another as the first argument to search elsewhere.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Item /I src/Ai/World/Rpg /I src/Bot
//   /I src/Mgr/Travel /I src/Ai/Awareness tests/rate-shift-selftest.cpp

#define _CRT_SECURE_NO_WARNINGS  // std::fopen for the print, as on every other platform

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "RateShiftHarness.h"

int main(int argc, char** argv)
{
    uint64_t seed = WorldTravel::RateShift::DEFAULT_SEED;
    char const* printPath = nullptr;
    std::string source = "unnamed";
    for (int arg = 1; arg < argc; ++arg)
    {
        if (!std::strcmp(argv[arg], "--print") && arg + 1 < argc)
            printPath = argv[++arg];
        else if (!std::strcmp(argv[arg], "--source") && arg + 1 < argc)
            source = argv[++arg];
        else
            seed = std::strtoull(argv[arg], nullptr, 10);
    }
    std::printf("rate shift selftest, seed %llu\n", static_cast<unsigned long long>(seed));
    int passed = 0;
    int failed = 0;
    for (WorldTravel::ErrandHarness::Check const& check : WorldTravel::RateShift::Checks(seed))
    {
        std::printf("%s %s: %s\n", check.pass ? "PASS" : "FAIL", check.name.c_str(), check.text.c_str());
        (check.pass ? passed : failed)++;
    }
    if (printPath)
    {
        std::FILE* out = std::fopen(printPath, "wb");
        if (!out)
        {
            std::printf("FAIL print: cannot open %s\n", printPath);
            ++failed;
        }
        else
        {
            WorldTravel::RateShift::Print(out, seed, source);
            std::fclose(out);
            std::printf("print written to %s\n", printPath);
        }
    }
    std::printf("rate-shift: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
