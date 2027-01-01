/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of src/Ai/Class/Rogue/RogueOpeningRules.h: a rogue's opening on a player (PvP class
// matchups VM11) or a creature

#include <cstdio>

#include "RogueOpeningRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ++(ok ? passed : failed);
    if (!ok)
        std::printf("FAIL %s\n", what);
}

void TestHold()
{
    rogue::OpeningHold hold;
    Check(hold.Waits(false, 100, 10000), "out of reach: waits");
    Check(hold.Waits(false, 100, 60000), "out of reach: waits however long");
    Check(hold.Waits(true, 100, 60100), "just in reach: waits");
    Check(hold.Waits(true, 100, 61000), "0.9 s in reach: waits");
    Check(!hold.Waits(true, 100, 61600), "1.5 s in reach: the bot goes on");
    Check(!hold.Waits(true, 100, 62000), "and stays free while in reach");
    Check(hold.Waits(false, 100, 62100), "the target got away: waits again");
    Check(hold.Waits(true, 100, 62200), "back in reach: a new chance for the opener");

    rogue::OpeningHold again;
    again.Waits(true, 100, 1000);
    Check(again.Waits(true, 100, 60000), "a later fight counts anew");

    // Looks a regular check apart are one approach
    rogue::OpeningHold slow;
    Check(slow.Waits(true, 100, 1000) && slow.Waits(true, 100, 2210) && !slow.Waits(true, 100, 3420),
          "asked every 1.2 s: goes on after 1.5 s");

    rogue::OpeningHold tired;
    Check(tired.Waits(true, 20, 5000), "in reach without energy: waits");
    Check(tired.Waits(true, 20, 5900) && tired.Waits(true, 40, 6800) && tired.Waits(true, 50, 7700),
          "2.7 s, still short of energy: waits on");
    rogue::OpeningHold drained = tired;
    Check(!tired.Waits(true, 60, 7800), "energy for an opener and none landed: goes on");
    Check(drained.Waits(true, 59, 9500) && drained.Waits(true, 59, 10900), "from empty the energy takes 6 s: waits on");
    Check(!drained.Waits(true, 59, 11000), "6 s without energy: goes on");

    rogue::OpeningHold wrap;
    Check(wrap.Waits(true, 100, 0xFFFFFF00u), "before the clock wraps: waits");
    Check(wrap.Waits(true, 100, 0x00000100u), "over the wrap, 0.5 s: waits");
    Check(!wrap.Waits(true, 100, 0x000004E8u), "over the wrap, 1.5 s: goes on");

    rogue::OpeningHold zero;
    Check(zero.Waits(true, 100, 0), "at clock zero: waits");
    Check(zero.Waits(true, 100, 900), "0.9 s after clock zero: waits");
}

void TestOpenerHolds()
{
    Check(rogue::HoldsForOpener(true, true, true) && rogue::HoldsForOpener(true, true, false) &&
              rogue::HoldsForOpener(true, false, true) && rogue::HoldsForOpener(true, false, false),
          "player: held, whatever the spell and the openers");
    Check(rogue::HoldsForOpener(false, true, true), "creature: a melee spell is held");
    Check(!rogue::HoldsForOpener(false, false, true), "creature: a ranged spell is not held");
    Check(!rogue::HoldsForOpener(false, true, false), "creature: nothing is held without a known opener");
}

void TestSecondOpening()
{
    Check(rogue::OpensAgain(60.0f, true), "60 % under attack: opens again");
    Check(!rogue::OpensAgain(61.0f, true), "above: not yet");
    Check(!rogue::OpensAgain(30.0f, false), "no player attacks: no");
}

// Asked again when the points are spent: a Vanish of the same look puts the rogue into stealth after the row's trigger
void TestOpenerEnergy()
{
    Check(rogue::EnergyIsOpeners(true, true), "stealthed before a player: the energy is the opener's");
    Check(!rogue::EnergyIsOpeners(true, false), "seen: free");
    Check(!rogue::EnergyIsOpeners(false, true), "stealthed before a creature: free");
}

}  // namespace

int main()
{
    TestHold();
    TestOpenerHolds();
    TestSecondOpening();
    TestOpenerEnergy();
    std::printf("rogue-opening: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
