/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Logic cost LG6 (LG.10): the step stamp's rules (StepStamp.h) as an equality harness. A step-kept value keeps its
// result while the stamp stands and computes again after an action, outside a step, for another bot's step, after a
// tick of either clock and after Set or Reset; over random sequences of reads, actions, steps and clock ticks its
// answers equal those of a value that computes at every read (the old build), while the world changes only inside
// actions and between steps. value_shadow computes at every read and names a read the keep would have answered
// wrongly. Usage: step-stamp-selftest [seed]

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "StepStamp.h"

namespace
{
int checks = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (!ok)
    {
        ++failed;
        std::cout << "FAIL: " << what << "\n";
    }
}

// The world a value reads: its input, which only an action or the map's update changes, and the two clocks
struct World
{
    int input = 1;
    std::uint32_t ms = 1000;
    std::int64_t second = 100;
};

// A value of one bot: its computation reads the world's input and clocks; `computes` counts its computations
struct FakeValue
{
    FakeValue(void const* owner, World* world) : owner(owner), world(world) {}

    void const* owner;
    World* world;
    StepStamp::Keeper<std::vector<int>> keeper;
    std::vector<int> value;
    int computes = 0;
    int differs = 0;

    std::vector<int> Calculate()
    {
        ++computes;
        return {world->input, static_cast<int>(world->ms % 7), static_cast<int>(world->second % 5)};
    }

    StepStamp::Moment Now() const { return StepStamp::Moment{StepStamp::Of(owner), world->ms, world->second}; }

    StepStamp::ReadKind last = StepStamp::ReadKind::Computed;

    std::vector<int> Read(bool shadow = false)
    {
        last = keeper.Read(
            value, Now(), shadow, [this]() { return Calculate(); },
            [this](std::vector<int> const&, std::vector<int> const&) { ++differs; });
        return value;
    }
};

int const BOT_A = 1;
int const BOT_B = 2;

void Rules()
{
    World world;
    FakeValue a{&BOT_A, &world};
    FakeValue b{&BOT_B, &world};

    // Outside a step every read computes
    a.Read();
    a.Read();
    Check(a.computes == 2, "closed: every read computes");

    {
        StepStamp::Step const step(&BOT_A);
        a.computes = 0;
        a.Read();
        bool const firstComputed = a.last == StepStamp::ReadKind::Computed;
        a.Read();
        a.Read();
        Check(a.computes == 1 && firstComputed && a.last == StepStamp::ReadKind::Kept,
              "in the step: the reads between two actions compute once");

        // Another bot's value read in this bot's step computes at every read
        b.computes = 0;
        b.Read();
        b.Read();
        Check(b.computes == 2, "another bot's value in the step: every read computes");

        // An action runs with the stamp closed, and the stamp rises when it returns
        {
            StepStamp::Acting const acting;
            Check(StepStamp::Of(&BOT_A) == 0, "acting: the stamp is closed");
            a.computes = 0;
            a.Read();
            world.input = 2;
            Check(a.Read()[0] == 2 && a.computes == 2, "acting: a read after the action's change is fresh");
        }
        a.computes = 0;
        a.Read();
        a.Read();
        Check(a.computes == 1, "after the action: the reads compute once again");

        // Set and Reset drop the kept result
        a.keeper.Drop();
        a.computes = 0;
        a.Read();
        Check(a.computes == 1, "after Set or Reset: the next read computes");

        // A tick of either clock ends the keep
        a.computes = 0;
        ++world.ms;
        a.Read();
        ++world.second;
        a.Read();
        a.Read();
        Check(a.computes == 2, "a tick of the ms clock or of the second: the next read computes");

        // A step nested in an action keeps for its own bot; the outer stamp rises after both
        std::uint64_t const outer = StepStamp::Of(&BOT_A);
        {
            StepStamp::Acting const acting;
            {
                StepStamp::Step const inner(&BOT_B);
                b.computes = 0;
                b.Read();
                b.Read();
                Check(b.computes == 1 && StepStamp::Of(&BOT_A) == 0, "nested step: keeps for its bot, not the other");
            }
            Check(StepStamp::Of(&BOT_A) == 0 && StepStamp::Of(&BOT_B) == 0, "nested step's end: closed again");
        }
        Check(StepStamp::Of(&BOT_A) != 0 && StepStamp::Of(&BOT_A) != outer, "after the action: a new serial");
    }
    Check(StepStamp::Of(&BOT_A) == 0, "after the step: closed");
    a.computes = 0;
    a.Read();
    Check(a.computes == 1, "after the step: a read computes");
    {
        StepStamp::Step const next(&BOT_A);
        a.computes = 0;
        a.Read();
        Check(a.computes == 1, "the next step: the first read computes (the old step's result is not kept)");
    }

    // An action outside a step (a direct ExecuteAction) leaves the stamp closed
    {
        StepStamp::Acting const acting;
    }
    Check(StepStamp::Of(&BOT_A) == 0, "an action outside a step: closed after it");

    // value_shadow: every read computes; a change the keep would miss is named, the fresh result returned
    {
        StepStamp::Step const step(&BOT_A);
        a.computes = 0;
        a.differs = 0;
        a.Read(true);
        a.Read(true);
        Check(a.computes == 2 && a.differs == 0 && a.last == StepStamp::ReadKind::Compared,
              "shadow: every read computes, a read the keep would answer is compared, an equal result is no line");
        world.input = 9;  // a change that is no action: the keep would answer the old list
        Check(a.Read(true)[0] == 9 && a.differs == 1, "shadow: a kept result that differs is named, fresh returned");
    }
}

