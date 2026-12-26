/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the item level awareness reads from what the bot wears (awareness-4 AU23; GearLevelRules.h).
// Invariants, written before the code:
//   1. all items whole: the value is the old PlayerbotAI::GetEquipGearScore arithmetic (a copy of it is the oracle);
//   2. every item broken: the value of a bot with nothing worn (0), as the engine removes a broken item's stats;
//   3. a broken item adds 0 and stays in the divisor, exactly as a missing item does;
//   4. a classic two-hander ignores the off-hand slot (divisor 16), a broken two-hander too; Titan's Grip does not;
//   5. a broken off-hand under a one-hand main keeps divisor 17;
//   6. monotone: breaking an item never raises the value.
// AU23b (AU.25), the factor on the learned worth (GearFactor), over 10,000 random sets and every weapon slot:
//   7. exactly 1 with nothing broken; never above 1;
//   8. one more broken item never raises it;
//   9. never below GEAR_FACTOR_FLOOR, which everything broken reaches in a role with a weapon;
//  10. the broken weapon costs a role that fights with it more than any other item of its item level or less (a ring);
//      in a role that does not, it counts as any item of its item level.
// AX15 (AX.7), the condition factor (ConditionFactor), over the same random sets:
//  11. not sick: the gear's factor; sick and whole: exactly 0.25; sick and broken: the product of the two.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/Awareness tests/gear-level-selftest.cpp

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "GearLevelRules.h"

