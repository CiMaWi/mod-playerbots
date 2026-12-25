/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Which bot team answers a request for an arena match (src/Bot/MatchmakerRules.h). Exit code 1 on a failed check.

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "MatchmakerRules.h"

using namespace MatchmakerRules;

namespace
{
constexpr std::uint32_t Draws = 1000;
constexpr std::uint32_t PlayerMmr = 1500;
constexpr bool Person = false;
constexpr bool WorldAsks = true;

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
    std::cout << "FAIL " << what << "\n";
}

struct Drawn
{
    std::map<std::uint32_t, std::uint32_t> Counts;  // by team
    std::uint32_t Farthest = 0;
};

// Evenly spread rolls: the counts are the weights' shares
Drawn Draw(std::uint32_t mmr, bool rated, bool worldAsks, std::uint32_t wait, std::vector<std::uint32_t> const& recent,
           std::vector<MatchmakerCandidate> const& pool, MatchmakerSettings const& settings)
{
    Drawn drawn;
    for (std::uint32_t i = 0; i < Draws; ++i)
    {
        MatchmakerPick const pick =
            Pick(mmr, rated, worldAsks, wait, pool, recent, settings, (static_cast<float>(i) + 0.5f) / Draws);
        if (pick.Index < 0)
            continue;

        MatchmakerCandidate const& picked = pool[pick.Index];
        ++drawn.Counts[picked.TeamId];
        drawn.Farthest = std::max(drawn.Farthest, Distance(mmr, picked.Mmr));
    }

    return drawn;
}

// The team drawn, 0 for none
std::uint32_t Team(bool worldAsks, std::vector<std::uint32_t> const& recent,
                   std::vector<MatchmakerCandidate> const& pool)
{
    MatchmakerPick const pick = Pick(PlayerMmr, true, worldAsks, 0, pool, recent, {}, 0.5f);
    return pick.Index < 0 ? 0 : pool[pick.Index].TeamId;
}

void WindowAndWeights(std::vector<MatchmakerCandidate> const& candidates, MatchmakerSettings const& settings)
{
    Drawn const now = Draw(PlayerMmr, true, Person, 0, {}, candidates, settings);
    std::map<std::uint32_t, std::uint32_t> counts = now.Counts;
    Check(!counts.contains(200) && !counts.contains(201), "no busy and no pinned team is drawn");
    Check(counts[105] > counts[104] && counts[105] > counts[106], "the nearest team is the most likely");
    Check(counts[104] > counts[103] && counts[106] > counts[107], "the weight falls off with the distance");
    Check(now.Farthest <= 200, "no draw outside the window");
    Check(Pick(PlayerMmr, true, Person, 0, candidates, {}, settings, 0.5f).Window == 200, "the window at wait 0");
    Check(Pick(PlayerMmr, true, Person, 30, candidates, {}, settings, 0.5f).Window == 500, "the window at wait 30 s");
    std::uint32_t const later = Draw(PlayerMmr, true, Person, 30, {}, candidates, settings).Farthest;
    Check(later > 200 && later <= 500, "after 30 s farther teams are drawn");

    // An empty window doubles until it holds a team: 200 -> 1600 reaches 1400-1900 from 3000
    MatchmakerPick const distant = Pick(3000, true, Person, 0, candidates, {}, settings, 0.5f);
    Check(distant.Index >= 0 && distant.Window == 1600 && distant.Eligible == 6 && distant.Widened,
          "a distant player gets the nearest teams");

    // Skirmish: no MMR weight, every free team equally likely
    counts = Draw(0, false, Person, 0, {}, candidates, settings).Counts;
    Check(counts.size() == 10 && std::all_of(counts.begin(), counts.end(), [](auto const& count)
                                             { return count.second >= 90 && count.second <= 110; }),
          "skirmish draws are uniform over the free teams");
}

