/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
// water-movement WM7b: a move with an end under water, and the refusals that are not asked again (DiveRules.h)
#define DIVE_MUTANTS
#include <cstdio>
#include <string_view>
#include <utility>

#include "DiveRules.h"
#include "GroupWaterRules.h"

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

void RunChoice()
{
    using namespace DiveRules;
    int asked = 0;
    auto const choose = [&](Search search, bool bothUnder, bool clear)
    {
        asked = 0;
        return Choose(search, bothUnder,
                      [&]
                      {
                          ++asked;
                          return clear;
                      });
    };
    for (bool const both : {false, true})
        for (bool const clear : {false, true})
        {
            Check(choose(Search::Found, both, clear) == Course::Way && !asked, "a found way is swum, no line asked");
            Check(choose(Search::Refused, both, clear) == Course::None && !asked, "a refusal stands, no line asked");
        }
    Check(choose(Search::Unknown, true, true) == Course::Line, "no boxes: the clear line");
    Check(choose(Search::Unknown, false, true) == Course::Line, "no boxes, one end under: the clear line");
    Check(choose(Search::Unknown, true, false) == Course::None, "no boxes, no line, both under: no way");
    Check(choose(Search::Unknown, false, false) == Course::Mesh, "no boxes, no line, one end under: over the water");
}

void RunMemory()
{
    DiveRules::Refusals refusals;
    DiveRules::Place const from{0.0f, 0.0f, -10.0f};
    DiveRules::Place const to{40.0f, 0.0f, -20.0f};
    // Close to the counter's end: the time wraps between the refusal and the questions
    std::uint32_t const at = 0xFFFFFF00u;
    Check(!refusals.Holds(1, from, to, false, 0.0f, at), "nothing refused yet");
    refusals.Note(1, from, to, false, 0.0f, at);
    Check(refusals.Holds(1, from, to, false, 0.0f, at + 100), "asked again a tick later");
    Check(refusals.Holds(1, from, to, false, 0.0f, at + 4999), "still held, over the counter's end");
    Check(!refusals.Holds(1, from, to, false, 0.0f, at + 5000), "asked again after 5 s");
    Check(!refusals.Holds(0, from, to, false, 0.0f, at + 100), "another map");
    Check(refusals.Holds(1, {3.0f, 0.0f, -10.0f}, {41.0f, 1.0f, -20.0f}, false, 0.0f, at + 100), "nearly the same way");
    Check(!refusals.Holds(1, {0.0f, 0.0f, -4.0f}, to, false, 0.0f, at + 100), "the bot is elsewhere: 6 yd higher");
    Check(!refusals.Holds(1, from, {40.0f, 0.0f, -17.0f}, false, 0.0f, at + 100), "another point: 3 yd higher");
    Check(!refusals.Holds(1, from, to, true, 0.0f, at + 100), "a caller that states its limit asks for itself");

    // A way dearer than a caller's bound is refused to those who would pay no more
    DiveRules::Refusals dear;
    dear.Note(1, from, to, false, 400.0f, at);
    Check(dear.Holds(1, from, to, false, 400.0f, at + 100), "too dear: the same bound");
    Check(dear.Holds(1, from, to, false, 100.0f, at + 100), "too dear: a lower bound");
    Check(!dear.Holds(1, from, to, false, 500.0f, at + 100), "a higher bound asks for itself");
    Check(!dear.Holds(1, from, to, false, 0.0f, at + 100), "a caller without a bound asks for itself");
    Check(refusals.Holds(1, from, to, false, 400.0f, at + 100), "no way at all: refused with a bound too");

    dear.Note(1, from, {0.0f, 40.0f, -20.0f}, false, 0.0f, at, "dive_deep");
    char const* const word = dear.Held(1, from, {0.0f, 40.0f, -20.0f}, false, 0.0f, at + 100);
    Check(!word || std::string_view(word) == "dive_deep", "a held refusal keeps its word");

    // An action that tries eight points round its target, tick after tick
    DiveRules::Refusals ring;
    auto const point = [&](int k) { return DiveRules::Place{40.0f + 5.0f * k, 0.0f, -20.0f}; };
    int searches = 0;
    for (int tick = 0; tick < 10; ++tick)
        for (int k = 0; k < 8; ++k)
            if (!ring.Holds(1, from, point(k), false, 0.0f, 1000 + tick * 100))
            {
                ++searches;
                ring.Note(1, from, point(k), false, 0.0f, 1000 + tick * 100);
            }
    Check(searches == 8, "each of eight points is searched once");
}

