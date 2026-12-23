/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The way through a talk's pages (questing-coverage WQC1): menus from the world DB and a seeded search that walks
// random talks by it. Standalone:
//   clang-cl /std:c++20 /EHsc /W4 /I src/Ai/World/Rpg tests/quest-talk-way-selftest.cpp

#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "QuestTalkWay.h"

using namespace Planner;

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

using Talk = std::map<std::uint32_t, std::vector<TalkWay::Opens>>;

std::optional<std::vector<TalkWay::Choice>> Way(Talk const& talk, std::vector<std::uint32_t> const& first,
                                                std::uint32_t goal)
{
    return TalkWay::Find(first, goal,
                         [&talk](std::uint32_t menu)
                         {
                             auto const it = talk.find(menu);
                             return it != talk.end() ? it->second : std::vector<TalkWay::Opens>{};
                         });
}

void Cases()
{
    // Three pages with a wrong answer on each, one of them back to the start
    Talk const talk = {{10, {{0, 90}, {1, 11}}}, {11, {{0, 10}, {2, 12}}}, {12, {{0, 90}}}};
    auto const way = Way(talk, {10}, 12);
    Check(way && *way == std::vector<TalkWay::Choice>{{10, 1}, {11, 2}},
          "the way holds the options that lead on, no wrong answer and none back");
    auto const at = Way(talk, {10}, 10);
    Check(at && !TalkWay::Next(*at, 10, [](std::uint32_t) { return true; }),
          "on the credit's own menu nothing leads on: its option is the credit's");
    Check(!Way(talk, {10}, 13), "a menu no page leads to has no way");
    auto const sent = Way(talk, {10, 11}, 12);
    Check(sent && *sent == std::vector<TalkWay::Choice>{{10, 1}, {11, 2}},
          "a talk that may open with either menu has a way from both");
    // Two options of a page lead on, each for its own condition
    Talk const either = {{20, {{0, 21}, {1, 21}}}};
    auto const both = Way(either, {20}, 21);
    Check(both && both->size() == 2, "every option that leads on is kept");
    Check(TalkWay::Next(*both, 20, [](std::uint32_t option) { return option == 1; }) == 1u,
          "the one the menu shows is picked");
    Check(!TalkWay::Next(*both, 20, [](std::uint32_t) { return false; }) &&
              !TalkWay::Next(*both, 22, [](std::uint32_t) { return true; }),
          "nothing is picked where the page hides it or is not of the way");
}

// From any menu a talk opens with that has a way, each pick leads to the goal within the number of pages
void Search(std::uint32_t seed, int rounds)
{
    std::mt19937 rng(seed);
    auto const below = [&rng](std::uint32_t n) { return static_cast<std::uint32_t>(rng() % n); };
    int wrong = 0;
    int walked = 0;
    for (int round = 0; round < rounds; ++round)
    {
        std::uint32_t const menus = 2 + below(8);
        Talk talk;
        for (std::uint32_t menu = 1; menu <= menus; ++menu)
            for (std::uint32_t option = 0, options = below(4); option < options; ++option)
                talk[menu].push_back({option, 1 + below(menus)});
        std::uint32_t const goal = 1 + below(menus);
        auto const way = Way(talk, {1}, goal);
        std::uint32_t menu = 1;
        std::uint32_t pages = 0;
        for (; way && menu != goal && pages < menus; ++pages)
        {
            auto const option = TalkWay::Next(*way, menu, [](std::uint32_t) { return true; });
            if (!option)
                break;
            menu = talk[menu][*option].menu;
        }
        walked += way && pages ? 1 : 0;
        wrong += way && menu != goal ? 1 : 0;
    }
    Check(!wrong, std::to_string(wrong) + " talks not ended at their goal");
    Check(walked > rounds / 10, "the search walks talks (" + std::to_string(walked) + ")");
}
}  // namespace

int main()
{
    Cases();
    Search(20261223u, 20000);
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
