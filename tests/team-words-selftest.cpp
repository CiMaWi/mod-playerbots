/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Arena team play VA10 (TeamWordsRules.h): when a bot tells a person what the team is after. Written cases for each
// rule, then random matches of a team whose speaker changes: never two lines close together, no goal told twice.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "TeamWordsRules.h"

using namespace TeamWordsRules;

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
        std::cout << "FAIL: " << what << "\n";
    }
}

// Room for any line
bool Free(Goal const&) { return true; }

constexpr std::uint32_t START = 4294960000u;  // over the clock's wrap

void Cases()
{
    Goal const push{Kind::Push, 7};
    Notes notes;
    Check(notes.News(START, Free).kind == Kind::None, "nothing seen, no news");
    Check(notes.Allow(push, START), "nothing said, room for a line");
    notes.phase.See(push, START);
    Check(notes.News(START, Free) == push, "a new push is news");
    Check(notes.News(START + FRESH_MS, Free).kind == Kind::None, "an old one is none");
    notes.Say(push, START);
    Check(!notes.Allow({Kind::Hold, 1}, START + APART_MS - 1), "no second line at once");
    Check(notes.Allow({Kind::Hold, 1}, START + APART_MS), "another goal after a while");
    Check(!notes.Allow(push, START + AGAIN_MS - 1), "the same goal is not told twice");
    Check(notes.Allow(push, START + AGAIN_MS), "until it is a new one");

    notes = Notes{};
    Goal const target{Kind::Target, 8};
    notes.target.See(target, START);
    Check(notes.News(START + STEADY_MS - 1, Free).kind == Kind::None, "a target must last to be the team's");
    Check(notes.News(START + STEADY_MS, Free) == target, "then it is news");
    notes.phase.See(push, START + STEADY_MS);
    Check(notes.News(START + STEADY_MS, Free) == push, "a push goes first");
    Check(notes.News(START + STEADY_MS, [&push](Goal const& goal) { return !(goal == push); }) == target,
          "a push already told does not hide the target");
    notes.target.See({Kind::Target, 9}, START + STEADY_MS + 100);
    notes.phase.See({}, START + STEADY_MS + 100);
    Check(notes.News(START + STEADY_MS + 200, Free).kind == Kind::None, "a change begins the wait anew");

    std::array<std::uint64_t, 5> after{5, 4, 5, 0, 0};
    Check(TeamTarget(after, 5) == 5, "the target of most");
    after = {5, 4, 0, 0, 0};
    Check(TeamTarget(after, 5) == 4, "of equals always the same");
    after = {};
    Check(TeamTarget(after, 5) == 0, "nobody fights, no target");
}

void Matches()
{
    std::mt19937 random(20261224);
    bool apart = true;
    bool once = true;
    int lines = 0;
    for (int match = 0; match < 2000; ++match)
    {
        std::vector<Notes> team(1 + random() % 4);
        std::vector<Line> said;
        for (std::uint32_t ms = 0; ms < 180000; ms += 500)
        {
            std::uint32_t const now = START + ms;
            for (Notes& notes : team)
            {
                if (random() % 8 == 0)
                    notes.phase.See({static_cast<Kind>(random() % 3), random() % 3}, now);
                if (random() % 8 == 0)
                    notes.target.See({Kind::Target, 1 + random() % 3}, now);
            }
            Notes& speaker = team[random() % team.size()];
            Goal const goal = speaker.News(now,
                                           [&team, now](Goal const& news) {
                                               return std::all_of(team.begin(), team.end(), [&news, now](Notes const& n)
                                                                  { return n.Allow(news, now); });
                                           });
            if (goal.kind == Kind::None)
                continue;
            for (Line const& line : said)
            {
                apart = apart && now - line.saidMs >= APART_MS;
                once = once && (!(line.goal == goal) || now - line.saidMs >= AGAIN_MS);
            }
            speaker.Say(goal, now);
            said.push_back({goal, now});
            ++lines;
        }
    }
    Check(apart, "random: a team's lines are never close together");
    Check(once, "random: no goal is told twice while it is the same");
    Check(lines > 10000, "random: lines are said");
}
}  // namespace

int main()
{
    Cases();
    Matches();
    std::cout << "team-words: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
