/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
// water-movement WM2: up for air in time, and until the breath is full (BreathRules.h)
#define BREATH_MUTANTS
#include <cstdio>
#include <optional>
#include <utility>

#include "BreathRules.h"

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::printf("FAIL %s\n", what);
}

// 50 yd at 5 yd/s: 10 s of way, so the bot leaves at 15 s of breath left
Breath::Order Ask(std::optional<std::uint32_t> left, bool under, bool holding, float yards = 50.0f)
{
    return Breath::Decide({left, under, holding, yards, 5.0f});
}

void Run()
{
    using Breath::Order;
    Check(Ask(15001, true, false) == Order::None, "breath enough for the way and the margin: stays");
    Check(Ask(15000, true, false) == Order::Up, "the way and the margin are what is left: leaves");
    Check(Ask(8000, true, false) == Order::Up, "less than the way: leaves");
    Check(Ask(8000, true, false, 5.0f) == Order::None, "near air the same breath is enough");
    Check(Ask(6000, true, false, 5.0f) == Order::Up, "near air: leaves at the margin and the short way");
    Check(Ask(3000, false, false) == Order::None, "head out: no order");
    Check(Ask(9000, true, true) == Order::Up, "on the way up");
    Check(Ask(170000, true, true) == Order::Up, "on the way up with breath regained: still under");
    Check(Ask(3000, false, true) == Order::Hold, "at air, not full: holds");
    Check(Ask(179999, false, true) == Order::Hold, "at air, nearly full: holds");
    Check(Ask(std::nullopt, false, true) == Order::Done, "full: done");
    Check(Ask(std::nullopt, true, true) == Order::Done, "water breathing on the way up: done");
    Check(Ask(std::nullopt, true, false) == Order::None, "a bot that breathes water is not bound");
    Check(Ask(std::nullopt, true, false, 0.0f) == Order::None, "nor at the surface");
    Check(Breath::Decide({5000, true, false, 3.0f, 0.0f}) == Order::Up, "no swim speed: counted as 1 yd/s");
    Check(Breath::WayMs(-2.0f, 5.0f) == 0, "no way below zero");
}
}  // namespace

int main()
{
    Run();
    int const clean = failed;
    int const checks = passed + failed;
    int survived = 0;
    for (auto const [mutant, name] : {std::pair{Breath::Mutant::LeavesTooLate, "LeavesTooLate"},
                                      std::pair{Breath::Mutant::LeavesAirEarly, "LeavesAirEarly"},
                                      std::pair{Breath::Mutant::BindsBreather, "BindsBreather"}})
    {
        Breath::mutant = mutant;
        std::printf("mutant %s:\n", name);
        int const before = failed;
        Run();
        survived += failed == before;
    }
    std::printf("breath-rules: %d passed, %d failed, %d mutants survived\n", checks - clean, clean, survived);
    return clean || survived ? 1 : 0;
}
