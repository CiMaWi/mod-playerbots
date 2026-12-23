/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the matchmaker's draw (src/Bot/MatchmakerRules.h) on made-up candidates. Exit code 1 on a
// failed check.
#include <algorithm>
#include <cstdio>
#include <format>
#include <map>
#include <string>
#include <vector>

#include "MatchmakerRules.h"

namespace
{
uint32 checks = 0;
uint32 failures = 0;

void Check(bool ok, std::string const& what)
{
    ++checks;
    if (ok)
        return;

    ++failures;
    std::printf("FAIL: %s\n", what.c_str());
}

void PrintLine(std::string const& line) { std::printf("%s\n", line.c_str()); }
}  // namespace

int main()
{
    using MatchmakerRules::Distance;
    using MatchmakerRules::Pick;

    constexpr uint32 Draws = 1000;
    constexpr uint32 PlayerMmr = 1500;
    MatchmakerSettings settings;
    settings.MmrWidth = 100;
    settings.Window = 200;
    settings.WindowGrowth = 10;
    // Teams 100-109 at MMR 1000-1900 (team 105 at the player's MMR), a busy team at 1500, a pinned one at 1510
    std::vector<MatchmakerCandidate> candidates;
    for (uint32 i = 0; i < 10; ++i)
        candidates.push_back({100 + i, 1000 + i * 100, false, false});

    candidates.push_back({200, 1500, true, false});
    candidates.push_back({201, 1510, false, true});

    // Evenly spread rolls: the counts are the weights' shares
    auto const draw = [&](uint32 mmr, bool rated, uint32 wait, std::vector<uint32> const& recent,
                          std::vector<MatchmakerCandidate> const& pool, uint32& maxDistance)
    {
        std::map<uint32, uint32> counts;
        maxDistance = 0;
        for (uint32 i = 0; i < Draws; ++i)
        {
            MatchmakerPick const pick =
                Pick(mmr, rated, wait, pool, recent, settings, (static_cast<float>(i) + 0.5f) / Draws);
            if (pick.Index < 0)
                continue;

            MatchmakerCandidate const& picked = pool[pick.Index];
            ++counts[picked.TeamId];
            maxDistance = std::max(maxDistance, Distance(mmr, picked.Mmr));
        }

        return counts;
    };

    uint32 maxDistance = 0;
    std::map<uint32, uint32> counts = draw(PlayerMmr, true, 0, {}, candidates, maxDistance);
    Check(!counts.contains(200) && !counts.contains(201), "a busy or pinned team was picked");
    Check(counts[105] > counts[104] && counts[105] > counts[106], "the nearest team is not the most likely");
    Check(counts[104] > counts[103] && counts[106] > counts[107], "the weight does not fall off with the distance");
    Check(maxDistance <= 200, std::format("a pick at distance {} outside the window 200", maxDistance));
    Check(Pick(PlayerMmr, true, 0, candidates, {}, settings, 0.5f).Window == 200, "window at wait 0 is not 200");
    Check(Pick(PlayerMmr, true, 30, candidates, {}, settings, 0.5f).Window == 500, "window at wait 30 s is not 500");
    uint32 maxDistanceLater = 0;
    draw(PlayerMmr, true, 30, {}, candidates, maxDistanceLater);
    Check(maxDistanceLater > 200 && maxDistanceLater <= 500,
          std::format("after 30 s the farthest pick is at {} (want 201-500)", maxDistanceLater));
    PrintLine(
        std::format("MATCHMAKER selftest weights, mmr {} wait 0: #103 {} #104 {} #105 {} #106 {} #107 {}; "
                    "wait 30 s: farthest pick at distance {}",
                    PlayerMmr, counts[103], counts[104], counts[105], counts[106], counts[107], maxDistanceLater));

    // An empty window doubles until it holds a team: 200 -> 1600 reaches 1400-1900 from 3000
    MatchmakerPick const distant = Pick(3000, true, 0, candidates, {}, settings, 0.5f);
    Check(
        distant.Index >= 0 && distant.Window == 1600 && distant.Eligible == 6,
        std::format("distant player: index {} window {} eligible {}", distant.Index, distant.Window, distant.Eligible));

    counts = draw(PlayerMmr, true, 0, {105, 104, 106}, candidates, maxDistance);
    Check(!counts.contains(104) && !counts.contains(105) && !counts.contains(106) && counts.size() == 2,
          "a recent opponent was picked");

    // Only recent teams free: every one but the newest may be drawn
    std::vector<MatchmakerCandidate> const recentOnly = {
        {1, 1500, false, false}, {2, 1500, false, false}, {3, 1500, false, false}, {4, 1500, true, false}};
    counts = draw(PlayerMmr, true, 0, {1, 2, 3}, recentOnly, maxDistance);
    Check(!counts.contains(3) && !counts.contains(4) && counts[1] > 0 && counts[2] > 0,
          "with only recent teams free the newest was picked, or none");

    std::vector<MatchmakerCandidate> busyOnly = candidates;
    for (MatchmakerCandidate& candidate : busyOnly)
        candidate.Busy = true;

    Check(Pick(PlayerMmr, true, 600, busyOnly, {}, settings, 0.5f).Index < 0, "a pick among busy teams only");

    // A team of the world only while no ladder team is free, and a far one counts as such
    std::vector<MatchmakerCandidate> mixed = {{1, 2500, false, false}, {2, 1500, false, false, true}};
    MatchmakerPick const ladderFirst = Pick(PlayerMmr, true, 0, mixed, {}, settings, 0.5f);
    Check(ladderFirst.Index == 0 && ladderFirst.Widened, "a world team was picked before a free ladder team");
    mixed[0].Busy = true;
    MatchmakerPick const world = Pick(PlayerMmr, true, 0, mixed, {}, settings, 0.5f);
    Check(world.Index == 1 && !world.Widened, "no world team was picked with every ladder team busy");

    // Skirmish: no MMR weight, every free team equally likely
    counts = draw(0, false, 0, {}, candidates, maxDistance);
    bool even = counts.size() == 10;
    for (auto const& [teamId, count] : counts)
        even = even && count >= 90 && count <= 110;

    Check(even, "skirmish picks are not uniform over the free teams");

    // Variety: picks in a row with the last 3 opponents skipped, random rolls (fixed seed)
    uint32 seed = 12345;
    auto const roll = [&seed]()
    {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
    };

    std::vector<uint32> recent;
    std::map<uint32, uint32> variety;
    uint32 repeats = 0;
    uint32 distanceSum = 0;
    for (uint32 i = 0; i < Draws; ++i)
    {
        MatchmakerPick const pick = Pick(PlayerMmr, true, 0, candidates, recent, settings, roll());
        if (pick.Index < 0)
            continue;

        uint32 const teamId = candidates[pick.Index].TeamId;
        if (!recent.empty() && recent.back() == teamId)
            ++repeats;

        ++variety[teamId];
        distanceSum += Distance(PlayerMmr, candidates[pick.Index].Mmr);
        recent.push_back(teamId);
        if (recent.size() > 3)
            recent.erase(recent.begin());
    }

    uint32 most = 0;
    std::string listing;
    for (auto const& [teamId, count] : variety)
    {
        most = std::max(most, count);
        listing += std::format(" #{} (mmr {}): {}", teamId, 1000 + (teamId - 100) * 100, count);
    }

    Check(repeats == 0, std::format("{} picks repeated the previous opponent", repeats));
    Check(variety.size() >= 5 && most <= Draws / 2,
          std::format("{} distinct opponents, the most frequent {} times", variety.size(), most));
    PrintLine(
        std::format("MATCHMAKER selftest variety, {} picks in a row (mmr {}, 3 recent skipped, mean distance "
                    "{}):{}",
                    Draws, PlayerMmr, distanceSum / Draws, listing));
    std::printf("matchmaker: %u passed, %u failed\n", checks - failures, failures);
    return failures ? 1 : 0;
}
