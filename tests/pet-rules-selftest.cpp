/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the pet's rules (src/Bot/Engine/PetRules.h, combat-foundation CF19b, CF.306, CF.307): the attack
// order against an independent oracle over its whole input grid, one named case per guard (stay, passive, a follow on
// its way back, a held target, the pet's own channel, the bot not attacking, the same victim, the dungeon clause, a
// weak creature no player has damaged) and a mutant per guard that the cases refuse; the one order per target over
// sequences of checks (another target or pet, a held target, a pet called back, a refused order) with its mutants
// (never forgets, forgets at once); the autocast rule (a taunt off by an able tank, an area damage off while the fight
// holds a unit, another focus spell off while the pet's taunt needs the focus, the disabled list) with its mutants; the
// focus line; the area damage test over effect facts; the inputs' key (another pet is another key) and what resends the
// pet bar. Exit code 1 on a failed check.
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
    std::array<bool, 11> const refuses = {
        !f.botAttacksTarget,
        f.petOnTarget,
        f.passive,
        f.stay,
        f.returning && f.commandFollow,
        f.channelling,
        f.targetHeld,
        f.dungeonOutOfCombat,
        f.weakUntouched,
        f.holdPending,
        f.pullWaits,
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
    f.weakUntouched = bits & 512;
    f.holdPending = bits & 1024;
    f.pullWaits = bits & 2048;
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
    with(
        "a weak creature no player has damaged (the bot's hit comes first): none",
        [](OrderFacts& f) { f.weakUntouched = true; }, false);
    with("the bot holds a neighbour first: none", [](OrderFacts& f) { f.holdPending = true; }, false);
    with("the pulled target still near its group: none", [](OrderFacts& f) { f.pullWaits = true; }, false);
    return cases;
}

void Orders()
{
    std::vector<OrderCase> const cases = OrderCases();
    for (OrderCase const& c : cases)
        Check(PetRules::Orders(c.facts) == c.orders, c.name);

    int wrong = 0;
    for (unsigned bits = 0; bits < 4096; ++bits)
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
    Check(refused(without([](OrderFacts& f) { f.pullWaits = false; })), "mutant refused: the pull's wait ignored");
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
    Check(refused(without([](OrderFacts& f) { f.weakUntouched = false; })),
          "mutant refused: a weak creature no player has damaged ordered");
    Check(refused(without([](OrderFacts& f) { f.holdPending = false; })), "mutant refused: a hold to come ignored");
    Check(PetRules::Weak(42.0f, 14.0f) && !PetRules::Weak(43.0f, 14.0f) && !PetRules::Weak(955.0f, 40.0f),
          "weak: three of the pet's swings kill it, an equal creature is not");
}

// One check of the trigger in a fight at one or two targets: what it sees, and whether an order goes out
struct OrderStep
{
    std::uint64_t target = 1;
    std::uint64_t pet = 7;
    bool held = false;        // the target under a breakable control
    bool calledBack = false;  // before the check: follow, a control's call-off or a new fight cleared the order
    bool refused = false;     // the core refuses the order
    bool orders = false;
};

struct SentCase
{
    std::string name;
    std::vector<OrderStep> steps;
};

std::vector<SentCase> SentCases()
{
    OrderStep const first{.orders = true};
    OrderStep const again{};
    return {
        {"the pet loses its target again and again: one order", {first, again, again, again}},
        {"another target: a new order, and one more back at the first",
         {first, {.target = 2, .orders = true}, {.target = 2}, first, again}},
        {"no target between: a new order", {first, {.target = 0}, first, again}},
        {"another pet: a new order", {first, {.pet = 8, .orders = true}, {.pet = 8}}},
        {"no living pet between: a new order", {first, {.pet = 0}, first, again}},
        {"the target held, then free: a new order", {first, {.held = true}, first, again}},
        {"a pet called back: a new order", {first, again, {.calledBack = true, .orders = true}, again}},
        {"an order the core refuses: repeated until it goes",
         {{.refused = true, .orders = true}, {.refused = true, .orders = true}, first, again}},
    };
}

using SentRule = std::function<SentOrder(SentOrder const&, std::uint64_t, std::uint64_t, bool)>;

// The trigger and the action as they use the rule (PetAttackTrigger::IsActive, PetAttackAction::Execute)
bool Holds(SentCase const& c, SentRule const& stillSent)
{
    SentOrder sent;
    for (OrderStep const& step : c.steps)
    {
        if (step.calledBack)
            sent = {};
        sent = stillSent(sent, step.target, step.pet, step.held);
        bool const orders = step.target && step.pet && !step.held && !sent.target;
        if (orders != step.orders)
            return false;
        if (orders && !step.refused)
            sent = {step.target, step.pet};
    }
    return true;
}

void SentOrders()
{
    std::vector<SentCase> const cases = SentCases();
    for (SentCase const& c : cases)
        Check(Holds(c, StillSent), c.name);

    auto refused = [&](SentRule const& mutant)
    {
        for (SentCase const& c : cases)
            if (!Holds(c, mutant))
                return true;
        return false;
    };
    using Id = std::uint64_t;
    Check(refused([](SentOrder const& s, Id, Id, bool) { return s; }), "mutant refused: never forgets");
    Check(refused([](SentOrder const&, Id, Id, bool) { return SentOrder{}; }), "mutant refused: forgets at once");
    Check(refused([](SentOrder const& s, Id, Id p, bool h) { return StillSent(s, s.target, p, h); }),
          "mutant refused: another target ignored");
    Check(refused([](SentOrder const& s, Id t, Id, bool h) { return StillSent(s, t, s.pet, h); }),
          "mutant refused: another pet ignored");
    Check(refused([](SentOrder const& s, Id t, Id p, bool) { return StillSent(s, t, p, false); }),
          "mutant refused: a held target ignored");
}

