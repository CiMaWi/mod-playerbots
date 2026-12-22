/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the chest rule's ledger (src/Mgr/Item/ChestRules.h, questing-3 QT41): a chest is judged once per stay
// (taken or refused), a taken chest is tried once (left after a failed walk or open, never left twice, a refused one
// never left), a new stay forgets the last one's chests, stay 0 (the rule off: a trip, a flight, no work status)
// forgets them too, and a full ledger forgets its oldest, naming a taken one so its reach can go. Which objects the
// rule takes and whether the bot walks, opens and loots is the live test (quest-objectives chest cases, QT41b).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Mgr/Item tests/chest-rules-selftest.cpp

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

    std::printf("chest-rules: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
