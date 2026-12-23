/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Which ladder teams stay online whole (src/Bot/Factory/KeptTeamRules.h).
// clang++ -std=c++20 -Isrc/Bot/Factory tests/kept-team-selftest.cpp

#include <iostream>
#include <random>
#include <set>
#include <string>

#include "KeptTeamRules.h"

using namespace KeptTeamRules;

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
        std::cout << "FAIL " << what << "\n";
    }
}

std::vector<Team> Teams(std::uint32_t count, std::uint8_t size)
{
    std::vector<Team> teams;
    for (std::uint32_t i = 0; i < count; ++i)
        teams.push_back({i + 1, 1000 + 10 * i, size, 0, true, 0, (i * 7) % count});

    return teams;
}

std::set<std::size_t> Set(std::vector<std::size_t> const& list) { return {list.begin(), list.end()}; }
}  // namespace

int main()
{
    constexpr std::uint32_t now = 1000;
    {
        std::vector<Team> teams = Teams(30, 3);
        std::vector<std::size_t> const chosen = Choose(teams, 3, now);
        Check(chosen.size() == 3 && chosen[0] < 10 && chosen[1] >= 10 && chosen[1] < 20 && chosen[2] >= 20,
              "one team from each third of the ratings");

        teams[4].Online = 3;
        Check(Choose(teams, 3, now)[0] == 4, "a team online anyway comes before one that needs logins");
        teams[7].KeptUntil = now + 1;
        Check(Choose(teams, 3, now)[0] == 7, "a kept team stays while its time runs");
        teams[7].Online = 3;
        teams[7].KeptUntil = now;
        teams[4].Online = 1;
        Check(Set(Choose(teams, 1, now)) == std::set<std::size_t>({4, 7}),
              "a kept team whose time is up stands in until the next one is whole");
        teams[4].Online = 3;
        Check(Choose(teams, 1, now) == std::vector<std::size_t>{4}, "and goes when it is");
    }
    {
        std::vector<Team> teams = Teams(9, 5);
        for (std::size_t i = 0; i < 3; ++i)
            teams[i].Free = false;

        std::vector<std::size_t> const chosen = Choose(teams, 3, now);
        Check(chosen.size() == 3 && *Set(chosen).begin() >= 3, "a part with only busy teams: another part gives one");
        teams[1].KeptUntil = now + 5;
        teams[2].KeptUntil = now;
        std::set<std::size_t> const withBusy = Set(Choose(teams, 3, now));
        Check(withBusy.size() == 4 && withBusy.contains(1) && !withBusy.contains(2),
              "a kept team in a match stays kept beside three free ones until its time is up");
        Check(Choose(teams, 0, now).empty(), "none wanted, none kept");
        for (Team& team : teams)
        {
            team.Free = false;
            team.KeptUntil = now + 5;
        }

        Check(Choose(teams, 3, now).size() == 3, "all busy: no more of them than wanted stay");
        Check(Choose({}, 3, now).empty(), "no team, none kept");
        Check(Choose(Teams(2, 2), 3, now).size() == 2, "fewer teams than wanted: all of them");
    }
    {
        std::vector<Team> teams = Teams(10, 2);
        teams[0].KeptUntil = teams[1].KeptUntil = now + 5;
        teams[0].Online = 2;
        teams[1].Brought = true;
        Check(Set(Choose(teams, 1, now)) == std::set<std::size_t>({0, 1}),
              "a team that logs in for a player stays too");
        Check(NearestOffline(teams, 1042, {}) == 4, "the nearest offline team");
        Check(NearestOffline(teams, 1042, {5}) == 5, "not one of those to avoid");
        Check(NearestOffline(teams, std::nullopt, {}) == 3, "without a rating a random one");
        teams[4].Free = false;
        teams[5].Online = 2;
        Check(NearestOffline(teams, 1042, {}) == 3, "neither a busy nor a whole one");
        Check(NearestOffline(teams, 1042, {1, 2, 3, 4, 7, 8, 9, 10}) == teams.size(), "none left");
    }
    {
        // Room for two teams of five, both kept, the first one's time up
        std::vector<Team> teams = Teams(10, 5);
        teams[0].Online = teams[9].Online = 5;
        teams[0].KeptUntil = now;
        teams[9].KeptUntil = now + 5;
        std::vector<std::size_t> const chosen = Within(teams, Choose(teams, 2, now), 0, 10, now);
        Check(chosen.size() == 3 && Set(chosen).contains(0) && Set(chosen).contains(9),
              "at the bot limit the next team logs in while the old one stands in");
        teams[0].KeptUntil = now + 5;
        Check(Within(teams, Choose(teams, 3, now), 0, 10, now).size() == 2,
              "no more teams than the limit has room for");
        Check(Within(teams, Choose(teams, 2, now), 9, 10, now).size() == 2, "a kept team is never cut short");
    }
    {
        // Two days in checks of 10 s: logins take a check, matches bind teams for 3 minutes, bots come online by chance
        std::mt19937 random(5);
        std::vector<Team> teams = Teams(40, 5);
        std::vector<std::uint32_t> busyUntil(teams.size(), 0);
        std::uint32_t short_ = 0;
        std::uint32_t checks = 0;
        std::uint32_t mostKept = 0;
        std::set<std::uint32_t> seen;
        for (std::uint32_t t = 10; t < 2 * 86400; t += 10, ++checks)
        {
            std::uint32_t whole = 0;
            for (std::size_t i = 0; i < teams.size(); ++i)
            {
                if (teams[i].KeptUntil)
                    teams[i].Online = teams[i].Size;
                else if (busyUntil[i] <= t)
                    teams[i].Online = random() % 3;

                if (teams[i].IsWhole() && random() % 180 == 0)
                    busyUntil[i] = t + 180;

                teams[i].Free = busyUntil[i] <= t;
                whole += teams[i].IsWhole();
            }

            if (t > 60 && whole < 3)
                ++short_;

            std::set<std::size_t> const kept = Set(Choose(teams, 3, t));
            mostKept = std::max<std::uint32_t>(mostKept, kept.size());
            for (std::size_t i = 0; i < teams.size(); ++i)
            {
                if (!kept.contains(i))
                    teams[i].KeptUntil = 0;
                else if (!teams[i].KeptUntil)
                {
                    teams[i].KeptUntil = t + 3600 + random() % 7200;
                    seen.insert(teams[i].Id);
                }
            }
        }

        std::cout << "two days: " << 100.0 * short_ / checks
                  << " % of the checks below three whole free teams, at most " << mostKept << " kept, " << seen.size()
                  << " different teams\n";
        Check(short_ * 20 < checks, "below three only while a new team logs in");
        Check(mostKept <= 8, "never many more kept than wanted");
        Check(seen.size() > 25, "most teams have their turn");
    }

    std::cout << "kept-team: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
