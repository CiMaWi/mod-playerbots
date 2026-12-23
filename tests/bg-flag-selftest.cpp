/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the rules at a battleground flag (FlagRules.h):
//  1. Whom to attack: the one casting the capture before a nearer enemy; never one unseen or out of reach.
//  2. The goal is kept after the own cast, beside a friend who casts and on every later look for a goal, until the
//     place is ours, lost, or its time has run twice; an interrupted capture, a death and another match end it too.
//  3. A guard does not follow an enemy away from the flag.
// Build: clang++ -std=c++20 -Wall -Wextra -Werror -I src/Bot/Battleground tests/bg-flag-selftest.cpp

#include <cstdio>
#include <string>

#include "FlagRules.h"

namespace
{
using namespace FlagRules;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL %s\n", what.c_str());
    }
}

constexpr float AROUND = 11.0f;
constexpr uint32_t MINUTE = 60000;
constexpr uint32_t MATCH = 7;
constexpr uint32_t START = 1000;

Enemy Seen(float toBot, std::optional<float> toFlag, bool capturing = false)
{
    Enemy enemy;
    enemy.Visible = true;
    enemy.Capturing = capturing;
    enemy.ToBot = toBot;
    enemy.ToFlag = toFlag;
    return enemy;
}

void TestPick()
{
    Check(!PickEnemy({}, AROUND), "nobody there");
    Check(PickEnemy({Seen(3.0f, 3.0f), Seen(9.0f, 2.0f, true)}, AROUND) == 1u, "the capturer before a nearer enemy");
    Check(PickEnemy({Seen(9.0f, 2.0f, true), Seen(3.0f, 3.0f)}, AROUND) == 0u, "the same in the other order");
    Check(PickEnemy({Seen(20.0f, {}, true)}, AROUND) == 0u, "a capturer is stopped from outside the flag");
    Check(!PickEnemy({Seen(CAPTURE_REACH + 1.0f, {}, true)}, AROUND), "a capturer out of reach is left");
    Check(PickEnemy({Seen(20.0f, {}, true), Seen(12.0f, {}, true)}, AROUND) == 1u, "the nearer of two capturers");
    Check(PickEnemy({Seen(8.0f, 8.0f), Seen(5.0f, 5.0f)}, AROUND) == 1u, "nobody captures: the nearest at the flag");
    Check(!PickEnemy({Seen(12.0f, 12.0f)}, AROUND), "an enemy off the flag is no reason to wait");
    Check(!PickEnemy({Seen(5.0f, {})}, AROUND), "without a flag only a capturer counts");

    Enemy hidden = Seen(4.0f, 1.0f, true);
    hidden.Visible = false;
    Check(!PickEnemy({hidden}, AROUND), "an unseen capturer is not known");

    Enemy controlled = Seen(4.0f, 4.0f);
    controlled.Controlled = true;
    Check(!PickEnemy({controlled}, AROUND), "a controlled enemy is left alone");
}

Hold Fresh(uint32_t place = 2)
{
    Hold next;
    next.Match = MATCH;
    next.Place = place;
    next.SinceMs = START;
    next.CaptureMs = MINUTE;
    return next;
}

Hold Taken()
{
    Hold hold;
    Take(hold, Fresh());
    return hold;
}

bool Keeps(Hold& hold, PlaceNow place, uint32_t afterMs, uint32_t deaths = 0, uint32_t match = MATCH)
{
    return KeepsGoal(hold, place, match, deaths, START + afterMs);
}

void TestHold()
{
    Hold none;
    Check(!Keeps(none, PlaceNow::Assaulted, 0), "who took nothing is free, assault or not");

    // The reset right after the cast, the one beside a casting friend, and the regular look, one after the other
    Hold hold = Taken();
    Check(Keeps(hold, PlaceNow::NotOurs, 0), "right after the cast began");
    Take(hold, Fresh());
    Check(Keeps(hold, PlaceNow::NotOurs, 5000), "beside the friend who casts");
    Check(Keeps(hold, PlaceNow::Assaulted, 10000), "the regular look, the assault running");
    Check(Keeps(hold, PlaceNow::Assaulted, MINUTE), "until the time is up");
    Check(!Keeps(hold, PlaceNow::Ours, MINUTE + 1), "ours: free");
    Check(!hold.Active, "and the hold is over");

    hold = Taken();
    Check(Keeps(hold, PlaceNow::Assaulted, 2 * MINUTE - 1), "just within twice the time");
    Check(!Keeps(hold, PlaceNow::Assaulted, 2 * MINUTE), "twice the time has run");

    hold = Taken();
    Keeps(hold, PlaceNow::Assaulted, 10000);
    Check(!Keeps(hold, PlaceNow::NotOurs, 11000), "lost again: free at once");

    hold = Taken();
    Check(!Keeps(hold, PlaceNow::NotOurs, CAST_WINDOW_MS), "the capture never came through");

    hold = Taken();
    Check(!Keeps(hold, PlaceNow::Assaulted, 10000, 1), "a death ends it");
    hold = Taken();
    Check(!Keeps(hold, PlaceNow::Assaulted, 10000, 0, MATCH + 1), "another match ends it");

    // A second cast at the same place does not restart an assault's time
    hold = Taken();
    Keeps(hold, PlaceNow::Assaulted, 10000);
    Hold again = Fresh();
    again.SinceMs = START + MINUTE;
    Take(hold, again);
    Check(hold.SinceMs == START && hold.Assaulted, "the running assault keeps its time");
    again.Place = 3;
    Take(hold, again);
    Check(hold.Place == 3 && hold.SinceMs == START + MINUTE && !hold.Assaulted, "another place starts anew");

    // The clock wraps
    Hold wrapped;
    Hold late = Fresh();
    late.SinceMs = UINT32_MAX - 1000;
    Take(wrapped, late);
    Check(KeepsGoal(wrapped, PlaceNow::Assaulted, MATCH, 0, 5000), "over the clock's wrap");

    Check(StaysAsGuard(0) && StaysAsGuard(GUARDS_PER_CAPTURE - 1), "the first friends stay");
    Check(!StaysAsGuard(GUARDS_PER_CAPTURE), "the rest go on");
}

void TestLeash()
{
    Check(MayFollow(GUARD_LEASH), "an enemy near the flag is fought");
    Check(!MayFollow(GUARD_LEASH + 0.5f), "one who draws away is left");
}
}  // namespace

int main()
{
    TestPick();
    TestHold();
    TestLeash();
    std::printf("bg-flag selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
