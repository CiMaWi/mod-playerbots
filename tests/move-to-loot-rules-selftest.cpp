/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the move to loot's give-up (src/Ai/Base/Actions/MoveToLootRules.h, needs and errands NR5): a target the
// bot gets no nearer to is given up 5 s after its first call, also when the calls come 10 s or more apart (the old
// rule restarted the clock at such a gap and never gave up); a gain restarts the clock, jitter does not; a reached
// target is never given up; a new target starts its own clock; a chest the chest rule took (QT41) restarts its clock
// after a pause between calls; a target farther than max(loot distance, its reach) is beyond reach (planner PN41);
// a target without a way within the approach's bound is dropped at once, one whose order is held is not (PC5).
// Where the bot stands is a live test (nr-loot-mounted); the far target was shown live once (planner PN41's runs) and
// the night check move_to_loot_stalls_per_1000_bot_hours (stalls.sql) counts what it leaves.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Base/Actions tests/move-to-loot-rules-selftest.cpp

#include <cstdio>
#include <initializer_list>

#include "MoveToLootRules.h"

namespace
{
using namespace MoveToLootRules;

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

constexpr float CONTACT = 0.45f;  // Playerbots.ContactDistance's default
constexpr std::uint64_t CORPSE = 0xF130000000001234ull;
constexpr std::uint64_t OTHER = 0xF130000000005678ull;

// Calls every `gapMs` at a fixed `yards` from the first call at `startMs`, for at most `forMs`: the ms after the
// first call at which the target was given up, or -1
long GivenUpAfter(Watch& watch, std::uint64_t target, float yards, std::uint32_t startMs, std::uint32_t gapMs,
                  std::uint32_t forMs)
{
    for (std::uint32_t t = 0; t <= forMs; t += gapMs)
        if (GiveUp(watch, target, yards, startMs + t, CONTACT))
            return static_cast<long>(t);
    return -1;
}
}  // namespace

