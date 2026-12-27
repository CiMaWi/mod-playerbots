/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_POLLCLOCKSTATE_H
#define _PLAYERBOT_POLLCLOCKSTATE_H

#include <algorithm>
#include <cstdint>

namespace BotEvents
{
// Logic cost LH17: the checks the regular poll would have made, counted on through a named wait, which ends at the
// first of them at or after its due. A poll check is the first update a step or more after the last one and the
// overrun is dropped (PlayerbotAIBase::TickDelay), so its times follow from the updates alone: a wait of whole steps
// would end late
struct PollClock
{
    // A due is read some ms into its check, the poll's a few later in theirs: a wait may end one poll check early
    // (which decides nothing and names the next), never late
    static constexpr std::uint32_t MARGIN_MS = 10;

    std::uint32_t stepMs{0};  // the bot's poll step (BotEvents::STEP_CHECK_MS and its stagger)
    std::uint32_t leftMs{0};  // to the next poll check
    std::uint32_t dueMs{0};
    std::uint32_t passedMs{0};
    std::uint32_t namedAt{0};

    // At the end of a check. due 0: the next poll check
    void Name(std::uint32_t due, std::uint32_t step, std::uint32_t now)
    {
        stepMs = step;
        leftMs = step;
        dueMs = due;
        passedMs = 0;
        namedAt = now;
    }

    // One update; true: the named check is now. Both clocks are asked, the updates' sum (game time: the book of
    // failures, the wait aside) and getMSTime
    bool Tick(std::uint32_t elapsed, std::uint32_t now)
    {
        passedMs += elapsed;
        leftMs = leftMs > elapsed ? leftMs - elapsed : 0;
        if (leftMs)
            return false;
        leftMs = stepMs;
        return std::max(passedMs, now - namedAt) + MARGIN_MS >= dueMs;
    }

    // Whether the last update was one of the poll's checks
    bool AtCheck() const { return leftMs == stepMs; }
};
}  // namespace BotEvents

#endif
