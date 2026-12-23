/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the rules for an enemy player a bot has no way to (src/Ai/World/Pvp/NoWayRules.h): who is asked for a
// way, what the answer means, the count of refused approaches and the time an enemy is left alone.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Pvp tests/no-way-rules-selftest.cpp

#include <cstdio>

#include "NoWayRules.h"

namespace
{
using namespace NoWay;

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

void TestAsks()
{
    Check(AsksWay(true, 25.0f, 28.0f, false), "asks: a melee bot has to walk to its enemy");
    Check(!AsksWay(false, 25.0f, 28.0f, false), "asks: a ranged bot within its range needs no way");
    Check(AsksWay(false, 40.0f, 28.0f, false), "asks: a ranged bot beyond its range has to walk");
    Check(!AsksWay(true, 25.0f, 28.0f, true), "asks: a bot in the air has no floor to start from");
    Check(HasWay(true, false), "way: found");
    Check(!HasWay(false, false), "way: none to the enemy");
    Check(HasWay(false, true), "way: the bot's own place off the floor says nothing about the enemy");
}

// Refusals every `stepMs` until one gives the enemy up; the ms since the first one, or 0 within `forMs`
std::uint32_t GivesUpAfter(State& state, std::uint64_t guid, std::uint32_t startMs, std::uint32_t stepMs,
                           std::uint32_t forMs)
{
    for (std::uint32_t ms = 0; ms <= forMs; ms += stepMs)
        if (Refused(state, guid, startMs + ms))
            return ms;
    return 0;
}

void TestRefused()
{
    State state;
    Check(GivesUpAfter(state, 7, 1000, 200, 20000) == GIVE_UP_MS, "refused: given up after 8 s of refusals");
    Check(!Refused(state, 7, 1000 + GIVE_UP_MS + 200), "refused: the count begins again after it");

    State paused;
    GivesUpAfter(paused, 7, 0, 200, 7000);
    Check(!Refused(paused, 7, 7000 + GAP_MS + 1), "refused: a pause in which the approach went on begins it again");
    Check(GivesUpAfter(paused, 7, 7000 + GAP_MS + 1, 1000, 20000) == GIVE_UP_MS, "refused: and it runs the full time");

    State other;
    GivesUpAfter(other, 7, 0, 200, 7800);
    Check(!Refused(other, 8, 8000) && !Refused(other, 7, 8200), "refused: another enemy begins its own count");

    State wrapped;
    Check(GivesUpAfter(wrapped, 7, 0xFFFFF000u, 200, 20000) == GIVE_UP_MS, "refused: the clock's wrap changes nothing");
}

void TestLeft()
{
    State state;
    Check(!IsLeft(state, 7, 0) && !IsLeft(state, 0, 0), "left: nobody at first");
    Leave(state, 7, 1000);
    Check(IsLeft(state, 7, 1000) && IsLeft(state, 7, 1000 + ALONE_MS - 1), "left: alone for a minute");
    Check(!IsLeft(state, 7, 1000 + ALONE_MS), "left: then he may be asked for again");
    Check(!IsLeft(state, 8, 1000), "left: nobody else");
    Leave(state, 7, 50000);
    Check(IsLeft(state, 7, 1000 + ALONE_MS) && state.next == 1, "left: once more prolongs it in its place");
    for (std::uint64_t guid = 8; guid < 7 + KEPT; ++guid)
        Leave(state, guid, 50000);
    Check(IsLeft(state, 7, 50000) && IsLeft(state, 6 + KEPT, 50000), "left: several at once");
    Leave(state, 99, 50000);
    Check(!IsLeft(state, 7, 50000) && IsLeft(state, 99, 50000), "left: one more takes the oldest's place");
}
}  // namespace

int main()
{
    TestAsks();
    TestRefused();
    TestLeft();
    std::printf("no-way-rules-selftest: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
