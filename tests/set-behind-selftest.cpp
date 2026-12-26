/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of when a melee bot steps behind its target (awareness-5 AX5; SetBehindRules.h).
// The four conditions, each refusing alone while the other three allow:
//   1. the target is after the bot;
//   2. the bot is out of melee reach;
//   3. the target moves;
//   4. the bot is behind it already (more than a right angle off its facing, either side).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Actions tests/set-behind-selftest.cpp

#include <cstdio>
#include <numbers>

#include "SetBehindRules.h"

namespace
{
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
    std::printf("FAIL %s\n", what);
}
}  // namespace

int main()
{
    using SetBehindRules::CanGoBehind;
    float const pi = std::numbers::pi_v<float>;

    Check(CanGoBehind(false, true, false, 0.0f), "before a standing target that is after another: can");
    Check(CanGoBehind(false, true, false, 0.49f * pi), "just under a right angle, one side: can");
    Check(CanGoBehind(false, true, false, 1.51f * pi), "just under a right angle, other side: can");

    Check(!CanGoBehind(true, true, false, 0.0f), "the target is after the bot");
    Check(!CanGoBehind(false, false, false, 0.0f), "out of melee reach");
    Check(!CanGoBehind(false, true, true, 0.0f), "the target moves");
    Check(!CanGoBehind(false, true, false, pi), "behind already");
    Check(!CanGoBehind(false, true, false, 0.51f * pi), "behind already, just past a right angle");
    Check(!CanGoBehind(false, true, false, 1.49f * pi), "behind already, other side");

    std::printf("set-behind: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
