/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the pet's rules (src/Bot/Engine/PetRules.h, combat-foundation CF19b, CF.306, CF.307): the attack
// order against an independent oracle over its whole input grid, one named case per guard (stay, passive, a follow on
// its way back, a held target, the pet's own channel, the bot not attacking, the same victim, the dungeon clause) and
// a mutant per guard that the cases refuse; the autocast rule (a taunt off by an able tank, an area damage off while
// the fight holds a unit, the disabled list) with its mutants; the area damage test over effect facts; the inputs'
// key. Exit code 1 on a failed check.
#include <array>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "PetRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << what << "\n";
}

using namespace PetRules;

// The oracle: each refusing fact as a list, written apart from Orders
bool OrderOracle(OrderFacts const& f)
{
    std::array<bool, 8> const refuses = {
        !f.botAttacksTarget, f.petOnTarget,        f.passive, f.stay, f.returning && f.commandFollow, f.channelling,
        f.targetHeld,        f.dungeonOutOfCombat,
    };
    for (bool const r : refuses)
        if (r)
            return false;
    return true;
}

OrderFacts FromBits(unsigned bits)
{
    OrderFacts f;
    f.botAttacksTarget = bits & 1;
    f.petOnTarget = bits & 2;
    f.passive = bits & 4;
    f.stay = bits & 8;
    f.returning = bits & 16;
    f.commandFollow = bits & 32;
    f.channelling = bits & 64;
    f.targetHeld = bits & 128;
    f.dungeonOutOfCombat = bits & 256;
    return f;
}

struct OrderCase
{
    std::string name;
    OrderFacts facts;
    bool orders;
};

std::vector<OrderCase> OrderCases()
{
    OrderFacts const base{true};
    std::vector<OrderCase> cases = {{"the bot attacks its target, the pet is elsewhere: ordered", base, true}};
    auto with = [&](std::string const& name, std::function<void(OrderFacts&)> const& set, bool orders)
    {
        OrderFacts f = base;
        set(f);
        cases.push_back({name, f, orders});
    };
    with("the bot not attacking its target: none", [](OrderFacts& f) { f.botAttacksTarget = false; }, false);
    with("the pet already on the target: none", [](OrderFacts& f) { f.petOnTarget = true; }, false);
    with("a passive pet: none", [](OrderFacts& f) { f.passive = true; }, false);
    with("a pet told to stay: none", [](OrderFacts& f) { f.stay = true; }, false);
    with("a follow on its way back: none", [](OrderFacts& f) { f.returning = f.commandFollow = true; }, false);
    with("a pet returning by itself (no follow command): ordered", [](OrderFacts& f) { f.returning = true; }, true);
    with(
        "a follow that has arrived (the core cleared returning): ordered",
        [](OrderFacts& f) { f.commandFollow = true; }, true);
    with("the pet channels (its own channel is never cut): none", [](OrderFacts& f) { f.channelling = true; }, false);
    with("the target under a breakable control: none", [](OrderFacts& f) { f.targetHeld = true; }, false);
    with(
        "grouped in a dungeon at a unit out of combat: none", [](OrderFacts& f) { f.dungeonOutOfCombat = true; },
        false);
    return cases;
}

void Orders()
{
    std::vector<OrderCase> const cases = OrderCases();
    for (OrderCase const& c : cases)
        Check(PetRules::Orders(c.facts) == c.orders, c.name);

    int wrong = 0;
    for (unsigned bits = 0; bits < 512; ++bits)
        if (PetRules::Orders(FromBits(bits)) != OrderOracle(FromBits(bits)))
            ++wrong;
    Check(wrong == 0, "the order over its whole grid against the oracle");

    // A mutant (one guard dropped) is refused when a named case tells it from the rule
    auto refused = [&](std::function<bool(OrderFacts const&)> const& mutant)
    {
        for (OrderCase const& c : cases)
            if (mutant(c.facts) != c.orders)
                return true;
        return false;
    };
    auto without = [](std::function<void(OrderFacts&)> const& clear)
    {
        return [clear](OrderFacts const& f)
        {
            OrderFacts g = f;
            clear(g);
            return OrderOracle(g);
        };
    };
    Check(refused(without([](OrderFacts& f) { f.stay = false; })), "mutant refused: stay ignored");
    Check(refused(without([](OrderFacts& f) { f.passive = false; })), "mutant refused: passive ignored");
    Check(refused(without([](OrderFacts& f) { f.returning = false; })), "mutant refused: a follow on its way ignored");
    Check(!refused(OrderOracle), "the oracle itself is not refused");
    Check(refused(
              [](OrderFacts const& f)
              {
                  OrderFacts g = f;
                  g.returning = g.returning || g.commandFollow;
                  return OrderOracle(g);
              }),
          "mutant refused: any follow command (arrived too) refuses");
    Check(refused(without([](OrderFacts& f) { f.targetHeld = false; })), "mutant refused: a held target ignored");
    Check(refused(without([](OrderFacts& f) { f.channelling = false; })), "mutant refused: the pet's channel ignored");
    Check(refused(without([](OrderFacts& f) { f.botAttacksTarget = true; })),
          "mutant refused: ordered while the bot does not attack");
    Check(refused(without([](OrderFacts& f) { f.petOnTarget = false; })), "mutant refused: the same victim ordered");
    Check(refused(without([](OrderFacts& f) { f.dungeonOutOfCombat = false; })),
          "mutant refused: the dungeon clause dropped");
}

