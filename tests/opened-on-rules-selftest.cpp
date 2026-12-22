/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the moment a bot is opened on (src/Ai/World/Pvp/OpenedOnRules.h, open-world fights VW12): it begins once
// per fight and not for an own pick, ends by time, by the answer and with the opener, and what the answer is for.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Pvp tests/opened-on-rules-selftest.cpp

#include <cstdio>

#include "OpenedOnRules.h"

namespace
{
using namespace OpenedOnRules;
using HinderRules::Pursuer;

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
    std::printf("FAIL: %s\n", what);
}

constexpr Opener NOBODY{};
constexpr Opener ONE{7, false, Aim::Break};
constexpr Opener OTHER{8, false, Aim::Make};
constexpr Opener PICKED{7, true, Aim::Break};

void Begins()
{
    State state;
    Check(Update(state, false, ONE, true, 100.0f, 0) == Edge::None, "no fight, no moment");
    Check(Update(state, true, NOBODY, false, 100.0f, 100) == Edge::None && state.phase == Phase::Looks, "it looks");
    Check(Update(state, true, ONE, true, 80.0f, 600) == Edge::Begins && state.by == 7 && state.aim == Aim::Break,
          "it begins when he is seen");
    Check(Update(state, true, OTHER, true, 60.0f, 700) == Edge::None && state.by == 7, "no second attacker");
    Check(Lost(state, 60.0f) == 20.0f, "the health lost since");
    Check(Update(state, true, ONE, true, 50.0f, 3600) == Edge::Ends && state.phase == Phase::Past, "3 s");
    Check(Update(state, true, OTHER, true, 50.0f, 9000) == Edge::None, "once per fight");
    Check(Update(state, false, NOBODY, false, 50.0f, 9100) == Edge::None && state.phase == Phase::None, "it ends");
    Check(Update(state, true, OTHER, true, 50.0f, 9200) == Edge::Begins && state.by == 8, "the next one has its own");
}

void NotBegun()
{
    State state;
    Check(Update(state, true, PICKED, true, 100.0f, 0) == Edge::None && state.phase == Phase::Past, "not an own pick");
    Check(Update(state, true, OTHER, true, 100.0f, 100) == Edge::None, "nor who comes to it later");
    State late;
    Update(late, true, NOBODY, false, 100.0f, 0);
    Update(late, true, NOBODY, false, 100.0f, LOOK_MS);
    Check(Update(late, true, ONE, true, 100.0f, LOOK_MS + 1) == Edge::None, "not after a second of looking");
}

void EndsOtherwise()
{
    State state;
    Update(state, true, ONE, true, 100.0f, 0);
    Check(Answered(state) && !Answered(state), "the answer ends it, once");
    Check(Update(state, true, ONE, true, 100.0f, 5000) == Edge::None, "and no second end comes");
    State gone;
    Update(gone, true, ONE, true, 100.0f, 0);
    Check(Update(gone, true, NOBODY, false, 100.0f, 500) == Edge::Ends, "the opener is gone");
    State over;
    Update(over, true, ONE, true, 100.0f, 0);
    Check(Update(over, false, NOBODY, false, 100.0f, 500) == Edge::Ends && over.phase == Phase::None, "the fight is");
}

void Aims()
{
    Check(AimOf(Pursuer::Caster, Pursuer::Contact) == Aim::Break, "a caster wants away from who stands on it");
    Check(AimOf(Pursuer::Contact, Pursuer::Shooter) == Aim::Make, "who fights at hand wants up to a shooter");
    Check(AimOf(Pursuer::Contact, Pursuer::Contact) == Aim::None, "two at hand stay");
    Check(AimOf(Pursuer::Shooter, Pursuer::Caster) == Aim::None, "as do two at a distance");
}
}  // namespace

int main()
{
    Begins();
    NotBegun();
    EndsOtherwise();
    Aims();
    std::printf("opened-on-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
