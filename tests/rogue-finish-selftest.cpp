/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Class combat KC16c-1 (KC.201): the combo-point spend rule, the rogue's and since KC17c-2 (KC.216) the cat's too
// (src/Ai/Base/Trigger/ComboFinishRules.h). The design's cases (one point held and a target that dies in the window, a
// target that outlives it, energy already at the cost, no points), the regen modifiers, the boundary and the guards;
// the cat's builders (Mangle (Cat) and Claw at 40 energy after Ferocity, Mangle at 34 after Improved Mangle: the
// window follows the class's builder cost); then properties over a grid (more health never spends,
// more energy never spends, more damage never holds, one point spends as five do). Every case and property is also
// run against wrong rules (mutants) and must fail on each: a check that passes a mutant proves nothing. Exit code 1
// on a failed check.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "ComboFinishRules.h"

using ComboFinishRules::Facts;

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

using Rule = std::function<bool(Facts const&)>;

bool Real(Facts const& f) { return ComboFinishRules::DiesBeforeNextPoint(f); }

// Mutants
// the base's old rule: three points held, the target dead within 3 s
bool MutOldBase(Facts const& f) { return f.comboPoints >= 3 && f.lifeS <= 3.0f; }
// no global cooldown in the window
bool MutNoGcd(Facts const& f)
{
    Facts g = f;
    g.gcdS = 0.0f;
    return Real(g);
}
// the energy held is ignored: the window always from empty
bool MutNoEnergy(Facts const& f)
{
    Facts g = f;
    g.energy = 0.0f;
    return Real(g);
}
// the regen modifiers are ignored: always the base 10 per second
bool MutBaseIncome(Facts const& f)
{
    Facts g = f;
    g.energyPerSecond = 10.0f;
    return Real(g);
}
// no point held is no guard
bool MutNoPoints(Facts const& f)
{
    Facts g = f;
    g.comboPoints = std::max<uint32_t>(1, f.comboPoints);
    return Real(g);
}
// the boundary exclusive
bool MutStrict(Facts const& f)
{
    return f.comboPoints > 0 && std::isfinite(f.lifeS) && f.lifeS > 0.0f && f.lifeS < ComboFinishRules::NextPointS(f);
}
// spends only from two points
bool MutTwoPoints(Facts const& f) { return f.comboPoints >= 2 && Real(f); }
// the rogue's Sinister Strike cost for every class: the class's builder ignored
bool MutRogueCost(Facts const& f)
{
    Facts g = f;
    g.builderCost = 45.0f;
    return Real(g);
}

// an unknown life counted as one: no estimate and no income would claim the death
bool MutNoEstimateGuard(Facts const& f)
{
    return f.comboPoints > 0 && f.lifeS > 0.0f && f.lifeS <= ComboFinishRules::NextPointS(f);
}

struct Named
{
    char const* name;
    Rule rule;
};

std::vector<Named> const MUTANTS = {{"old base rule", MutOldBase},
                                    {"no gcd", MutNoGcd},
                                    {"energy ignored", MutNoEnergy},
                                    {"base income", MutBaseIncome},
                                    {"no point guard", MutNoPoints},
                                    {"strict boundary", MutStrict},
                                    {"from two points", MutTwoPoints},
                                    {"rogue's cost", MutRogueCost},
                                    {"no estimate guard", MutNoEstimateGuard}};

Facts Make(uint32_t points, float health, float dps, float energy, float cost = 45.0f, float income = 10.0f)
{
    Facts f;
    f.comboPoints = points;
    f.lifeS = dps > 0.0f ? health / dps : std::numeric_limits<float>::infinity();
    f.energy = energy;
    f.builderCost = cost;
    f.energyPerSecond = income;
    f.gcdS = 1.0f;
    return f;
}

struct Case
{
    char const* name;
    Facts facts;
    bool spend;
};