struct AutocastCase
{
    std::string name;
    AutocastFacts facts;
    bool on;
};

void Autocasts()
{
    // disabled, taunt, ableTank, areaDamage, held, costsFocus, focusShort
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
        {"a focus attack, the focus short: off", {false, false, false, false, false, true, true}, false},
        {"a focus attack with enough focus: on", {false, false, false, false, false, true, false}, true},
        {"the taunt, the focus short: on", {false, true, false, false, false, false, true}, true},
        {"a spell without a focus cost, the focus short: on", {false, false, false, false, false, false, true}, true},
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
    { return !f.disabled && !(f.taunt && f.ableTank) && !(f.areaDamage && f.held) && !(f.costsFocus && f.focusShort); };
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
    Check(refused([&](AutocastFacts const& f) { return oracle(f) || (f.costsFocus && f.focusShort && !f.disabled); }),
          "mutant refused: a focus attack kept while the focus is short");
    Check(refused([&](AutocastFacts const& f) { return oracle(f) && !(f.taunt && f.focusShort); }),
          "mutant refused: the taunt held too");
    Check(refused([&](AutocastFacts const& f) { return oracle(f) && !f.focusShort; }),
          "mutant refused: every spell held while the focus is short");
    Check(refused([&](AutocastFacts const& f) { return oracle(f) && !f.costsFocus; }),
          "mutant refused: a focus attack never cast");
}

void FocusLine()
{
    auto const holds = [](std::function<bool(std::uint32_t)> const& isShort)
    { return isShort(0) && isShort(25) && isShort(39) && !isShort(40) && !isShort(100); };
    Check(holds(FocusShort), "short at 39 focus, enough at 40: a strike and the next Growl");
    Check(!holds([](std::uint32_t focus) { return focus < STRIKE_FOCUS; }), "mutant refused: the line at the strike");
    Check(!holds([](std::uint32_t focus) { return focus <= GROWL_FOCUS + STRIKE_FOCUS; }),
          "mutant refused: short at 40 too");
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
    using Key = std::function<std::uint64_t(bool, bool, bool)>;
    auto const keysOf = [](Key const& key)
    {
        std::vector<std::uint64_t> keys;
        for (unsigned bits = 0; bits < 8; ++bits)
            keys.push_back(key(bits & 1, bits & 2, bits & 4));
        return keys;
    };
    auto const distinct = [](std::vector<std::uint64_t> const& keys)
    {
        for (std::size_t i = 0; i < keys.size(); ++i)
            for (std::size_t j = i + 1; j < keys.size(); ++j)
                if (keys[i] == keys[j])
                    return false;
        return true;
    };
    auto const now = [](bool tank, bool held, bool focus) { return Inputs(7, tank, held, focus); };
    std::vector<std::uint64_t> const keys = keysOf(now);
    Check(distinct(keys), "the eight inputs have eight keys");
    Check(!distinct(keysOf([&](bool tank, bool held, bool) { return now(tank, held, false); })),
          "mutant refused: the focus missing from the key");
    bool nonzero = true;
    for (std::uint64_t const k : keys)
        nonzero = nonzero && k != 0;
    nonzero = nonzero && Inputs(0, false, false, false) != 0;
    Check(nonzero, "no key reads as never applied (0): a new bot's first inputs apply");

    // KC33: a pet summoned in the fight, the inputs unchanged (a unit held before and after)
    auto const newPetApplies = [&](std::function<std::uint64_t(std::uint32_t, bool, bool, bool)> const& key)
    {
        bool applies = true;
        for (unsigned bits = 0; bits < 8; ++bits)
            for (std::uint32_t const other : {0u, 6u, 8u, 7u + 256u, 7u + (1u << 24)})
                applies = applies && key(7, bits & 1, bits & 2, bits & 4) != key(other, bits & 1, bits & 2, bits & 4);
        return applies;
    };
    Check(newPetApplies(Inputs), "another pet under the same inputs: another key, so the rule is applied to it");
    Check(!newPetApplies([](std::uint32_t, bool tank, bool held, bool focus) { return Inputs(0, tank, held, focus); }),
          "mutant refused: the pet missing from the key");
    Check(!newPetApplies([](std::uint32_t pet, bool tank, bool held, bool focus)
                         { return Inputs(pet & 0xFF, tank, held, focus); }),
          "mutant refused: the pet's counter cut to a byte");

    std::uint64_t const alone = now(false, false, false);
    std::uint64_t const aloneShort = now(false, false, true);
    Check(!ResendsBar(alone, aloneShort) && !ResendsBar(aloneShort, alone), "the focus alone: no new pet bar");
    Check(ResendsBar(alone, now(true, false, false)), "an able tank: a new pet bar");
    Check(ResendsBar(aloneShort, now(false, true, false)), "a held unit and the focus: a new pet bar");
    Check(ResendsBar(alone, alone), "the same inputs (a spell learned): a new pet bar");
    Check(ResendsBar(alone, Inputs(8, false, false, true)), "another pet and the focus: a new pet bar");
    Check(ResendsBar(0, aloneShort), "nothing applied yet: a new pet bar");
}
}  // namespace

int main()
{
    Orders();
    SentOrders();
    Autocasts();
    FocusLine();
    AreaDamage();
    InputsKey();
    std::cout << "pet-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
