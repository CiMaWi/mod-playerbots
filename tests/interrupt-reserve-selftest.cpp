/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of what a bot keeps back for an interrupt that waits for its reaction alone (class-combat-2 KD17;
// src/Bot/Skill/InterruptReserve.h): runes, rage, energy, mana and runic power, and mutants of the rule.
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /I src/Bot/Engine /I src/Bot/Skill tests/interrupt-reserve-selftest.cpp

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "InterruptReserve.h"

namespace
{
using CastPay::Cost;
using CastPay::DEATH_RUNE;
using CastPay::Resource;
using CastPay::Rune;
using CastPay::RUNE_KINDS;
using CastPay::RUNE_SLOTS;

constexpr std::uint8_t BLOOD = 0;
constexpr std::uint8_t FROST = 1;
constexpr std::uint8_t UNHOLY = 2;

using Slots = std::array<Rune, RUNE_SLOTS>;
using Rule = bool (*)(bool, Cost const&, Cost const&);

int passed = 0;
int failed = 0;

void Check(bool pass, std::string const& name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name.c_str());
    (pass ? passed : failed)++;
}

Cost Power(Resource power, std::int32_t cost, std::uint32_t current, std::int32_t extra = 0)
{
    Cost c;
    c.power = power;
    c.cost = cost;
    c.current = current;
    c.extra = extra;
    return c;
}

Cost Runes(std::array<std::int32_t, RUNE_KINDS> const& runes, Slots const& slots)
{
    Cost c;
    c.power = Resource::Runes;
    c.runeCost = true;
    c.runes = runes;
    c.slots = slots;
    return c;
}

struct Case
{
    std::string name;
    bool waits;
    Cost interrupt;
    Cost cast;
    bool held;
};

std::vector<Case> Cases()
{
    Slots const oneBlood = {Rune{BLOOD, true},  Rune{BLOOD, false}, Rune{FROST, true},
                            Rune{FROST, false}, Rune{UNHOLY, true}, Rune{UNHOLY, false}};
    Slots twoBlood = oneBlood;
    twoBlood[1].ready = true;
    Slots bloodAndDeath = oneBlood;
    bloodAndDeath[3] = Rune{DEATH_RUNE, true};
    Slots deathOnly = oneBlood;
    deathOnly[0].ready = false;
    deathOnly[3] = Rune{DEATH_RUNE, true};
    Slots deathNoFrost = deathOnly;
    deathNoFrost[2].ready = false;
    Slots noBlood = oneBlood;
    noBlood[0].ready = false;

    std::array<std::int32_t, RUNE_KINDS> const blood = {1, 0, 0};
    std::array<std::int32_t, RUNE_KINDS> const frostUnholy = {0, 1, 1};
    Resource const rage = Resource::Rage;
    Resource const energy = Resource::Energy;
    Resource const mana = Resource::Mana;
    Resource const runic = Resource::RunicPower;

    return {
        {"runes: the last blood rune is kept", true, Runes(blood, oneBlood), Runes(blood, oneBlood), true},
        {"runes: a second blood rune is free", true, Runes(blood, twoBlood), Runes(blood, twoBlood), false},
        {"runes: a death rune pays the interrupt after a blood strike", true, Runes(blood, bloodAndDeath),
         Runes(blood, bloodAndDeath), false},
        {"runes: the last death rune is kept from a blood strike", true, Runes(blood, deathOnly),
         Runes(blood, deathOnly), true},
        {"runes: a frost and unholy strike pays with its own kinds and leaves the death rune", true,
         Runes(blood, deathOnly), Runes(frostUnholy, deathOnly), false},
        {"runes: a strike short of frost would take the death rune", true, Runes(blood, deathNoFrost),
         Runes(frostUnholy, deathNoFrost), true},
        {"runes: no blood rune now, so nothing is kept", true, Runes(blood, noBlood), Runes(frostUnholy, noBlood),
         false},
        {"runes: runic power spent is no rune", true, Runes(blood, oneBlood), Power(runic, 400, 400), false},
        {"runic power: a rune strike spends none", true, Power(runic, 200, 200), Runes(blood, oneBlood), false},
        {"runic power: the dump is held", true, Power(runic, 200, 500), Power(runic, 400, 500), true},
        {"rage: 15 of 20 leaves 5 for a cost of 10", true, Power(rage, 100, 200), Power(rage, 150, 200), true},
        {"rage: 15 of 25 leaves exactly the cost", true, Power(rage, 100, 250), Power(rage, 150, 250), false},
        {"rage: Execute's effect takes the rest", true, Power(rage, 100, 350), Power(rage, 150, 350, 150), true},
        {"rage: Execute with rage beyond its 30", true, Power(rage, 100, 400), Power(rage, 150, 400, 150), false},
        {"rage: Execute under Sudden Death leaves the interrupt's 10", true, Power(rage, 100, 350),
         Power(rage, 150, 350, 100), false},
        {"rage: Execute under Sudden Death refills to 10", true, Power(rage, 100, 200), Power(rage, 150, 200, -50),
         false},
        {"rage: a cast that is free", true, Power(rage, 100, 100), Power(rage, 0, 100), false},
        {"energy: 45 of 60 leaves 15 for a cost of 25", true, Power(energy, 25, 60), Power(energy, 45, 60), true},
        {"energy: 45 of 70 leaves exactly the cost", true, Power(energy, 25, 70), Power(energy, 45, 70), false},
        {"mana: the last mana is kept", true, Power(mana, 300, 900), Power(mana, 700, 900), true},
        {"mana: a full bar pays both", true, Power(mana, 300, 9000), Power(mana, 700, 9000), false},
        {"no interrupt waits: nothing is held", false, Power(rage, 100, 200), Power(rage, 150, 200), false},
        {"no interrupt waits: no rune is held", false, Runes(blood, oneBlood), Runes(blood, oneBlood), false},
        {"the interrupt cannot be paid now: nothing is held", true, Power(energy, 25, 20), Power(energy, 20, 20),
         false},
        {"the cast cannot be paid: the cast gate refuses it", true, Power(energy, 25, 30), Power(energy, 45, 30),
         false},
        {"another power: a health cost takes no mana", true, Power(mana, 300, 300), Power(Resource::Health, 500, 4000),
         false},
    };
}

// The cases a rule gets wrong
int Wrong(Rule rule)
{
    int wrong = 0;
    for (Case const& c : Cases())
        if (rule(c.waits, c.interrupt, c.cast) != c.held)
            ++wrong;
    return wrong;
}

bool AlwaysReserves(bool, Cost const& interrupt, Cost const& cast)
{
    return InterruptReserve::Holds(true, interrupt, cast);
}

bool OnlyDeathKnights(bool waits, Cost const& interrupt, Cost const& cast)
{
    return interrupt.runeCost && InterruptReserve::Holds(waits, interrupt, cast);
}

bool HoldsWhateverCosts(bool waits, Cost const& interrupt, Cost const& cast)
{
    return waits && !CastPay::FirstLack(interrupt) && (cast.cost > 0 || cast.runeCost);
}

bool HoldsWhenUnpayable(bool waits, Cost const& interrupt, Cost const& cast)
{
    return waits && !CastPay::FirstLack(cast) &&
           CastPay::FirstLack(InterruptReserve::After(interrupt, cast)).has_value();
}

bool ForgetsTheEffect(bool waits, Cost const& interrupt, Cost const& cast)
{
    Cost plain = cast;
    plain.extra = 0;
    return InterruptReserve::Holds(waits, interrupt, plain);
}
}  // namespace

int main()
{
    for (Case const& c : Cases())
        Check(InterruptReserve::Holds(c.waits, c.interrupt, c.cast) == c.held, c.name);

    Check(Wrong(AlwaysReserves) > 0, "mutant refused: a standing reserve");
    Check(Wrong(OnlyDeathKnights) > 0, "mutant refused: death knights only");
    Check(Wrong(HoldsWhateverCosts) > 0, "mutant refused: every cast that costs is held");
    Check(Wrong(HoldsWhenUnpayable) > 0, "mutant refused: a reserve for an interrupt the bot cannot pay now");
    Check(Wrong(ForgetsTheEffect) > 0, "mutant refused: what the effect takes beyond the cost is forgotten");

    std::printf("interrupt-reserve selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
