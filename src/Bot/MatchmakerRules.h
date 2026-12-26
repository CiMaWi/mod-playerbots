/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MATCHMAKERRULES_H
#define _PLAYERBOT_MATCHMAKERRULES_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

// One resident team the pick may draw
struct MatchmakerCandidate
{
    std::uint32_t TeamId = 0;
    std::uint32_t Mmr = 0;
    bool Busy = false;  // a member is offline, in a battleground or its queue, a dungeon or raid, the LFG or a move
    bool Pinned = false;
    bool World = false;  // no ladder team: drawn only when no ladder team can be
};

struct MatchmakerSettings
{
    std::uint32_t MmrWidth = 150;
    std::uint32_t Window = 200;
    std::uint32_t WindowGrowth = 5;  // per second of wait
};

struct MatchmakerPick
{
    std::int32_t Index = -1;     // into the candidates; -1: none could be drawn
    std::uint32_t Window = 0;    // the MMR window drawn from (0: unrated, no window)
    std::uint32_t Eligible = 0;  // candidates inside the window
    bool Widened = false;        // the window doubled: the nearest team is farther than the wait allows
};

// Which bot team answers a request for an arena match. Pure: tests/matchmaker-rules-selftest.cpp runs the same code.
namespace MatchmakerRules
{
inline std::uint32_t Distance(std::uint32_t a, std::uint32_t b) { return a > b ? a - b : b - a; }

// A request of the world ends after the time limit, so that its team is free again; a person waits as long as they like
inline bool GivesUp(bool worldAsks, std::uint32_t ageMs, std::uint32_t limitMs)
{
    return worldAsks && ageMs >= limitMs;
}

// Draws among the ladder teams or among those of the world, without the newest `skipped` recent opponents
inline MatchmakerPick PickAmong(std::uint32_t mmr, bool rated, std::uint32_t waitSeconds,
                                std::vector<MatchmakerCandidate> const& candidates,
                                std::vector<std::uint32_t> const& recent, std::size_t skipped,
                                MatchmakerSettings const& settings, float roll, bool world)
{
    MatchmakerPick result;
    auto const recentBegin = recent.end() - static_cast<std::ptrdiff_t>(std::min(skipped, recent.size()));
    std::vector<std::pair<std::size_t, std::uint32_t>> eligible;  // index, MMR distance
    std::uint32_t nearest = std::numeric_limits<std::uint32_t>::max();
    for (std::size_t i = 0; i < candidates.size(); ++i)
    {
        MatchmakerCandidate const& candidate = candidates[i];
        if (candidate.Busy || candidate.Pinned || candidate.World != world ||
            std::find(recentBegin, recent.end(), candidate.TeamId) != recent.end())
            continue;

        std::uint32_t const distance = rated ? Distance(mmr, candidate.Mmr) : 0;
        eligible.emplace_back(i, distance);
        nearest = std::min(nearest, distance);
    }

    if (eligible.empty())
        return result;

    std::uint32_t window = 0;
    if (rated)
    {
        constexpr std::uint32_t Widest = std::numeric_limits<std::uint32_t>::max();
        window = std::max<std::uint32_t>(settings.Window + settings.WindowGrowth * waitSeconds, 1);
        result.Widened = window < nearest;
        while (window < nearest)
            window = window > Widest / 2 ? Widest : window * 2;
    }

    std::vector<std::pair<std::size_t, double>> weighted;
    double total = 0.0;
    for (auto const& [index, distance] : eligible)
    {
        if (rated && distance > window)
            continue;

        double const scaled = static_cast<double>(distance) / std::max<std::uint32_t>(settings.MmrWidth, 1);
        double const weight = 1.0 / (1.0 + scaled * scaled);
        weighted.emplace_back(index, weight);
        total += weight;
    }

    result.Window = window;
    result.Eligible = static_cast<std::uint32_t>(weighted.size());
    result.Index = static_cast<std::int32_t>(weighted.back().first);
    double target = std::clamp(static_cast<double>(roll), 0.0, 1.0) * total;
    for (auto const& [index, weight] : weighted)
    {
        if (target < weight)
        {
            result.Index = static_cast<std::int32_t>(index);
            break;
        }

        target -= weight;
    }

    return result;
}

// Draws one candidate, a ladder team if one can be: never a busy or pinned one, rated inside an MMR window that grows
// with the wait (an empty window doubles until it holds a candidate), weighted by 1 / (1 + (distance / MmrWidth)^2);
// unrated uniformly. Recent opponents (oldest first) are left out; when only those are left, only the newest one is.
// When a team of the world asks and only its newest opponent is left, that one is drawn: two teams alone may meet again
// and again. roll is in [0, 1)
inline MatchmakerPick Pick(std::uint32_t mmr, bool rated, bool worldAsks, std::uint32_t waitSeconds,
                           std::vector<MatchmakerCandidate> const& candidates, std::vector<std::uint32_t> const& recent,
                           MatchmakerSettings const& settings, float roll)
{
    auto const among = [&](std::size_t skipped, bool world)
    { return PickAmong(mmr, rated, waitSeconds, candidates, recent, skipped, settings, roll, world); };

    for (bool const world : {false, true})
        for (std::size_t const skipped : {recent.size(), std::size_t{1}})
            if (MatchmakerPick const pick = among(skipped, world); pick.Index >= 0)
                return pick;

    if (worldAsks)
        for (bool const world : {false, true})
            if (MatchmakerPick const pick = among(0, world); pick.Index >= 0)
                return pick;

    return {};
}
}  // namespace MatchmakerRules

#endif
