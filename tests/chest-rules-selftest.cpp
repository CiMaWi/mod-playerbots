/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the chest rule's ledger (src/Mgr/Item/ChestRules.h, questing-3 QT41): a chest is judged once per stay
// (taken or refused), a taken chest is tried once (left after a failed walk or open, never left twice, a refused one
// never left), a new stay forgets the last one's chests, stay 0 (the rule off: no trip and no work status)
// forgets them too, and a full ledger forgets its oldest, naming a taken one so its reach can go. Any other loot is
// left after the third failure, for the stay or, without one, 10 minutes (planner PK.5). On a trip the bot looks for
// chests on foot only, and takes those beside its way (planner PK.5b). Which objects the
// rule takes and whether the bot walks, opens and loots is the live test (quest-objectives chest cases, QT41b).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Mgr/Item tests/chest-rules-selftest.cpp

#include <cmath>
#include <cstdio>

#include "ChestRules.h"

namespace
{
using namespace ChestRules;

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

constexpr std::uint64_t CHEST = 0xF110000000001234ull;
constexpr std::uint64_t LOCKED = 0xF110000000005678ull;
}  // namespace

int main()
{
    // One stay: each chest judged once; a taken chest is tried once
    {
        Ledger ledger;
        Check(ledger.Begin(1000), "the first stay begins");
        Check(!ledger.Begin(1000), "the same stay: nothing forgotten");
        Check(!ledger.Met(CHEST), "an unseen chest is not met");
        Check(ledger.Take(CHEST) == 0, "taking a chest forgets nothing");
        Check(ledger.Met(CHEST) && ledger.Taken(CHEST) && !ledger.Left(CHEST), "a taken chest is met and taken");
        Check(ledger.Refuse(LOCKED) == 0 && ledger.Met(LOCKED) && !ledger.Taken(LOCKED), "a refused chest is met");
        Check(!ledger.Leave(LOCKED), "a refused chest is never left");
        Check(ledger.Leave(CHEST), "a taken chest not reached or opened is left");
        Check(ledger.Left(CHEST) && !ledger.Taken(CHEST) && ledger.Met(CHEST), "left: met, no longer taken");
        Check(!ledger.Leave(CHEST), "a chest is left once");
        Check(ledger.Chests().size() == 2, "two chests in the stay");
    }

    // A new stay forgets the last one's chests; the rule off (stay 0) forgets them too
    {
        Ledger ledger;
        ledger.Begin(1000);
        ledger.Take(CHEST);
        ledger.Leave(CHEST);
        Check(ledger.Begin(2000) && ledger.Empty() && !ledger.Left(CHEST), "a new stay: the left chest is new again");
        ledger.Take(CHEST);
        Check(ledger.Begin(0) && ledger.Empty() && ledger.Stay() == 0, "the rule off: every chest forgotten");
        Check(!ledger.Begin(0), "off stays off");
        Check(ledger.Begin(2000) && !ledger.Met(CHEST), "the same status after a trip: a fresh stay");
    }

    // A full ledger forgets its oldest; a forgotten taken chest is named (its reach goes), a refused one is not
    {
        Ledger ledger;
        ledger.Begin(7);
        ledger.Take(1);
        for (std::uint64_t chest = 2; chest <= MAX_CHESTS; ++chest)
            ledger.Refuse(chest);
        Check(ledger.Chests().size() == MAX_CHESTS, "the ledger holds MAX_CHESTS");
        Check(ledger.Take(100) == 1, "full: the oldest, taken, is forgotten and named");
        Check(!ledger.Met(1) && ledger.Met(100) && ledger.Chests().size() == MAX_CHESTS, "bounded");
        Check(ledger.Refuse(101) == 0, "full: a refused oldest is forgotten unnamed");
        Check(ledger.Take(100) == 0 && ledger.Chests().size() == MAX_CHESTS, "a met chest is noted in place");
    }

    // Any other loot (planner PK.5): left after the third failure, for the stay it failed in
    {
        Failures::Time const start{std::chrono::hours(1)};
        Failures failures;
        Check(!failures.Failed(start, 1000) && !failures.Failed(start, 1000) && !failures.Left(), "two: tried again");
        Check(failures.Failed(start, 1000) && failures.Left(), "the third failure leaves it");
        Check(!failures.Over(start + std::chrono::hours(2), 1000), "the same stay: left however long it lasts");
        Check(failures.Over(start, 2000), "a new stay ends it");
        Check(failures.Over(start, 0), "the stay's end ends it");
        Check(!failures.Failed(start, 2000) && !failures.Left(), "ended: the count starts again");
    }

    // Without a stay it is left for LEFT_WITHOUT_STAY, a stay beginning or not
    {
        Failures::Time const start{std::chrono::hours(1)};
        Failures failures;
        for (int i = 0; i < LOOT_TRIES; ++i)
            failures.Failed(start, 0);
        Check(failures.Left(), "left without a stay");
        Check(!failures.Over(start + LEFT_WITHOUT_STAY - std::chrono::seconds(1), 0), "not before the bound");
        Check(!failures.Over(start, 1000), "a stay that begins does not end it");
        Check(failures.Over(start + LEFT_WITHOUT_STAY, 0), "over after the bound");
        Check(failures.Failed(start, 0), "a failure while left keeps it left");
        Check(failures.Over(start + LEFT_WITHOUT_STAY, 0), "and does not move the bound");
    }

    // The stay (planner PK.5b): a trip's, whatever carries the bot on it, or the work status's
    {
        std::uint32_t const trip = StayOf(true, 7, false, true, 7);
        Check(trip != 0, "a trip held is a stay");
        Check(StayOf(true, 7, true, false, 9000) == trip, "one stay for the whole trip, riding, flying or not");
        Check(StayOf(true, 8, false, true, 7) != trip, "the next trip is a new stay");
        Check(StayOf(false, 0, false, true, 7) != trip, "a status's start never reads as a trip's id");
        Check(StayOf(false, 0, false, true, 7) == 7 && StayOf(false, 0, false, true, 0) == 1, "work: from its start");
        Check(!StayOf(false, 0, true, true, 7) && !StayOf(false, 0, false, false, 7), "no work or a flight: none");
        Check(Looks(trip, true, false), "on a trip on foot the bot looks for chests");
        Check(!Looks(trip, true, true), "on a trip a bot that rides passes them");
        Check(Looks(7, false, true) && Looks(7, false, false) && !Looks(0, false, false), "at work it looks");
    }

    // The yards to the way ahead: to the piece, not to the line it lies on
    {
        Point const from{0.0f, 0.0f, 0.0f};
        Point const to{100.0f, 0.0f, 0.0f};
        auto const near = [](float yards, float expected) { return std::fabs(yards - expected) < 0.01f; };
        Check(near(YardsToWay({40.0f, 4.0f, 0.0f}, from, to), 4.0f), "beside the way: the yards off it");
        Check(near(YardsToWay({-30.0f, 0.0f, 0.0f}, from, to), 30.0f), "behind the bot: the yards to the bot");
        Check(near(YardsToWay({100.0f, 0.0f, 20.0f}, from, to), 20.0f), "above its end: the height counts");
        Check(near(YardsToWay({3.0f, 4.0f, 0.0f}, from, from), 5.0f), "a piece of no length");
    }

    std::printf("chest-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
