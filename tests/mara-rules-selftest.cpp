/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of which sludges a bot keeps out of (dungeons-5 DN13, src/Ai/Dungeon/Mara/MaraRules.h): melee
// the whole pack while a ranged damage dealer attacks one of it, else none; everyone else always all of them.
// Build (Git Bash, module root):
//   clang-cl /nologo /std:c++20 /EHsc /W4 /WX /Od /I src/Ai/Dungeon/Mara tests/mara-rules-selftest.cpp
#include <cstdint>
#include <cstdio>
#include <vector>

#include "MaraRules.h"

using Maraudon::SludgesToLeave;

namespace
{
using Units = std::vector<std::uint64_t>;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL %s\n", what);
    }
}
}  // namespace

int main()
{
    constexpr std::uint64_t SLUDGE = 1;
    constexpr std::uint64_t OTHER_SLUDGE = 2;
    constexpr std::uint64_t ELSEWHERE = 3;
    Units const attackers = {SLUDGE, OTHER_SLUDGE};

    Check(SludgesToLeave(true, attackers, Units{}).empty(), "melee go in while no ranged one fights");
    Check(SludgesToLeave(true, attackers, Units{ELSEWHERE}).empty(), "melee go in while the ranged one is elsewhere");
    Check(SludgesToLeave(true, attackers, Units{SLUDGE}) == attackers, "melee leave the pack while one of it is shot");
    Check(SludgesToLeave(true, attackers, Units{ELSEWHERE, OTHER_SLUDGE}) == attackers,
          "melee leave the pack while the second one is shot");
    Check(SludgesToLeave(true, Units{}, Units{SLUDGE}).empty(), "a unit outside the fight is not left");
    Check(SludgesToLeave(false, attackers, Units{}) == attackers, "others step away from every one");

    std::printf("mara-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