// Serials of steps opened on two threads are never equal
void Threads()
{
    std::vector<std::uint64_t> first;
    std::vector<std::uint64_t> second;
    auto open = [](std::vector<std::uint64_t>& out)
    {
        int const owner = 0;
        for (int i = 0; i < 2000; ++i)
        {
            StepStamp::Step const step(&owner);
            out.push_back(StepStamp::Of(&owner));
        }
    };
    std::thread t1(open, std::ref(first));
    std::thread t2(open, std::ref(second));
    t1.join();
    t2.join();
    bool unique = true;
    std::vector<std::uint64_t> all(first);
    all.insert(all.end(), second.begin(), second.end());
    std::sort(all.begin(), all.end());
    for (std::size_t i = 1; i < all.size(); ++i)
        unique = unique && all[i] != all[i - 1] && all[i] != 0;
    Check(unique && all.size() == 4000, "two threads: every opening has its own serial");
}

// The equality harness: random engine steps of two bots; the world changes inside actions and between steps; the kept
// value answers every read as the value computing at every read does
void Equality(std::uint32_t seed)
{
    std::mt19937 rng(seed);
    auto roll = [&rng](int n) { return static_cast<int>(rng() % static_cast<std::uint32_t>(n)); };
    World world;
    FakeValue kept[2] = {{&BOT_A, &world}, {&BOT_B, &world}};
    FakeValue fresh[2] = {{&BOT_A, &world}, {&BOT_B, &world}};
    int reads = 0;
    int mismatches = 0;
    int saved = 0;
    auto read = [&](int bot)
    {
        ++reads;
        int const before = kept[bot].computes;
        std::vector<int> const answer = kept[bot].Read();
        // The old build: Calculate at every read
        std::vector<int> const old = fresh[bot].Calculate();
        saved += kept[bot].computes == before;
        if (answer != old)
            ++mismatches;
    };
    auto tick = [&]()
    {
        if (roll(8) == 0)
            world.ms += 1 + roll(3);
        if (roll(40) == 0)
            ++world.second;
    };
    for (int round = 0; round < 3000; ++round)
    {
        int const bot = roll(2);
        // The map's update between steps: the world moves
        if (roll(3) == 0)
            world.input = roll(50);
        StepStamp::Step const step(kept[bot].owner);
        int const events = 1 + roll(12);
        for (int e = 0; e < events; ++e)
        {
            tick();
            switch (roll(6))
            {
                case 0:  // an action: maybe reads, a change, maybe reads, maybe the other bot's action inside it
                {
                    StepStamp::Acting const acting;
                    if (roll(2))
                        read(bot);
                    if (roll(4))
                        world.input = roll(50);
                    if (roll(2))
                        read(bot);
                    if (roll(4) == 0)
                    {
                        StepStamp::Acting const other;
                        read(1 - bot);
                        world.input = roll(50);
                        read(bot);
                    }
                    if (roll(5) == 0)
                    {
                        StepStamp::Step const nested(kept[1 - bot].owner);
                        read(1 - bot);
                        read(1 - bot);
                        read(bot);
                    }
                    break;
                }
                case 1:  // another bot reads this bot's value, or this bot the other's
                    read(1 - bot);
                    break;
                case 2:  // Set or Reset
                    kept[bot].keeper.Drop();
                    read(bot);
                    break;
                default:  // a trigger, isUseful, isPossible, a multiplier
                    read(bot);
                    break;
            }
        }
    }
    // Reads outside any step
    for (int i = 0; i < 50; ++i)
    {
        world.input = roll(50);
        read(roll(2));
    }
    Check(mismatches == 0, "equality: " + std::to_string(mismatches) + " of " + std::to_string(reads) +
                               " reads differ from the value computing at every read (seed " + std::to_string(seed) +
                               ")");
    Check(saved > reads / 8, "equality: the keep answers a share of the reads (" + std::to_string(saved) + " of " +
                                 std::to_string(reads) + ")");
}
}  // namespace

int main(int argc, char** argv)
{
    std::uint32_t const seed = argc > 1 ? static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)) : 20261220u;
    Rules();
    Threads();
    for (std::uint32_t s = 0; s < 20; ++s)
        Equality(seed + s);
    std::cout << "step-stamp selftest: " << (checks - failed) << "/" << checks << " checks passed\n";
    return failed ? 1 : 0;
}