void RecentOpponents(std::vector<MatchmakerCandidate> const& candidates, MatchmakerSettings const& settings)
{
    std::map<std::uint32_t, std::uint32_t> counts =
        Draw(PlayerMmr, true, Person, 0, {105, 104, 106}, candidates, settings).Counts;
    Check(!counts.contains(104) && !counts.contains(105) && !counts.contains(106) && counts.size() == 2,
          "no recent opponent while others are free");

    // Only recent teams free: every one but the newest may be drawn, whoever asks
    std::vector<MatchmakerCandidate> const recentOnly = {
        {1, 1500, false, false}, {2, 1500, false, false}, {3, 1500, false, false}, {4, 1500, true, false}};
    for (bool const worldAsks : {Person, WorldAsks})
    {
        counts = Draw(PlayerMmr, true, worldAsks, 0, {1, 2, 3}, recentOnly, settings).Counts;
        Check(!counts.contains(3) && !counts.contains(4) && counts[1] > 0 && counts[2] > 0,
              "with only recent teams free the newest is left out");
    }

    // Draws in a row with the last 3 opponents skipped, random rolls (fixed seed)
    std::uint32_t seed = 12345;
    std::vector<std::uint32_t> recent;
    std::map<std::uint32_t, std::uint32_t> variety;
    std::uint32_t repeats = 0;
    std::uint32_t most = 0;
    for (std::uint32_t i = 0; i < Draws; ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        float const roll = static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
        MatchmakerPick const pick = Pick(PlayerMmr, true, Person, 0, candidates, recent, settings, roll);
        if (pick.Index < 0)
            continue;

        std::uint32_t const teamId = candidates[pick.Index].TeamId;
        repeats += !recent.empty() && recent.back() == teamId;
        most = std::max(most, ++variety[teamId]);
        recent.push_back(teamId);
        if (recent.size() > 3)
            recent.erase(recent.begin());
    }

    Check(repeats == 0, "no opponent twice in a row");
    Check(variety.size() >= 5 && most <= Draws / 2, "the opponents vary");
}

void TwoTeamsAlone()
{
    // Teams 1 and 2 of the world just met and 1 asks again: the asking team counts as busy
    std::vector<MatchmakerCandidate> const pair = {{1, 1500, true, false, true}, {2, 1500, false, false, true}};
    Check(Team(WorldAsks, {2}, pair) == 2, "two world teams that just met meet again");
    Check(Team(WorldAsks, {2, 2, 2}, pair) == 2, "and again after several matches");
    Check(Team(Person, {2}, pair) == 0, "a person does not get the opponent of the last match");

    std::vector<MatchmakerCandidate> three = pair;
    three.push_back({3, 1900, false, false, true});
    Check(Team(WorldAsks, {2}, three) == 3, "another free team comes before the newest opponent");

    // A ladder team that is the newest opponent does not stand before a free team of the world
    std::vector<MatchmakerCandidate> const mixed = {{5, 1500, false, false}, {6, 1500, false, false, true}};
    Check(Team(WorldAsks, {5}, mixed) == 6, "the newest opponent comes last, of whichever kind it is");

    std::vector<MatchmakerCandidate> const alone = {{1, 1500, true, false, true}};
    Check(Team(WorldAsks, {2}, alone) == 0, "a team alone finds nobody");
}

void TimeLimit()
{
    constexpr std::uint32_t Limit = 120000;
    Check(!GivesUp(WorldAsks, Limit - 1, Limit), "a request of the world waits up to the limit");
    Check(GivesUp(WorldAsks, Limit, Limit), "a request of the world ends at the limit");
    Check(!GivesUp(Person, 10 * Limit, Limit), "a person's request has no limit");
}
}  // namespace

int main()
{
    MatchmakerSettings settings;
    settings.MmrWidth = 100;
    settings.Window = 200;
    settings.WindowGrowth = 10;
    // Teams 100-109 at MMR 1000-1900 (team 105 at the player's MMR), a busy team at 1500, a pinned one at 1510
    std::vector<MatchmakerCandidate> candidates;
    for (std::uint32_t i = 0; i < 10; ++i)
        candidates.push_back({100 + i, 1000 + i * 100, false, false});

    candidates.push_back({200, 1500, true, false});
    candidates.push_back({201, 1510, false, true});

    WindowAndWeights(candidates, settings);
    RecentOpponents(candidates, settings);
    TwoTeamsAlone();
    TimeLimit();

    std::vector<MatchmakerCandidate> busyOnly = candidates;
    for (MatchmakerCandidate& candidate : busyOnly)
        candidate.Busy = true;

    Check(Pick(PlayerMmr, true, WorldAsks, 600, busyOnly, {}, settings, 0.5f).Index < 0, "no draw among busy teams");

    // A team of the world only while no ladder team is free, and a far one counts as such
    std::vector<MatchmakerCandidate> mixed = {{1, 2500, false, false}, {2, 1500, false, false, true}};
    MatchmakerPick const ladderFirst = Pick(PlayerMmr, true, Person, 0, mixed, {}, settings, 0.5f);
    Check(ladderFirst.Index == 0 && ladderFirst.Widened, "a free ladder team comes before a world team");
    mixed[0].Busy = true;
    MatchmakerPick const world = Pick(PlayerMmr, true, Person, 0, mixed, {}, settings, 0.5f);
    Check(world.Index == 1 && !world.Widened, "a world team answers while every ladder team is busy");

    std::cout << "matchmaker-rules: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
