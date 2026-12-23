/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MATCHMAKERRULES_H
#define PLAYERBOTS_MATCHMAKERRULES_H

#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

#include "Define.h"

// One resident team the pick may draw
struct MatchmakerCandidate
{
    uint32 TeamId = 0;
    uint32 Mmr = 0;
    bool Busy = false;  // a member is offline, in a battleground or its queue, a dungeon or raid, the LFG or a move
    bool Pinned = false;
    bool World = false;  // no ladder team: drawn only when no ladder team can be
};

struct MatchmakerSettings
{
    uint32 MmrWidth = 150;
    uint32 Window = 200;
    uint32 WindowGrowth = 5;  // per second of wait
};

struct MatchmakerPick
{
    int32 Index = -1;      // into the candidates; -1: none could be drawn
    uint32 Window = 0;     // the MMR window drawn from (0: unrated, no window)
    uint32 Eligible = 0;   // candidates inside the window
    bool Widened = false;  // the window doubled: the nearest team is farther than the wait allows
};

// The matchmaker's draw: pure, so tests/matchmaker-selftest.cpp runs it too
namespace MatchmakerRules
{
inline uint32 Distance(uint32 a, uint32 b) { return a > b ? a - b : b - a; }

// The draw among the ladder teams (world false) or the world's (true)
inline MatchmakerPick PickAmong(uint32 mmr, bool rated, uint32 waitSeconds,
                                std::vector<MatchmakerCandidate> const& candidates, std::vector<uint32> const& recent,
                                MatchmakerSettings const& settings, float roll, bool world)
{
    MatchmakerPick result;
    // First without every recent opponent; when only those are left, without the newest one
    for (size_t const skipped : {recent.size(), std::min<size_t>(recent.size(), 1)})
    {
        auto const recentBegin = recent.end() - static_cast<std::ptrdiff_t>(skipped);
        std::vector<std::pair<size_t, uint32>> eligible;  // index, MMR distance
        uint32 nearest = std::numeric_limits<uint32>::max();
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            MatchmakerCandidate const& candidate = candidates[i];
            if (candidate.Busy || candidate.Pinned || candidate.World != world ||
                std::find(recentBegin, recent.end(), candidate.TeamId) != recent.end())
                continue;

            uint32 const distance = rated ? Distance(mmr, candidate.Mmr) : 0;
            eligible.emplace_back(i, distance);
            nearest = std::min(nearest, distance);
        }

        if (eligible.empty())
            continue;

        uint32 window = 0;
        if (rated)
        {
            window = std::max<uint32>(settings.Window + settings.WindowGrowth * waitSeconds, 1);
            result.Widened = window < nearest;
            while (window < nearest)
                window =
                    window > std::numeric_limits<uint32>::max() / 2 ? std::numeric_limits<uint32>::max() : window * 2;
        }

        std::vector<std::pair<size_t, double>> weighted;
        double total = 0.0;
        for (auto const& [index, distance] : eligible)
        {
            if (rated && distance > window)
                continue;

            double const scaled = static_cast<double>(distance) / std::max<uint32>(settings.MmrWidth, 1);
            double const weight = 1.0 / (1.0 + scaled * scaled);
            weighted.emplace_back(index, weight);
            total += weight;
        }

        result.Window = window;
        result.Eligible = static_cast<uint32>(weighted.size());
        result.Index = static_cast<int32>(weighted.back().first);
        double target = std::clamp(static_cast<double>(roll), 0.0, 1.0) * total;
        for (auto const& [index, weight] : weighted)
        {
            if (target < weight)
            {
                result.Index = static_cast<int32>(index);
                break;
            }

            target -= weight;
        }

        return result;
    }

    return result;
}

// Draws one candidate, a ladder team if one can be: never a busy, pinned or recent one (oldest first; when only
// recent ones are left, all but the newest may be drawn), rated inside an MMR window that grows with the wait (an
// empty window doubles until it holds a candidate), weighted by 1 / (1 + (distance / MmrWidth)^2); unrated
// uniformly. roll is in [0, 1)
inline MatchmakerPick Pick(uint32 mmr, bool rated, uint32 waitSeconds,
                           std::vector<MatchmakerCandidate> const& candidates, std::vector<uint32> const& recent,
                           MatchmakerSettings const& settings, float roll)
{
    MatchmakerPick const ladder = PickAmong(mmr, rated, waitSeconds, candidates, recent, settings, roll, false);
    return ladder.Index >= 0 ? ladder : PickAmong(mmr, rated, waitSeconds, candidates, recent, settings, roll, true);
}
}  // namespace MatchmakerRules

#endif