struct AutocastCase
{
    std::string name;
    AutocastFacts facts;
    bool on;
};

void Autocasts()
{
    // disabled, taunt, ableTank, areaDamage, held
    std::vector<AutocastCase> const cases = {
        {"a plain spell: on", {}, true},
        {"a disabled spell: off", {true}, false},
        {"a disabled spell stays off alone", {true, false, false, false, false}, false},
        {"a taunt with an able tank: off", {false, true, true}, false},
        {"a taunt alone: on", {false, true, false}, true},
        {"a taunt while a unit is held (not an area): on", {false, true, false, false, true}, true},
        {"an area damage while a unit is held: off", {false, false, false, true, true}, false},
        {"an area damage with nothing held: on", {false, false, false, true, false}, true},
        {"an area damage with an able tank, nothing held: on", {false, false, true, true, false}, true},
        {"a single-target spell while a unit is held: on", {false, false, false, false, true}, true},
        {"a plain spell with an able tank: on", {false, false, true, false, false}, true},
    };
    for (AutocastCase const& c : cases)
        Check(Autocast(c.facts) == c.on, c.name);

    auto refused = [&](std::function<bool(AutocastFacts const&)> const& mutant)
    {
        for (AutocastCase const& c : cases)
            if (mutant(c.facts) != c.on)
                return true;
        return false;
    };
    auto oracle = [](AutocastFacts const& f)
    { return !f.disabled && !(f.taunt && f.ableTank) && !(f.areaDamage && f.held); };
    Check(!refused(oracle), "the oracle itself is not refused");
    Check(refused([&](AutocastFacts const& f) { return !(f.taunt && f.ableTank) && !(f.areaDamage && f.held); }),
          "mutant refused: the disabled list ignored");
    Check(refused([&](AutocastFacts const& f) { return !f.disabled && !(f.areaDamage && f.held); }),
          "mutant refused: a taunt kept with an able tank");
    Check(refused([&](AutocastFacts const& f) { return !f.disabled && !f.taunt && !(f.areaDamage && f.held); }),
          "mutant refused: a taunt off alone too");
    Check(refused([&](AutocastFacts const& f) { return !f.disabled && !(f.taunt && f.ableTank); }),
          "mutant refused: an area damage kept while a unit is held");
    Check(refused([&](AutocastFacts const& f)
                  { return !f.disabled && !(f.taunt && f.ableTank) && !(f.areaDamage && (f.held || f.ableTank)); }),
          "mutant refused: area damage off for every group fight");
    Check(refused([&](AutocastFacts const& f) { return !f.disabled && !(f.taunt && f.ableTank) && !f.held; }),
          "mutant refused: every autocast off while a unit is held");
}

void AreaDamage()
{
    using V = std::vector<EffectFacts>;
    // damage, area, chainTargets
    V const stomp = {{true, true, 0}};                     // Thunderstomp: damage at an area of a radius
    V const cleave = {{true, false, 2}};                   // Cleave: a weapon damage on a chain of two
    V const bolt = {{true, false, 0}};                     // Waterbolt: one target
    V const chainOne = {{true, false, 1}};                 // a chain of one is one target
    V const areaBuff = {{false, true, 0}};                 // an area without damage
    V const split = {{false, true, 0}, {true, false, 0}};  // the area and the damage on two effects
    V const later = {{false, false, 0}, {true, true, 0}};  // an area damage on the second effect
    Check(IsAreaDamage(stomp), "an area damage (a radius): area");
    Check(IsAreaDamage(cleave), "a damage on a chain of two: area");
    Check(!IsAreaDamage(bolt), "a single-target damage: not area");
    Check(!IsAreaDamage(chainOne), "a chain of one: not area");
    Check(!IsAreaDamage(areaBuff), "an area without damage: not area");
    Check(!IsAreaDamage(split), "the area and the damage on different effects: not area");
    Check(IsAreaDamage(later), "an area damage on a later effect: area");
    Check(!IsAreaDamage(V{}), "no effect: not area");

    auto crossEffects = [](std::span<EffectFacts const> e)
    {
        bool damage = false, area = false;
        for (EffectFacts const& x : e)
        {
            damage = damage || x.damage;
            area = area || x.area || x.chainTargets > 1;
        }
        return damage && area;
    };
    Check(crossEffects(split) != IsAreaDamage(split), "mutant refused: damage and area read across effects");
    auto chainAny = [](std::span<EffectFacts const> e)
    {
        for (EffectFacts const& x : e)
            if (x.damage && (x.area || x.chainTargets > 0))
                return true;
        return false;
    };
    Check(chainAny(chainOne) != IsAreaDamage(chainOne), "mutant refused: a chain of one counted as area");
}

void InputsKey()
{
    std::array<std::uint8_t, 4> const keys = {Inputs(false, false), Inputs(true, false), Inputs(false, true),
                                              Inputs(true, true)};
    bool distinct = true;
    for (std::size_t i = 0; i < keys.size(); ++i)
        for (std::size_t j = i + 1; j < keys.size(); ++j)
            distinct = distinct && keys[i] != keys[j];
    Check(distinct, "the four input pairs have four keys");
    bool nonzero = true;
    for (std::uint8_t const k : keys)
        nonzero = nonzero && k != 0;
    Check(nonzero, "no pair reads as never applied (0): a new bot's first pair applies");
}
}  // namespace

int main()
{
    Orders();
    Autocasts();
    AreaDamage();
    InputsKey();
    std::cout << "pet-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