namespace
{
using namespace GearLevelRules;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

// The oracle: PlayerbotAI::GetEquipGearScore's arithmetic as it was, over the same slots
uint32_t OldScore(Worn const& w)
{
    bool ignoreOffhand = false;
    Slot const& main = w.slots[SLOT_MAINHAND];
    Slot const& off = w.slots[SLOT_OFFHAND];
    if (main.present)
    {
        if (main.twoHand && !w.titanGrip)
            ignoreOffhand = true;
    }
    else if (!off.present)
        ignoreOffhand = true;
    uint32_t sum = 0;
    for (uint8_t i = 0; i < SLOT_END; ++i)
    {
        if (i == SLOT_BODY || i == SLOT_TABARD || (ignoreOffhand && i == SLOT_OFFHAND))
            continue;
        if (w.slots[i].present)
            sum += w.slots[i].itemLevel;
    }
    return sum / (ignoreOffhand ? 16 : 17);
}

Worn Full(bool twoHand, bool titan = false)
{
    Worn w;
    w.titanGrip = titan;
    for (uint8_t i = 0; i < SLOT_END; ++i)
        w.slots[i] = {true, 200u + i * 3u, false, false};
    w.slots[SLOT_MAINHAND].twoHand = twoHand;
    if (twoHand && !titan)
        w.slots[SLOT_OFFHAND].present = false;
    return w;
}

void BreakAll(Worn& w)
{
    for (Slot& s : w.slots)
        s.broken = true;
}

void Whole()
{
    for (bool twoHand : {false, true})
        for (bool titan : {false, true})
        {
            Worn const w = Full(twoHand, titan);
            Check(AverageItemLevel(w) == OldScore(w),
                  "whole: the old value (2H " + std::to_string(twoHand) + ", titan " + std::to_string(titan) + ")");
        }
    Worn none;
    Check(AverageItemLevel(none) == 0 && OldScore(none) == 0, "whole: nothing worn is 0");
    Worn mainOnly = Full(false);
    mainOnly.slots[SLOT_OFFHAND].present = false;
    Check(AverageItemLevel(mainOnly) == OldScore(mainOnly), "whole: a one-hand main and no off-hand, divisor 17");
}

void AllBroken()
{
    for (bool twoHand : {false, true})
    {
        Worn w = Full(twoHand);
        Check(AverageItemLevel(w) > 0, "all broken: the whole set is above 0 first");
        BreakAll(w);
        Check(AverageItemLevel(w) == 0,
              "all broken: the value of a bot with nothing worn, 2H " + std::to_string(twoHand));
    }
}

void Divisor()
{
    Worn w = Full(true);
    uint32_t const whole = AverageItemLevel(w);
    w.slots[SLOT_MAINHAND].broken = true;
    uint32_t sum = 0;
    for (uint8_t i = 0; i < SLOT_END; ++i)
        if (i != SLOT_BODY && i != SLOT_TABARD && i != SLOT_OFFHAND && i != SLOT_MAINHAND)
            sum += w.slots[i].itemLevel;
    Check(AverageItemLevel(w) == sum / 16, "2H broken: it adds 0, the divisor stays 16");
    Check(AverageItemLevel(w) < whole, "2H broken: lower than whole");

    Worn t = Full(true, true);
    uint32_t sumT = 0;
    t.slots[SLOT_MAINHAND].broken = true;
    for (uint8_t i = 0; i < SLOT_END; ++i)
        if (i != SLOT_BODY && i != SLOT_TABARD && i != SLOT_MAINHAND)
            sumT += t.slots[i].itemLevel;
    Check(AverageItemLevel(t) == sumT / 17, "2H with Titan's Grip, broken: divisor 17");

    Worn o = Full(false);
    uint32_t sumO = 0;
    o.slots[SLOT_OFFHAND].broken = true;
    for (uint8_t i = 0; i < SLOT_END; ++i)
        if (i != SLOT_BODY && i != SLOT_TABARD && i != SLOT_OFFHAND)
            sumO += o.slots[i].itemLevel;
    Check(AverageItemLevel(o) == sumO / 17, "off-hand broken under a 1H main: divisor 17");

    Worn m = Full(false);
    m.slots[SLOT_MAINHAND].broken = true;
    sumO = 0;
    for (uint8_t i = 0; i < SLOT_END; ++i)
        if (i != SLOT_BODY && i != SLOT_TABARD && i != SLOT_MAINHAND)
            sumO += m.slots[i].itemLevel;
    Check(AverageItemLevel(m) == sumO / 17, "1H main broken, off-hand worn: divisor 17");
}

uint32_t Next()
{
    static uint32_t state = 20261222u;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
}

Worn RandomWorn(bool whole)
{
    Worn w;
    for (Slot& slot : w.slots)
    {
        slot.present = Next() % 5 != 0;
        slot.itemLevel = Next() % 20 ? 1 + Next() % 280 : 0;
        slot.broken = !whole && Next() % 3 == 0;
    }
    return w;
}

void Factor()
{
    constexpr int CASES = 10000;
    constexpr double EPS = 1e-12;
    int whole = 0;
    int rises = 0;
    int outside = 0;
    int weapon = 0;
    int others = 0;
    for (int i = 0; i < CASES; ++i)
        for (uint8_t weaponSlot : {SLOT_MAINHAND, SLOT_RANGED, SLOT_END})
        {
            whole += GearFactor(RandomWorn(true), weaponSlot) != 1.0;
            Worn w = RandomWorn(false);
            double const before = GearFactor(w, weaponSlot);
            outside += before > 1.0 || before < GEAR_FACTOR_FLOOR - EPS;
            w.slots[Next() % SLOT_END].broken = true;
            rises += GearFactor(w, weaponSlot) > before;

            Worn ring = RandomWorn(true);
            uint8_t const at = weaponSlot == SLOT_END ? SLOT_MAINHAND : weaponSlot;
            constexpr uint8_t SLOT_FINGER = 10;
            ring.slots[at] = {true, 100, false, false};
            ring.slots[SLOT_FINGER] = {true, weaponSlot == SLOT_END ? 100 : 100 + Next() % 180, false, false};
            Worn blade = ring;
            blade.slots[at].broken = true;
            ring.slots[SLOT_FINGER].broken = true;
            double const withBlade = GearFactor(blade, weaponSlot);
            double const withRing = GearFactor(ring, weaponSlot);
            if (weaponSlot == SLOT_END)
                others += withBlade != withRing;
            else
                weapon += withBlade >= withRing;
        }
    Check(whole == 0, "factor: exactly 1 with nothing broken");
    Check(rises == 0, "factor: one more broken item never raises it");
    Check(outside == 0, "factor: within its floor and 1");
    Check(weapon == 0, "factor: the broken weapon costs its role more than a ring, a better ring too");
    Check(others == 0, "factor: a role that does not fight with it loses as for any item");

    Worn all = Full(false);
    BreakAll(all);
    Check(std::fabs(GearFactor(all, SLOT_MAINHAND) - GEAR_FACTOR_FLOOR) < EPS, "factor: everything broken, the floor");
    Check(GearFactor(Worn{}, SLOT_MAINHAND) == 1.0, "factor: nothing worn is nothing broken");

    constexpr uint8_t WARRIOR = 1;
    constexpr uint8_t MAGE = 8;
    Check(WeaponSlotOf(true, WARRIOR) == SLOT_MAINHAND && WeaponSlotOf(false, HUNTER) == SLOT_RANGED &&
              WeaponSlotOf(true, HUNTER) == SLOT_RANGED && WeaponSlotOf(true, DRUID) == SLOT_END &&
              WeaponSlotOf(false, MAGE) == SLOT_END,
          "factor: the weapon by role: main hand, a hunter's ranged, none for druids and casters");
}

void Monotone()
{
    for (bool twoHand : {false, true})
    {
        Worn w = Full(twoHand);
        bool ok = true;
        uint32_t last = AverageItemLevel(w);
        for (uint8_t i = 0; i < SLOT_END; ++i)
        {
            w.slots[i].broken = true;
            uint32_t const now = AverageItemLevel(w);
            ok = ok && now <= last;
            last = now;
        }
        Check(ok && last == 0,
              "monotone: breaking one item after another never raises the value, 2H " + std::to_string(twoHand));
    }
}

void Condition()
{
    Check(ConditionFactor(Worn{}, SLOT_MAINHAND, true) == 0.25 && ConditionFactor(Worn{}, SLOT_END, false) == 1.0,
          "condition: whole and sick 0.25, whole and well 1");
    int well = 0;
    int sick = 0;
    for (int i = 0; i < 10000; ++i)
    {
        Worn const w = RandomWorn(false);
        uint8_t const slot = i % 2 ? SLOT_MAINHAND : SLOT_RANGED;
        well += ConditionFactor(w, slot, false) != GearFactor(w, slot);
        sick += std::fabs(ConditionFactor(w, slot, true) - GearFactor(w, slot) * 0.25) > 1e-12;
    }
    Check(!well, "condition: a well bot has its gear's factor, violations " + std::to_string(well));
    Check(!sick, "condition: broken and sick, the product, violations " + std::to_string(sick));
}
}  // namespace

int main()
{
    Whole();
    AllBroken();
    Divisor();
    Monotone();
    Factor();
    Condition();
    std::printf("gear-level: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
