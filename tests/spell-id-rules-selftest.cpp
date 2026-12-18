/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the `spell id` value's rules (combat-foundation CF9b; src/Ai/Base/Value/SpellIdRules.h): the class
// spell beats a recipe of the same name (upstream #3063's example: a warlock who knows the recipe "Corruption",
// spell 16985), the higher rank wins, and a talent outside the active spec is not known.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Value tests/spell-id-rules-selftest.cpp

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "SpellIdRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

struct Candidate
{
    std::uint32_t id;
    bool ranked;
    std::uint8_t rank;
};

// SpellIdValue::Calculate's last loop over the matching ids, in id order
std::uint32_t Pick(std::vector<Candidate> const& candidates)
{
    Candidate const* best = nullptr;
    for (Candidate const& c : candidates)
        if (!best || SpellIdRules::IsBetterRank(c.ranked, c.rank, best->ranked, best->rank))
            best = &c;
    return best ? best->id : 0;
}

void TestRank()
{
    // Corruption ranks 1 and 2 (172, 6222) and the recipe "Corruption" (16985, no rank chain)
    Check(Pick({{172, true, 1}, {6222, true, 2}, {16985, false, 0}}) == 6222,
          "a warlock who knows the recipe Corruption gets the class spell");
    Check(Pick({{16985, false, 0}, {99999, true, 1}}) == 99999, "the chained spell wins over an earlier recipe");
    Check(Pick({{16985, false, 0}}) == 16985, "a recipe alone is the answer");
    Check(Pick({{1, true, 3}, {2, true, 2}}) == 1, "the higher rank wins");
}

void TestSpec()
{
    using SpellIdRules::Usable;
    Check(Usable(false, true, 0x01, 0) && Usable(false, true, 0x03, 1), "a spell of the active spec is known");
    Check(!Usable(false, true, 0x02, 0), "a talent of the other spec is not known");
    Check(!Usable(false, true, 0x00, 0), "a talent a reset left in the map with specMask 0 is not known");
    Check(!Usable(true, true, 0x01, 0) && !Usable(false, false, 0x01, 0), "removed and inactive entries stay skipped");
    Check(Usable(false, true, 0xFF, 1), "a class spell of every spec is known in either");
}
}  // namespace

int main()
{
    TestRank();
    TestSpec();
    std::printf("spell-id-rules selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