void RunRows()
{
    using namespace DiveRules;
    Dive dive;
    Check(NextRow(dive, true) == Row::None, "under water without an order there: no dive");
    dive = {};
    dive.ordered = true;
    Check(NextRow(dive, false) == Row::None, "ordered, head still out: no row");
    Check(NextRow(dive, true) == Row::Down, "head under: down");
    Check(NextRow(dive, true) == Row::None, "down once");
    dive.reached = true;
    Check(NextRow(dive, true) == Row::There, "at the place: there");
    Check(NextRow(dive, true) == Row::None, "there once");
    dive.ordered = false;  // the way back up
    Check(NextRow(dive, true) == Row::None, "on the way up: no row");
    Check(NextRow(dive, false) == Row::Up, "head out: up");
    Check(NextRow(dive, false) == Row::None, "up once");
    Check(NextRow(dive, true) == Row::None, "a wave over the head is no new dive");
    // Up for air under the same order, and at the place without a new one
    dive = {};
    dive.ordered = true;
    NextRow(dive, true);
    Check(NextRow(dive, false) == Row::Up && !dive.reached, "up for air, the place not reached");
    dive.reached = true;
    Check(NextRow(dive, true) == Row::Down && NextRow(dive, true) == Row::There, "at the place: both rows are told");

    dive = {};
    dive.ordered = true;
    dive.start = {100.0f, 0.0f, 0.0f};
    dive.mapId = 1;
    Check(NearStart(dive, 1, {86.0f, 0.0f, 0.0f}), "14 yd before the dive");
    Check(!NearStart(dive, 1, {84.0f, 0.0f, 0.0f}), "16 yd before the dive");
    Check(!NearStart(dive, 0, {100.0f, 0.0f, 0.0f}), "another map");
    dive.ordered = false;
    Check(!NearStart(dive, 1, {100.0f, 0.0f, 0.0f}), "no dive ordered");
}

void RunGroup()
{
    using GroupWaterRules::HoldsAbove;
    using GroupWaterRules::WantsBreathing;
    Check(HoldsAbove({false, true, 0.0f, true}), "a leader that stands below in open water: hold at the surface");
    Check(HoldsAbove({false, true, 12.0f, true}), "a leader on its way down to a place close by: hold");
    Check(!HoldsAbove({false, false, 0.0f, true}), "a leader out of the water or on a way out of it: follow");
    Check(!HoldsAbove({true, true, 0.0f, true}), "a fight below: follow");
    Check(!HoldsAbove({false, true, 60.0f, true}), "a move that ends under water far ahead: follow");
    Check(!HoldsAbove({false, true, 0.0f, false}), "a roof over the place, in the way through: follow");
    Check(WantsBreathing(true, false, false), "swimming now");
    Check(WantsBreathing(false, true, false), "its own dive is ordered");
    Check(WantsBreathing(false, false, true), "the leader is under water");
    Check(!WantsBreathing(false, false, false), "no water, no dive planned");
}

void Run()
{
    RunGroup();
    RunChoice();
    RunMemory();
    RunRows();
}
}  // namespace

int main()
{
    Run();
    int const clean = failed;
    int const checks = passed + failed;
    int survived = 0;
    using DiveRules::Mutant;
    for (auto const [mutant, name] :
         {std::pair{Mutant::LineOverRefusal, "LineOverRefusal"}, std::pair{Mutant::NoMemory, "NoMemory"},
          std::pair{Mutant::ForEver, "ForEver"}, std::pair{Mutant::OnePlace, "OnePlace"},
          std::pair{Mutant::AnyLimit, "AnyLimit"}, std::pair{Mutant::AnyStart, "AnyStart"},
          std::pair{Mutant::AnyBound, "AnyBound"}, std::pair{Mutant::RowEachTick, "RowEachTick"},
          std::pair{Mutant::AnyPurpose, "AnyPurpose"}})
    {
        DiveRules::mutant = mutant;
        std::printf("mutant %s:\n", name);
        int const before = failed;
        Run();
        survived += failed == before;
    }
    DiveRules::mutant = Mutant::None;
    using GroupMutant = GroupWaterRules::Mutant;
    for (auto const [mutant, name] :
         {std::pair{GroupMutant::AlwaysDive, "AlwaysDive"}, std::pair{GroupMutant::HoldInFight, "HoldInFight"},
          std::pair{GroupMutant::HoldFarEnd, "HoldFarEnd"}, std::pair{GroupMutant::HoldRoofed, "HoldRoofed"},
          std::pair{GroupMutant::PlanOwnOnly, "PlanOwnOnly"}})
    {
        GroupWaterRules::mutant = mutant;
        std::printf("mutant %s:\n", name);
        int const before = failed;
        Run();
        survived += failed == before;
    }
    std::printf("dive-rules: %d passed, %d failed, %d mutants survived\n", checks - clean, clean, survived);
    return clean || survived ? 1 : 0;
}
