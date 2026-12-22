/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WATCHCHOICE_H
#define _PLAYERBOT_WATCHCHOICE_H

#include <algorithm>
#include <cstdint>
#include <vector>

// The login watch's choice (global progression GP38): which online bot of the watcher's race and class it watches.
// No server types, so tests/watch-choice-selftest.cpp checks it offline
namespace WatchChoice
{
// The bot to watch of `candidates` (the guid counters of the online bots of the watcher's race and class, any order,
// repeats allowed): `current` itself when `keep` and it is one of them (a relog, a bot still there), else the first
// after `current` by guid counter, wrapping round to the lowest (the rotation, a bot gone); 0 when there is none
inline uint32_t Pick(std::vector<uint32_t> candidates, uint32_t current, bool keep)
{
    if (candidates.empty())
        return 0;

    std::sort(candidates.begin(), candidates.end());
    if (keep && std::binary_search(candidates.begin(), candidates.end(), current))
        return current;

    auto const after = std::upper_bound(candidates.begin(), candidates.end(), current);
    return after == candidates.end() ? candidates.front() : *after;
}

// The bot's place in the rotation, 1 for the lowest guid counter, 0 when it is not one of `candidates`
inline uint32_t PlaceOf(std::vector<uint32_t> candidates, uint32_t bot)
{
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    auto const found = std::lower_bound(candidates.begin(), candidates.end(), bot);
    return found != candidates.end() && *found == bot ? uint32_t(found - candidates.begin() + 1) : 0;
}

// The number of distinct bots in `candidates`
inline uint32_t CountOf(std::vector<uint32_t> candidates)
{
    std::sort(candidates.begin(), candidates.end());
    return uint32_t(std::unique(candidates.begin(), candidates.end()) - candidates.begin());
}
}  // namespace WatchChoice

#endif
