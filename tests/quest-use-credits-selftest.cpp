/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Questing-coverage: the walk from a spell's hit to the credits its script gives (QuestUseCredits.h), and the hand rows
// (QuestHandUses.h). Standalone:
//   clang-cl /std:c++20 /EHsc /W4 /I src/Ai/World/Rpg tests/quest-use-credits-selftest.cpp

#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "QuestHandUses.h"
#include "QuestUseCredits.h"

using namespace Planner;
using namespace Planner::UseScript;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

using Entries = std::vector<std::uint32_t>;

void Walk()
{
    std::map<std::uint32_t, std::vector<Line>> const lists = {
        {900, {{0, 0, On::Tick, 0, 0, Does::Other, {}}, {3, 0, On::Tick, 0, 0, Does::Credit, {10556}}}},
        {901, {{0, 0, On::Tick, 0, 0, Does::Credit, {55}}}}};
    auto const listOf = [&lists](std::uint32_t id)
    {
        auto const it = lists.find(id);
        return it != lists.end() ? it->second : std::vector<Line>{};
    };
    std::vector<Line> const script = {
        {2, 3, On::Hit, 19938, 0, Does::Other, {}},  // 0: q5441's peon: a link, then a list
        {3, 4, On::Other, 0, 0, Does::Lists, {900, 901}}, {4, 2, On::Other, 0, 0, Does::Other, {}},  // links back
        {5, 0, On::Hit, 1, 0, Does::Timer, {7}},                                                     // 3: a timer
        {6, 0, On::Timer, 7, 0, Does::Credit, {60}},      {7, 0, On::Timer, 8, 0, Does::Credit, {61}},
        {8, 0, On::Hit, 2, 0, Does::Phase, {2}},  // 6: a phase
        {9, 0, On::Tick, 0, 2, Does::Credit, {70, 71}},   {10, 0, On::Tick, 0, 1, Does::Credit, {72}},
        {11, 0, On::Tick, 0, 0, Does::Credit, {73}},  // runs in every phase: the hit does not start it
        {12, 0, On::Hit, 3, 0, Does::Credit, {80}},   // 10: at once
        {13, 0, On::Hit, 4, 0, Does::Other, {}},      // 11: nothing
    };
    Check(CreditsAfter(script, 0, listOf) == Entries{55, 10556}, "through a link and its lists, and a loop ends");
    Check(CreditsAfter(script, 3, listOf) == Entries{60}, "through the timer it starts, not another's");
    Check(CreditsAfter(script, 6, listOf) == Entries{70, 71}, "through the phase it sets, not another's line");
    Check(CreditsAfter(script, 10, listOf) == Entries{80}, "the hit's own credit");
    Check(CreditsAfter(script, 11, listOf).empty(), "a hit that credits nothing");
    Check(CreditsAfter(script, 99, listOf).empty(), "no such line");
}

// Every row is whole, no two rows serve the same use, and the steps at one target count up from 0
void HandRows()
{
    std::vector<HandUse> const rows = HandUses::Rows();
    std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t>> uses;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::set<std::uint8_t>> steps;
    for (HandUse const& row : rows)
    {
        std::string const name = "quest " + std::to_string(row.questId) + " goal " + std::to_string(row.goal);
        Check(row.questId && row.spellId && !row.entries.empty() && row.rangeYards > 0.0f, name + ": a whole row");
        Check(row.waitMs <= 60000, name + ": the wait ends within a minute");
        Check(uses.emplace(row.questId, row.goal, row.itemId, row.spellId).second, name + ": one row per use");
        steps[{row.questId, row.goal}].insert(row.step);
    }
    for (auto const& [goal, seen] : steps)
        Check(*seen.begin() == 0 && *seen.rbegin() + 1u == seen.size(),
              "quest " + std::to_string(goal.first) + ": the steps count up from 0");
}
}  // namespace

int main()
{
    Walk();
    HandRows();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
