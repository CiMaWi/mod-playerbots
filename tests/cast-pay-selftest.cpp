/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of the cast gate's rule (combat-foundation CF9, CF.77; src/Bot/Engine/CastPayRules.h, INTERFACE §3.1):
// Clearcasting, a death rune covering, a reagent-free glyph, no ammunition, cheat power, an item's cast, a health cost,
// the core's order of the lacks, the refusal words and the power gate's points.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Engine tests/cast-pay-selftest.cpp

#include <cstdint>
#include <cstdio>
#include <string>

#include "CastPayRules.h"

namespace
{
using namespace CastPay;
using CombatTally::CastRefusal;

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

bool Pays(Cost const& c) { return !FirstLack(c).has_value(); }

bool Lacks(Cost const& c, Resource r)
{
    std::optional<Resource> const lack = FirstLack(c);
    return lack && *lack == r;
}

Cost Mana(std::int32_t cost, std::uint32_t current)
{
    Cost c;
    c.power = Resource::Mana;
    c.cost = cost;
    c.current = current;
    return c;
}

// A death knight's frost strike-like cost: one frost and one unholy rune
Cost Runes(std::array<Rune, RUNE_SLOTS> const& slots)
{
    Cost c;
    c.power = Resource::Runes;
    c.runeCost = true;
    c.runes = {0, 1, 1};
    c.slots = slots;
    return c;
}

constexpr std::uint8_t BLOOD = 0;
constexpr std::uint8_t FROST = 1;
constexpr std::uint8_t UNHOLY = 2;

void TestPower()
{
    Check(Lacks(Mana(300, 299), Resource::Mana) && Pays(Mana(300, 300)), "mana: the cost is paid at exactly the cost");
    // Clearcasting: CalcPowerCost applies the modifier, the cost is 0
    Check(Pays(Mana(0, 0)), "Clearcasting: a cost of 0 passes with no mana");
    Cost rage;
    rage.power = Resource::Rage;
    rage.cost = 150;
    rage.current = 149;
    Check(Lacks(rage, Resource::Rage) && RefusalOf(Resource::Rage) == CastRefusal::PowerGate,
          "rage below the cost: power_gate");
    Cost health;
    health.power = Resource::Health;
    health.cost = 500;
    health.current = 500;
    Check(Lacks(health, Resource::Health), "a health cost needs more health than the cost (CheckPower)");
    health.current = 501;
    Check(Pays(health), "a health cost paid with health to spare");
}

void TestRunes()
{
    std::array<Rune, RUNE_SLOTS> slots = {Rune{BLOOD, true},  Rune{BLOOD, true},  Rune{FROST, true},
                                          Rune{FROST, false}, Rune{UNHOLY, true}, Rune{UNHOLY, false}};
    Check(Pays(Runes(slots)), "runes: a ready rune of each kind pays");
    slots[2].ready = false;
    Check(Lacks(Runes(slots), Resource::Runes), "runes: no ready frost rune, no death rune: refused");
    slots[0] = Rune{DEATH_RUNE, true};
    Check(Pays(Runes(slots)), "a ready death rune covers the missing frost rune");
    slots[4].ready = false;
    Check(Lacks(Runes(slots), Resource::Runes), "one death rune covers one missing rune, not two");
    slots[1] = Rune{DEATH_RUNE, true};
    Check(Pays(Runes(slots)), "two death runes cover two");
    slots[0].ready = false;
    slots[1].ready = false;
    slots[2] = Rune{BLOOD, true};
    Check(Lacks(Runes(slots), Resource::Runes) && RefusalOf(Resource::Runes) == CastRefusal::PowerGate,
          "a blood rune does not pay frost: power_gate");
}

void TestItems()
{
    Cost c = Mana(100, 1000);
    c.reagentFree = false;
    c.reagentsHeld = false;
    Check(Lacks(c, Resource::Reagent) && RefusalOf(Resource::Reagent) == CastRefusal::Reagents,
          "a missing reagent: reagents");
    c.reagentFree = true;
    Check(Pays(c), "a reagent-free glyph (CanNoReagentCast): the missing reagent does not count");
    c.reagentFree = false;
    c.reagentsHeld = true;
    Check(Pays(c), "the reagents held");

    Cost shot;
    shot.power = Resource::Mana;
    shot.needsAmmo = true;
    shot.hasAmmo = false;
    Check(Lacks(shot, Resource::Ammo) && RefusalOf(Resource::Ammo) == CastRefusal::Reagents, "no ammunition: reagents");
    shot.hasAmmo = true;
    Check(Pays(shot), "ammunition held");

    Cost both = Mana(500, 0);
    both.reagentFree = false;
    both.reagentsHeld = false;
    Check(Lacks(both, Resource::Reagent), "the core's order: CheckItems' reagents before CheckPower's mana");
}

void TestCheatAndItem()
{
    Cost c = Mana(500, 0);
    c.cheatPower = true;
    Check(Pays(c), "cheat power: a cost above the power passes");
    std::array<Rune, RUNE_SLOTS> none{};
    Cost r = Runes(none);
    r.cheatPower = true;
    Check(Pays(r), "cheat power: runes pass");
    c.reagentFree = false;
    c.reagentsHeld = false;
    Check(Lacks(c, Resource::Reagent), "cheat power does not provide reagents (CheckItems)");

    Cost item = Mana(500, 0);
    item.itemCast = true;
    Check(Pays(item), "an item's cast pays no power");
}

void TestPoints()
{
    Check(NotePoints(Resource::Mana, 150, 10000) == 2 && NotePoints(Resource::Mana, 100, 10000) == 1 &&
              NotePoints(Resource::Mana, 0, 10000) == 1,
          "mana: percent of the maximum, rounded up, at least 1");
    Check(NotePoints(Resource::Rage, 150, 1000) == 15 && NotePoints(Resource::Rage, 155, 1000) == 16 &&
              NotePoints(Resource::RunicPower, 400, 1000) == 40,
          "rage and runic power: points from the core's tenths, rounded up");
    Check(NotePoints(Resource::Energy, 60, 100) == 60 && NotePoints(Resource::Runes, 0, 0) == 1,
          "energy as it is; a rune note is 1");
    Check(NotePoints(Resource::Health, 500, 10000) == 5 && NotePoints(Resource::Mana, 10, 0) == 1,
          "health in percent; no maximum: 1");
}
}  // namespace

int main()
{
    TestPower();
    TestRunes();
    TestItems();
    TestCheatAndItem();
    TestPoints();
    std::printf("cast-pay selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