// Sinister Strike 45 energy, 10 per second, one global cooldown of 1 s: from empty the next point is 5.5 s away
std::vector<Case> const CASES = {
    {"one point, empty energy, dead in 5 s of a 5.5 s window: spend", Make(1, 500.0f, 100.0f, 0.0f), true},
    {"one point, empty energy, dead in 10 s: build", Make(1, 1000.0f, 100.0f, 0.0f), false},
    {"one point, energy at the cost, dead in 1.5 s of a 1 s window: build", Make(1, 150.0f, 100.0f, 45.0f), false},
    {"one point, energy at the cost, dead in 0.8 s: spend", Make(1, 80.0f, 100.0f, 45.0f), true},
    {"two points, energy above the cost, dead in 0.8 s: spend", Make(2, 80.0f, 100.0f, 90.0f), true},
    {"no points, dead at once: nothing to spend", Make(0, 10.0f, 100.0f, 0.0f), false},
    {"no damage estimate: no claim", Make(3, 10.0f, 0.0f, 0.0f), false},
    {"no damage estimate and no income: no claim", Make(3, 10.0f, 0.0f, 0.0f, 45.0f, 0.0f), false},
    {"a dead target: no claim", Make(3, 0.0f, 100.0f, 0.0f), false},
    {"boundary: dead in exactly the 5.5 s window: spend", Make(1, 550.0f, 100.0f, 0.0f), true},
    {"20 per second (Adrenaline Rush), cost 40: window 3 s, dead in 4 s: build",
     Make(1, 400.0f, 100.0f, 0.0f, 40.0f, 20.0f), false},
    {"20 per second, cost 40: window 3 s, dead in 2.5 s: spend", Make(1, 250.0f, 100.0f, 0.0f, 40.0f, 20.0f), true},
    {"half the energy, 20 short of 45: window 3 s, dead in 2.8 s: spend", Make(4, 280.0f, 100.0f, 25.0f), true},
    {"no income and energy short: every point held is spent", Make(1, 100000.0f, 1.0f, 0.0f, 45.0f, 0.0f), true},
    {"five points, dead in 2 s: spend", Make(5, 200.0f, 100.0f, 0.0f), true},
    // the cat: Mangle (Cat) or Claw at 40 energy (Ferocity 5/5), 10 per second
    {"cat, cost 40, 20 energy: window 3 s, dead in 2.8 s: spend", Make(1, 280.0f, 100.0f, 20.0f, 40.0f), true},
    {"cat, cost 40, 20 energy: window 3 s, dead in 3.2 s: build", Make(1, 320.0f, 100.0f, 20.0f, 40.0f), false},
    {"cat, cost 40, at the cost: one global cooldown, dead in 0.9 s: spend", Make(3, 90.0f, 100.0f, 40.0f, 40.0f),
     true},
    {"cat, Mangle at 34 (Improved Mangle), from empty: window 4.4 s, dead in 5 s: build",
     Make(2, 500.0f, 100.0f, 0.0f, 34.0f), false},
    {"cat, Mangle at 34, from empty: window 4.4 s, dead in 4.2 s: spend", Make(2, 420.0f, 100.0f, 0.0f, 34.0f), true},
};

int CaseViolations(Rule const& rule, bool print)
{
    int bad = 0;
    for (Case const& c : CASES)
        if (rule(c.facts) != c.spend)
        {
            ++bad;
            if (print)
                std::cout << "  case: " << c.name << "\n";
        }
    return bad;
}

constexpr std::array<uint32_t, 6> POINTS = {0, 1, 2, 3, 4, 5};
constexpr std::array<float, 8> HEALTHS = {0.0f, 50.0f, 100.0f, 250.0f, 500.0f, 1000.0f, 5000.0f, 50000.0f};
constexpr std::array<float, 5> DPS = {0.0f, 20.0f, 100.0f, 400.0f, 2000.0f};
constexpr std::array<float, 6> ENERGIES = {0.0f, 10.0f, 30.0f, 45.0f, 60.0f, 100.0f};
constexpr std::array<float, 3> COSTS = {35.0f, 40.0f, 45.0f};
constexpr std::array<float, 4> INCOMES = {0.0f, 10.0f, 12.5f, 20.0f};

// The properties over the grid: more health (of a living target) never spends, more energy never spends, more damage
// never holds, one point spends as five do, none held never spends
int GridViolations(Rule const& rule)
{
    int bad = 0;
    for (float cost : COSTS)
        for (float income : INCOMES)
            for (float energy : ENERGIES)
                for (float dps : DPS)
                    for (size_t h = 0; h < HEALTHS.size(); ++h)
                        for (uint32_t points : POINTS)
                        {
                            Facts const f = Make(points, HEALTHS[h], dps, energy, cost, income);
                            bool const now = rule(f);
                            if (points == 0 && now)
                                ++bad;
                            if (points > 0 && now != rule(Make(5, HEALTHS[h], dps, energy, cost, income)))
                                ++bad;
                            if (HEALTHS[h] > 0.0f && h + 1 < HEALTHS.size() && !now &&
                                rule(Make(points, HEALTHS[h + 1], dps, energy, cost, income)))
                                ++bad;
                            if (!now && rule(Make(points, HEALTHS[h], dps, energy + 15.0f, cost, income)))
                                ++bad;
                            if (now && dps > 0.0f && !rule(Make(points, HEALTHS[h], dps * 2.0f, energy, cost, income)))
                                ++bad;
                        }
    return bad;
}

void Cases()
{
    Check(CaseViolations(Real, true) == 0, "the rule meets every case");
    Check(GridViolations(Real) == 0, "the rule keeps the grid's properties");
    for (Named const& m : MUTANTS)
        Check(CaseViolations(m.rule, false) + GridViolations(m.rule) > 0, std::string("mutant caught: ") + m.name);
}

