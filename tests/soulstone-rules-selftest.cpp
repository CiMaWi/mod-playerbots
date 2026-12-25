/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Self-test of whom a warlock's stone goes on in a dungeon party (dungeons WJ20a, SoulstoneRules.h), run by the
// hub's tools/selftests.js

#include <array>
#include <iostream>

#include "SoulstoneRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::cout << "FAIL " << what << "\n";
}
}  // namespace

int main()
{
    using SoulstoneRules::Candidate;
    using SoulstoneRules::ITSELF;
    using SoulstoneRules::Pick;
    // {healer, can raise, shaman}
    Candidate const other{};
    Candidate const healer{true, true, false};
    Candidate const raiser{false, true, false};
    Candidate const shamanHealer{true, true, true};
    Candidate const shaman{false, true, true};

    Check(Pick({}) == ITSELF, "alone: itself");
    Check(Pick(std::array{other, other}) == ITSELF, "no raiser: itself");
    Check(Pick(std::array{other, raiser, healer}) == 2, "the healer before another raiser");
    Check(Pick(std::array{other, raiser}) == 1, "without a healer another raiser");
    Check(Pick(std::array{shamanHealer, raiser}) == 1, "a shaman healer after another raiser");
    Check(Pick(std::array{shaman, raiser}) == 1, "a shaman never first");
    Check(Pick(std::array{other, shaman}) == 1, "a shaman where it is the only raiser");
    Check(Pick(std::array{raiser, raiser}) == 0, "of equals the first");

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