int main()
{
    // Out of reach, calls on every tick (1 s): given up at the first call 5 s after the first
    {
        Watch watch;
        Check(GivenUpAfter(watch, CORPSE, 8.0f, 1000, 1000, 30000) == 5000, "ticks 1 s apart: given up at 5 s");
        Check(watch.target == 0, "a give-up clears the watch");
    }

    // Out of reach, calls 10 s and 12 s apart (another action claims the ticks between): the second call gives up
    for (std::uint32_t const gap : {10000u, 12000u, 30000u})
    {
        Watch watch;
        Check(GivenUpAfter(watch, CORPSE, 8.0f, 1000, gap, 120000) == static_cast<long>(gap),
              "calls 10 s or more apart: given up at the second call");
    }

    // The clock counts from the first call, not from a later one: no call restarts it without a gain
    {
        Watch watch;
        Check(!GiveUp(watch, CORPSE, 8.0f, 0, CONTACT), "first call keeps the target");
        Check(!GiveUp(watch, CORPSE, 8.0f, 4999, CONTACT), "4.999 s without a gain keeps it");
        Check(GiveUp(watch, CORPSE, 8.0f, 5000, CONTACT), "5 s without a gain gives it up");
    }

    // A gain of more than half a yard restarts the clock; jitter does not; a step back does not
    {
        Watch watch;
        GiveUp(watch, CORPSE, 10.0f, 0, CONTACT);
        Check(!GiveUp(watch, CORPSE, 9.0f, 4000, CONTACT), "a gain keeps the target");
        Check(!GiveUp(watch, CORPSE, 9.0f, 8999, CONTACT), "5 s counted from the gain");
        Check(GiveUp(watch, CORPSE, 9.0f, 9000, CONTACT), "5 s after the gain without another: given up");

        Watch jitter;
        GiveUp(jitter, CORPSE, 10.0f, 0, CONTACT);
        GiveUp(jitter, CORPSE, 9.6f, 3000, CONTACT);
        Check(GiveUp(jitter, CORPSE, 9.7f, 5000, CONTACT), "jitter under half a yard is no gain");

        Watch back;
        GiveUp(back, CORPSE, 6.0f, 0, CONTACT);
        Check(GiveUp(back, CORPSE, 9.0f, 5000, CONTACT), "pulled farther away: given up");
    }

    // A bot moving steadily nearer is never given up, however long the way
    {
        Watch watch;
        bool given = false;
        for (std::uint32_t t = 0; t <= 60000; t += 1000)
            given = given || GiveUp(watch, CORPSE, 14.0f - t / 6000.0f, t, CONTACT);
        Check(!given, "steady gains: never given up");
    }

    // At the target (within the contact distance and its margin) it is never given up
    {
        Watch watch;
        Check(GivenUpAfter(watch, CORPSE, CONTACT + REACHED_MARGIN_YARDS, 0, 1000, 60000) == -1,
              "at the margin: never given up");
        Check(GivenUpAfter(watch, CORPSE, 1.0f, 0, 12000, 60000) == -1, "at the target, sparse calls: never");
    }

    // A new target starts its own clock; the old one's time does not carry over
    {
        Watch watch;
        GiveUp(watch, CORPSE, 8.0f, 0, CONTACT);
        Check(!GiveUp(watch, OTHER, 8.0f, 4000, CONTACT), "a new target keeps its first call");
        Check(!GiveUp(watch, OTHER, 8.0f, 8999, CONTACT), "its clock starts at its own first call");
        Check(GiveUp(watch, OTHER, 8.0f, 9000, CONTACT), "and gives up 5 s after it");
        Check(!GiveUp(watch, CORPSE, 8.0f, 9500, CONTACT), "after a give-up the old target starts afresh");
    }

    // A chest the chest rule took (QT41, pauseRestarts): a call 5 s or more after the one before (a fight on the way)
    // restarts the clock from where the bot stands; calls that keep coming without a gain still give it up
    {
        Watch watch;
        GiveUp(watch, CORPSE, 20.0f, 0, CONTACT, true);
        Check(!GiveUp(watch, CORPSE, 22.0f, 30000, CONTACT, true), "chest: a fight's pause restarts the clock");
        Check(!GiveUp(watch, CORPSE, 22.0f, 34999, CONTACT, true), "chest: 5 s counted from the resumed call");
        Check(GiveUp(watch, CORPSE, 22.0f, 35000, CONTACT, true), "chest: no gain since the resume: given up");

        Watch plain;
        GiveUp(plain, CORPSE, 20.0f, 0, CONTACT);
        Check(GiveUp(plain, CORPSE, 22.0f, 30000, CONTACT), "another target: the pause counts, given up");

        Watch steady;
        Check(GivenUpAfter(steady, CORPSE, 8.0f, 0, 1000, 30000) == 5000, "chest rule off: calls 1 s apart, 5 s");
        Watch chestSteady;
        long givenAt = -1;
        for (std::uint32_t t = 0; t <= 30000 && givenAt < 0; t += 1000)
            if (GiveUp(chestSteady, CORPSE, 8.0f, t, CONTACT, true))
                givenAt = static_cast<long>(t);
        Check(givenAt == 5000, "chest: calls 1 s apart without a gain: given up at 5 s");
    }

    // A walk the steering leads round a creature (PX.14): the clock stands still while it does and runs on after it
    {
        Watch watch;
        GiveUp(watch, CORPSE, 20.0f, 0, CONTACT);
        Check(!GiveUp(watch, CORPSE, 20.0f, 3000, CONTACT), "steered: 3 s without a gain before it");
        bool given = false;
        for (std::uint32_t t = 4000; t <= 34000; t += 1000)
            given = given || GiveUp(watch, CORPSE, 24.0f, t, CONTACT, false, true);
        Check(!given, "steered: 31 s round a creature do not give the target up");
        Check(!GiveUp(watch, CORPSE, 24.0f, 35999, CONTACT), "steered: the time before it still counts, 4.999 s");
        Check(GiveUp(watch, CORPSE, 24.0f, 36000, CONTACT), "steered: 5 s without a gain beside it: given up");
    }

    // The bot's own kill (PX.14): its clock restarts after a pause and stands still while the steering walks the bot
    {
        Check(OwnKill(true, KillReach(true, false)), "the bot's own kill");
        Check(!OwnKill(true, 0.0f), "a corpse that is no kill of its own life");
        Check(!OwnKill(false, KILL_REACH_YARDS), "a node or a chest with a reach");
        Check(Sooner(true, 35.0f, false, 10.0f), "the own kill is fetched before a nearer chest");
        Check(!Sooner(false, 10.0f, true, 35.0f), "a nearer chest does not take the kill's place");
        Check(Sooner(true, 10.0f, true, 35.0f) && !Sooner(true, 35.0f, true, 10.0f), "of two kills the nearer one");
        Check(Sooner(false, 10.0f, false, 35.0f) && !Sooner(false, 35.0f, false, 35.0f),
              "of two others the nearer one, the first at a tie");
    }

    // A chest or a node gives way to a wait or a fight for the way (PQ9); a corpse never does (PX4)
    {
        Check(GivesWay(false, true, false), "a chest: the layer waits for the way: given up");
        Check(GivesWay(false, false, true), "a chest: the layer attacked for the way: given up");
        Check(!GivesWay(false, false, false), "a chest: a free way, or one round a creature, is walked");
        Check(!GivesWay(true, true, false) && !GivesWay(true, false, true), "a corpse is fetched through both");
    }

    // The bound (PN41): beyond max(loot distance, reach) a target is dropped before any path search
    {
        constexpr float LOOT = 15.0f;    // Playerbots.LootDistance's default
        constexpr float SIGHT = 100.0f;  // a chest the chest rule took: min(150, Playerbots.SightDistance)
        Check(!Beyond(14.0f, LOOT, 0.0f), "a corpse within the loot distance is in reach");
        Check(!Beyond(LOOT, LOOT, 0.0f), "the loot distance itself is in reach");
        Check(Beyond(15.5f, LOOT, 0.0f), "a corpse past the loot distance is beyond");
        Check(!Beyond(90.0f, LOOT, SIGHT), "a chest within the rule's sight is in reach");
        Check(Beyond(4150.0f, LOOT, SIGHT), "a chest the bot was carried 4150 yd from is beyond");
        Check(Beyond(16.0f, LOOT, 5.0f) && !Beyond(14.0f, LOOT, 5.0f),
              "a reach below the loot distance changes nothing");
    }

    // planner-5 PY15b (PY.11): the reach of the bot's own kill
    {
        constexpr float LOOT = 15.0f;
        Check(KillReach(true, false) == 40.0f, "a bot that runs its own life reaches its kill at 40 yd");
        Check(KillReach(false, false) == 0.0f, "a bot that serves a master keeps the loot distance");
        Check(KillReach(true, true) == 0.0f, "in an instance the loot distance holds");
        Check(!Beyond(25.0f, LOOT, KillReach(true, false)), "a kill 25 yd off is in reach");
        Check(Beyond(45.0f, LOOT, KillReach(true, false)), "a kill 45 yd off is beyond");
        Check(!Beyond(45.0f, LOOT, KillReach(true, false), true), "steered to its kill: 45 yd off does not drop it");
    }

    // No way within the bound (PC5): dropped at once; a held order (the steering, a passenger, no point in sight) keeps
    // the target; a walk that still runs keeps the turn too (PX4), so that no fight is chosen before the corpse
    {
        constexpr float SIGHT = 100.0f;
        Check(AfterNear(Order::NoWay, 0.0f) == Next::Drop, "no way to a target without a reach: dropped");
        Check(AfterNear(Order::Held, 0.0f) == Next::Keep, "a held order keeps the target");
        Check(AfterNear(Order::Moved, 0.0f) == Next::Walk, "a move made is walked");
        Check(AfterNear(Order::Moved, SIGHT) == Next::Walk, "a move made to a target with a reach is walked");
        Check(AfterNear(Order::NoWay, SIGHT) == Next::AskTarget, "a point round a passed target says nothing of it");
        Check(AfterNear(Order::Held, SIGHT) == Next::AskTarget, "no point in sight: the passed target is asked");
        Check(AfterTarget(Order::NoWay) == Next::Drop, "no way to the passed target itself: dropped");
        Check(AfterTarget(Order::Held) == Next::Keep, "a held order to the target itself keeps it");
        Check(AfterTarget(Order::Moved) == Next::Walk, "a move made to the target itself is walked");
        Check(AfterNear(Order::Walking, 0.0f) == Next::Walk, "a walk that still runs keeps the turn");
        Check(AfterNear(Order::Walking, SIGHT) == Next::Walk, "a running walk to a target with a reach asks no more");
        Check(AfterTarget(Order::Walking) == Next::Walk, "a running walk to the target itself keeps the turn");
        Check(AfterNear(Refused(true), 0.0f) == Next::Walk, "refused while the steering walks the bot: keeps the turn");
        Check(AfterTarget(Refused(true)) == Next::Walk, "the same to the target itself");
        Check(AfterTarget(Refused(false)) == Next::Keep, "refused by another hold of the steering: held");
    }

    // The millisecond clock wraps (getMSTime): the difference is unsigned
    {
        Watch watch;
        GiveUp(watch, CORPSE, 8.0f, 0xFFFFF000u, CONTACT);
        Check(GiveUp(watch, CORPSE, 8.0f, 0xFFFFF000u + 5000u, CONTACT), "a wrapped clock still gives up at 5 s");
    }

    std::printf("move-to-loot-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