// class-combat-3 KE1b: the finishers' Rupture by the target's life, and Slice and Dice's points (KE.2)
using ComboFinishRules::SliceFacts;
using RuptureRule = std::function<bool(bool, float)>;
using SliceRule = std::function<bool(SliceFacts const&)>;

struct RuptureCase
{
    char const* name;
    bool player;
    float lifeS;
    bool due;
};

std::vector<RuptureCase> const RUPTURE_CASES = {
    {"a creature with 8 s: no", false, 8.0f, false},
    {"a creature with 12 s: yes", false, 12.0f, true},
    {"a creature with 20 s: yes", false, 20.0f, true},
    {"a player with 8 s: as before", true, 8.0f, true},
};

int RuptureViolations(RuptureRule const& rule)
{
    int bad = 0;
    for (RuptureCase const& c : RUPTURE_CASES)
        bad += rule(c.player, c.lifeS) != c.due;
    return bad;
}

struct SliceCase
{
    char const* name;
    SliceFacts facts;  // has target, player, points, finish points, enemies, level, life
    bool due;
};

std::vector<SliceCase> const SLICE_CASES = {
    {"no target: as before", {false, false, 0, 4, 0, 10, 0.0f}, true},
    {"level 41, one creature, long life: never", {true, false, 2, 4, 1, 41, 100.0f}, false},
    {"level 42, one creature, 9 s: yes", {true, false, 2, 4, 1, 42, 9.0f}, true},
    {"level 42, one creature, 8 s: no", {true, false, 2, 4, 1, 42, 8.0f}, false},
    {"level 41, two enemies, 8 s: as before", {true, false, 2, 4, 2, 41, 8.0f}, true},
    {"a player, few points: as before", {true, true, 2, 4, 1, 20, 8.0f}, true},
    {"a player, full points: the finisher", {true, true, 4, 4, 1, 80, 100.0f}, false},
    {"a player among two, full points: the finisher", {true, true, 4, 4, 2, 80, 100.0f}, false},
};

int SliceViolations(SliceRule const& rule, bool print)
{
    int bad = 0;
    for (SliceCase const& c : SLICE_CASES)
        if (rule(c.facts) != c.due)
        {
            ++bad;
            if (print)
                std::cout << "  slice case: " << c.name << "\n";
        }
    return bad;
}

void RuptureAndSlice()
{
    Check(RuptureViolations(ComboFinishRules::RuptureWorth) == 0, "rupture meets every case");
    Check(RuptureViolations([](bool, float) { return true; }) > 0, "mutant caught: rupture on any life");
    Check(RuptureViolations([](bool, float lifeS) { return lifeS >= 12.0f; }) > 0, "mutant caught: players gated");
    Check(RuptureViolations([](bool player, float lifeS) { return player || lifeS > 12.0f; }) > 0,
          "mutant caught: rupture strict boundary");

    Check(SliceViolations(ComboFinishRules::SliceWorth, true) == 0, "slice and dice meets every case");
    auto const with = [](auto change)
    {
        return SliceRule(
            [change](SliceFacts f)
            {
                change(f);
                return ComboFinishRules::SliceWorth(f);
            });
    };
    Check(SliceViolations(with([](SliceFacts& f) { f.level = 80; }), false) > 0, "mutant caught: no level line");
    Check(SliceViolations(with([](SliceFacts& f) { f.lifeS = 100.0f; }), false) > 0, "mutant caught: no life line");
    Check(SliceViolations(with([](SliceFacts& f) { f.enemies = 1; }), false) > 0, "mutant caught: packs ignored");
    Check(SliceViolations(with([](SliceFacts& f) { f.player = false; }), false) > 0, "mutant caught: players ignored");
}

void Window()
{
    Check(ComboFinishRules::NextPointS(Make(1, 1.0f, 1.0f, 0.0f)) == 5.5f, "from empty: 45 / 10 + 1 = 5.5 s");
    Check(ComboFinishRules::NextPointS(Make(1, 1.0f, 1.0f, 45.0f)) == 1.0f, "at the cost: one global cooldown");
    Check(ComboFinishRules::NextPointS(Make(1, 1.0f, 1.0f, 100.0f)) == 1.0f, "above the cost: one global cooldown");
    Check(ComboFinishRules::NextPointS(Make(1, 1.0f, 1.0f, 25.0f, 45.0f, 20.0f)) == 2.0f,
          "20 short at 20 per second: 2 s");
    Check(ComboFinishRules::NextPointS(Make(1, 1.0f, 1.0f, 20.0f, 40.0f)) == 3.0f,
          "the cat's builder at 40, 20 short at 10 per second: 3 s");
    Check(ComboFinishRules::NextPointS(Make(1, 1.0f, 1.0f, 0.0f, 40.0f)) == 5.0f,
          "the cat's builder at 40 from empty: 5 s");
}
}  // namespace

int main()
{
    Cases();
    Window();
    RuptureAndSlice();
    std::cout << "rogue-finish: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
