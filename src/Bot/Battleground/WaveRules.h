/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WAVERULES_H
#define PLAYERBOTS_WAVERULES_H

#include <chrono>
#include <optional>

// When a dead player of a battleground gives up its body: the spirit guides raise everybody who
// waits with them at once, in waves
namespace BgSide
{
using namespace std::chrono_literals;

constexpr std::chrono::milliseconds RELEASE_DELAY = 6s;  // spells under way would follow the ghost
constexpr std::chrono::milliseconds RELEASE_NOTICES = 1s;
// From the release until it waits with the spirit guide
constexpr std::chrono::milliseconds RELEASE_REACHES = 1s;  // at best: a nearer wave is lost anyway
constexpr std::chrono::milliseconds RELEASE_TO_QUEUE = 2s;

// Whoever would lose the next wave only by waiting releases as soon as it can; `untilWave` is nothing where no clock is
// known
constexpr bool ReleasesNow(std::chrono::milliseconds dead, std::optional<std::chrono::milliseconds> untilWave)
{
    if (dead >= RELEASE_DELAY)
        return true;
    return untilWave && dead >= RELEASE_NOTICES && *untilWave >= RELEASE_REACHES &&
           *untilWave < RELEASE_DELAY - dead + RELEASE_TO_QUEUE;
}
}  // namespace BgSide

#endif
