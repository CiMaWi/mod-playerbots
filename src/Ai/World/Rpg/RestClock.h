/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RESTCLOCK_H
#define PLAYERBOTS_RESTCLOCK_H

#include <algorithm>
#include <cstdint>

// awareness AU.26: a recovery and a rest to full are not walking time. The one fact both walk clocks and the quest
// order's bound read: the bot's recovery runs, or its rest to full does. Pure, so the selftests compile it
namespace TravelProgress
{
// One continuous rest pauses a clock at most this long, the recovery's net (AwarenessRules::RECOVER_NET_SECONDS) and a
// little: every trip and order ends
constexpr std::uint32_t REST_PAUSE_MAX_MS = 190 * 1000;

struct RestClock
{
    // The fact as it is now (idempotent): a rest begins or ends here
    void Note(std::uint32_t now, bool rests)
    {
        if (rests == _on)
            return;
        if (rests)
            _sinceMs = now;
        else
            _closedMs += Running(now);
        _on = rests;
    }

    // A rest runs and still pauses
    bool Pauses(std::uint32_t now) const { return _on && now - _sinceMs < REST_PAUSE_MAX_MS; }

    // The time rests have paused so far (wraps): the difference of two reads is the rest between them
    std::uint32_t PausedMs(std::uint32_t now) const { return _closedMs + (_on ? Running(now) : 0); }

private:
    std::uint32_t Running(std::uint32_t now) const { return std::min(now - _sinceMs, REST_PAUSE_MAX_MS); }

    std::uint32_t _sinceMs{0};
    std::uint32_t _closedMs{0};
    bool _on{false};
};
}  // namespace TravelProgress

#endif
