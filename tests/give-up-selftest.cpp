/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// How long a walk that gave up holds the bot (src/Ai/Steering/GiveUpRules.h; awareness-6 AY5). Each wrong rule has to
// fail a check

#define GIVE_UP_RULES_MUTANTS

#include <array>
#include <cstdint>
#include <cstdio>

#include "GiveUpRules.h"

using namespace GiveUpRules;

namespace
{
int passed = 0;
int failed = 0;
bool quiet = false;

void Check(bool ok, char const* text)
{
    ok ? ++passed : ++failed;
    if (!ok && !quiet)
        std::printf("FAILED: %s\n", text);
}

constexpr std::uint32_t START = 1000000;
constexpr std::uint32_t STEP = 200;  // the layer's

// The yards a walk's end lies at, its creature, and when it gave up
Facts Given(bool heard, std::uint32_t asked, std::uint32_t gaveUp, std::uint32_t now, float x = 0.0f,
            std::uint64_t creature = 7)
{
    Facts facts;
    facts.heard = heard;
    facts.askedMs = asked;
    facts.gaveUpMs = gaveUp;
    facts.nowMs = now;
    facts.walk.end = {x, 0.0f, 0.0f};
    facts.walk.creature = creature;
    return facts;
}

// The ms until the hold of a walk that gave up at `at` ends, and how
std::uint32_t HeldFor(bool heard, std::uint32_t asked, std::uint32_t at, Memory& memory, End& end, float x = 0.0f,
                      std::uint64_t creature = 7)
{
    for (std::uint32_t ms = 0; ms <= 20000; ms += STEP)
        if ((end = EndOf(Given(heard, asked, at, at + ms, x, creature), memory)) != End::Stands)
            return ms;
    return 20000;
}

void All()
{
    End end = End::Stands;
    Memory memory;
    Check(HeldFor(true, 0, START, memory, end) == 3000 && end == End::Net,
          "the owner of a record has 3 s, then the net ends it");
    Check(!memory.atMs, "a walk the net ended is no forgotten one");
    Check(HeldFor(false, 0, START, memory, end) == 0 && end == End::Forgotten,
          "a walk without a record is over at once");

    // The order given again at the same place, 0.3 s later
    Check(HeldFor(false, 0, START + 300, memory, end) == 1800 && end == End::Forgotten,
          "the same walk again is over 2 s after the first");
    Memory other = memory;
    std::uint32_t const next = START + 2100 + 300;
    Check(HeldFor(false, 0, next, other, end, 10.0f) == 0, "a walk to another place is over at once");
    other = memory;
    Check(HeldFor(false, 0, next, other, end, 0.0f, 8) == 0, "another creature: over at once");
    other = memory;
    Check(HeldFor(false, 0, next, other, end, 2.0f) > 0, "an end 2 yd off is the same walk");

    // A bot that orders its walk each 0.1 s anew for 10 s
    memory = {};
    int ends = 0;
    std::uint32_t gaveUp = START;
    for (std::uint32_t now = START; now < START + 10000; now += 100)
        if (EndOf(Given(false, 0, gaveUp, now), memory) == End::Forgotten)
        {
            ++ends;
            gaveUp = now + 100;
        }
    Check(ends == 5, "one end each 2 s, not one an order");

    memory = {};
    Check(HeldFor(false, START - 500, START, memory, end) == 3000 && end == End::Net,
          "the run's driver keeps its give-up");
    Check(HeldFor(false, START - 70000, START, memory, end) == 0, "one that drove a minute ago drives no more");
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
};

constexpr std::array<MutantRow, 7> MUTANTS{{{Mutant::NobodyForgets, "holds a walk that has no record"},
                                            {Mutant::DriverForgets, "takes the driver's give-up from it"},
                                            {Mutant::RecordForgets, "forgets a walk that has a record"},
                                            {Mutant::RepeatsAtOnce, "ends the same walk many times a second"},
                                            {Mutant::RepeatIsAnyEnd, "holds a walk to another place"},
                                            {Mutant::RepeatIsAnyCreature, "holds a walk past another creature"},
                                            {Mutant::NoNet, "never ends a walk nobody took"}}};
}  // namespace

int main()
{
    All();
    int const realPassed = passed;
    int realFailed = failed;
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        mutant = row.mutant;
        failed = 0;
        All();
        if (!failed)
        {
            std::printf("FAILED: no check finds the rule that %s\n", row.rule);
            ++realFailed;
        }
    }
    std::printf("give-up: %d passed, %d failed\n", realPassed, realFailed);
    return realFailed ? 1 : 0;
}
