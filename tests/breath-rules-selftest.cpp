/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
// water-movement WM2: up for air in time, and until the breath is full (BreathRules.h)
#define BREATH_MUTANTS
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <limits>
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

    // A dive's limits: 180 s of breath at 4 yd/s. There 82.5 s, the task 10 s, back 82.5 s, the margin 5 s
    float const limit = Breath::DiveYards(180000, 4.0f);
    Check(limit == 330.0f, "one breath holds the way there, the task, the way back and the margin");
    std::uint32_t const spent = 2 * Breath::WayMs(limit, 4.0f) + Breath::TASK_MS;
    Check(180000 - spent == Breath::MARGIN_MS, "back at air the margin is left");
    Check(Ask(180000 - Breath::WayMs(limit, 5.0f) - Breath::TASK_MS, true, false, limit) == Order::None,
          "the breath rule lets a bot finish its task at the limit");

    // A bot idle under water swims up after IDLE_MS
    Check(Breath::IdleSince(0, true, 5000) == 5000, "idle: the time starts");
    Check(Breath::IdleSince(5000, true, 9000) == 5000, "still idle: the start is kept");
    Check(Breath::IdleSince(5000, false, 9000) == 0, "something to do: no idle time");
    Check(Breath::IdleSince(0, true, 0) == 1, "a clock at zero still counts");
    Check(Breath::IdleLeftMs(5000, 5000 + Breath::IDLE_MS - 1) == 1, "not yet");
    Check(Breath::IdleLeftMs(5000, 5000) == Breath::IDLE_MS, "the whole time is left at the start");
    Check(Breath::IdleLeftMs(5000, 5000 + Breath::IDLE_MS) == 0, "now");
    Check(Breath::DiveYards(15000, 4.0f) == 0.0f && Breath::DiveYards(3000, 4.0f) == 0.0f, "no dive in a short breath");
    Check(Breath::RiseYards(25000, 4.0f) == 80.0f && Breath::RiseYards(4000, 4.0f) == 0.0f, "up with what is left");

    // 100 s short: 10 s at air
    Check(Breath::FillsFirst(80000, 180000, false, 0.0f, 5.0f), "at the dive, short of breath: fills first");
    Check(!Breath::FillsFirst(80000, 180000, false, 50.0f, 5.0f), "10 s of way: it fills as it goes");
    Check(Breath::FillsFirst(80000, 180000, false, 45.0f, 5.0f), "9 s of way: the wait is still needed");
    Check(!Breath::FillsFirst(std::nullopt, 180000, false, 0.0f, 5.0f), "full, or breathes water: no wait");
    Check(!Breath::FillsFirst(80000, 180000, true, 0.0f, 5.0f), "under water nothing fills");

    // The next look: a bot that swims straight away from air is seen in time, however long it could sleep
    constexpr std::uint32_t NEVER = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t left = 60000;
    float yards = 10.0f;
    int looks = 0;
    while (Ask(left, true, false, yards) == Order::None && looks < 100)
    {
        std::uint32_t const wait = Breath::NextLookMs({left, true, false, yards, 5.0f});
        left -= std::min(wait, left);
        yards += static_cast<float>(wait) * 5.0f / 1000.0f;
        ++looks;
    }
    Check(left + 2 * Breath::LOOK_MS >= Breath::WayMs(yards, 5.0f) + Breath::MARGIN_MS, "leaves in time at the worst");
    Check(looks < 12, "with few looks");
    Check(Breath::NextLookMs({14000, true, false, 50.0f, 5.0f}) == Breath::LOOK_MS, "late already: looks at once");
    Check(Breath::NextLookMs({9000, false, false, 0.0f, 5.0f}) == NEVER, "head out: the breath asks for no look");
    Check(Breath::NextLookMs({9000, true, true, 9.0f, 5.0f}) == NEVER, "nor on the way up");
    Check(Breath::NextLookMs({std::nullopt, true, false, 9.0f, 5.0f}) == NEVER, "nor for one that breathes water");

    // WM19: a full breath of 180 s, a third of it is long; 5 yd a second, a fight 10 s
    using Breath::Piece;
    auto const air = [](std::initializer_list<Piece> way, bool endsUnder)
    { return Breath::AirMs({way.begin(), way.size()}, 5.0f, 10000, endsUnder); };
    Check(air({{true, 100.0f, 0}}, false) == 20000, "the swim");
    Check(air({{true, 100.0f, 0}}, true) == 30000, "the task at the end under water");
    Check(air({{true, 100.0f, 4}}, false) == 60000, "the fights on the way");
    Check(air({{true, 100.0f, 1}, {false, 9.0f, 8}, {true, 50.0f, 0}}, false) == 30000,
          "a dry room ends the count, and its fights take no breath");
    Check(air({{false, 30.0f, 3}}, false) == 0, "a dry way asks none");
    Check(!Breath::TakesBefore(60000, 180000, 180000, false), "a third is not long");
    Check(Breath::TakesBefore(60001, 180000, 180000, false), "over a third is long");
    Check(!Breath::TakesBefore(20000, 180000, 180000, false), "a short dive takes nothing");
    Check(Breath::TakesBefore(20000, 180000, 24000, true), "under water with less than the way and the margin");
    Check(!Breath::TakesBefore(20000, 180000, 26000, true), "under water with enough");
    Check(!Breath::TakesBefore(0, 180000, 1000, true), "a way without a dive");
    Check(Breath::TakesLast({3000, true, true, 10.0f, 5.0f}), "no longer covers the way to air");
    Check(!Breath::TakesLast({4000, true, true, 10.0f, 5.0f}), "not while it surfaces in time");
    Check(!Breath::TakesLast({1000, false, true, 0.0f, 5.0f}), "not with the head out");
    Check(!Breath::TakesLast({std::nullopt, true, true, 10.0f, 5.0f}), "not for one that breathes water");
    Check(Breath::TakesLast({2500, true, true, 10.0f, 5.0f}) && !Breath::TakesLast({2500, true, true, 0.0f, 5.0f}),
          "the way to air counts");
    Check(Breath::LastLookMs({15000, true, true, 10.0f, 5.0f}) == 11500, "the next look at the last resort");
    Check(Breath::LastLookMs({3000, true, true, 10.0f, 5.0f}) == Breath::LOOK_MS, "due: at once");
}
}  // namespace

int main()
{
    Run();
    int const clean = failed;
    int const checks = passed + failed;
    int survived = 0;
    for (auto const [mutant, name] :
         {std::pair{Breath::Mutant::LeavesTooLate, "LeavesTooLate"},
          std::pair{Breath::Mutant::LeavesAirEarly, "LeavesAirEarly"},
          std::pair{Breath::Mutant::BindsBreather, "BindsBreather"}, std::pair{Breath::Mutant::NoTask, "NoTask"},
          std::pair{Breath::Mutant::OneWay, "OneWay"}, std::pair{Breath::Mutant::FillsAnywhere, "FillsAnywhere"},
          std::pair{Breath::Mutant::LooksLate, "LooksLate"}, std::pair{Breath::Mutant::IdleAtOnce, "IdleAtOnce"},
          std::pair{Breath::Mutant::IdleKeepsCount, "IdleKeepsCount"},
          std::pair{Breath::Mutant::DrinksShort, "DrinksShort"}, std::pair{Breath::Mutant::TakesLate, "TakesLate"},
          std::pair{Breath::Mutant::TakesEarly, "TakesEarly"}, std::pair{Breath::Mutant::NoFights, "NoFights"},
          std::pair{Breath::Mutant::DryFight, "DryFight"}})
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
