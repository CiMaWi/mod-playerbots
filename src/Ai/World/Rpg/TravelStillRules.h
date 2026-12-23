/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRAVELSTILLRULES_H
#define PLAYERBOTS_TRAVELSTILLRULES_H

#include <cstdint>
#include <limits>

#include "TravelWalkRules.h"

namespace TravelWalk
{
// A strike needs the chance to walk since the order before (pathing PB13i). An order within SAME_ORDER_MS of it is
// that order again (at a run 2 yd take 0.3 s): no strike, the count stays and the comparison keeps the earlier order.
// A steering step, a span the trip did not own the bot's walk (fight, loot, rest, giver, control:
// TravelProgress::State::Breaks) or another move given in between starts the count again
constexpr std::uint32_t SAME_ORDER_MS = 600;
inline bool SameOrder(std::uint32_t ageMs) { return ageMs < SAME_ORDER_MS; }

struct SinceOrder
{
    std::uint32_t ageMs{std::numeric_limits<std::uint32_t>::max()};  // none given: the largest
    bool stepped{false};                                             // SteppedSince
    bool interrupted{false};                                         // the trip's clocks paused in between
    bool movedElsewise{false};                                       // the last move given is not the follower's
};

inline bool StillSince(std::uint8_t& strikes, bool samePlace, float movedYards, float placeYards,
                       SinceOrder const& since)
{
    if (SameOrder(since.ageMs))
        return false;
    return StillOrder(strikes, samePlace, movedYards, placeYards,
                      since.stepped || since.interrupted || since.movedElsewise);
}
}  // namespace TravelWalk

#endif
