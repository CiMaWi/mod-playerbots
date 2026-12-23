/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of src/Ai/Class/Rogue/RogueOpeningRules.h: a rogue's opening on a player (PvP class matchups VM11)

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
    Check(hold.Waits(false, 10000), "out of reach: waits");
    Check(hold.Waits(false, 60000), "out of reach: waits however long");
    Check(hold.Waits(true, 60100), "just in reach: waits");
    Check(hold.Waits(true, 61000), "0.9 s in reach: waits");
    Check(!hold.Waits(true, 61600), "1.5 s in reach: the bot goes on");
    Check(!hold.Waits(true, 62000), "and stays free while in reach");
    Check(hold.Waits(false, 62100), "the target got away: waits again");
    Check(hold.Waits(true, 62200), "back in reach: a new chance for the opener");

    rogue::OpeningHold again;
    again.Waits(true, 1000);
    Check(again.Waits(true, 60000), "a later fight counts anew");

    rogue::OpeningHold wrap;
    Check(wrap.Waits(true, 0xFFFFFF00u), "before the clock wraps: waits");
    Check(wrap.Waits(true, 0x00000100u), "over the wrap, 0.5 s: waits");
    Check(!wrap.Waits(true, 0x000004E8u), "over the wrap, 1.5 s: goes on");

    rogue::OpeningHold zero;
    Check(zero.Waits(true, 0), "at clock zero: waits");
    Check(zero.Waits(true, 900), "0.9 s after clock zero: waits");
}

void TestSecondOpening()
{
    Check(rogue::OpensAgain(60.0f, true), "60 % under attack: opens again");
    Check(!rogue::OpensAgain(61.0f, true), "above: not yet");
    Check(!rogue::OpensAgain(30.0f, false), "no player attacks: no");
}

void TestWeapon()
{
    int count = 0;
    for (std::uint8_t c = 0; c < 12; ++c)
        count += rogue::LivesByWeapon(c);
    Check(count == 5, "five classes live by the weapon");
    Check(rogue::LivesByWeapon(1) && !rogue::LivesByWeapon(8) && !rogue::LivesByWeapon(11), "warrior; no mage, druid");
}
}  // namespace

int main()
{
    TestHold();
    TestSecondOpening();
    TestWeapon();
    std::printf("rogue-opening: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
