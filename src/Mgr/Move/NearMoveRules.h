/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NEARMOVERULES_H
#define _PLAYERBOT_NEARMOVERULES_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "BotMotionRules.h"
#include "PathStretches.h"

// When a move in an arena or battleground asks the core's near move (Acore::NearMove), and for which place on its way.
// Game-free: MovementActions.cpp does what it says. Proven by tests/near-move-rules-selftest.cpp.
namespace NearMoveRules
{
using BotMotionRules::Place;

// The near move looks so far, over the ground (Acore::NearMove::LINE_LENGTH)
constexpr float AHEAD_YARDS = 30.0f;
// Two goals this near to each other are the same goal
constexpr float SAME_GOAL_YARDS = 3.0f;
// The bot is still where its jump landed
constexpr float AT_LANDING_YARDS = 3.0f;
// After this time the bot can have other health, another speed or another place, and the answer can be another
constexpr std::uint32_t ASKED_MS = 30 * 1000;

inline float Flat(Place const& a, Place const& b) { return std::hypot(a.x - b.x, a.y - b.y); }
inline float Apart(Place const& a, Place const& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

// Where a bot without a way to the point looks: at the point, or AHEAD_YARDS toward it
inline Place Toward(Place const& here, Place const& point)
{
    float const yards = Flat(here, point);
    if (yards <= AHEAD_YARDS)
        return point;

    float const share = AHEAD_YARDS / yards;
    return {here.x + (point.x - here.x) * share, here.y + (point.y - here.y) * share,
            here.z + (point.z - here.z) * share};
}

struct Ahead
{
    Place goal;
    float yards = 0.0f;     // walked to it
    bool overFloor = true;  // nothing but floor on the way to it
};

// The share of the step from a to b at which it leaves the circle of AHEAD_YARDS round the centre
inline std::optional<float> LeavesAt(Place const& centre, Place const& a, Place const& b)
{
    float const dx = b.x - a.x;
    float const dy = b.y - a.y;
    float const ax = a.x - centre.x;
    float const ay = a.y - centre.y;
    float const square = dx * dx + dy * dy;
    float const half = ax * dx + ay * dy;
    float const root = half * half - square * (ax * ax + ay * ay - AHEAD_YARDS * AHEAD_YARDS);
    if (square <= 0.0f || root < 0.0f)
        return std::nullopt;

    float const share = (std::sqrt(root) - half) / square;
    return share >= 0.0f && share <= 1.0f ? std::optional<float>(share) : std::nullopt;
}

// The last place of the way that is within AHEAD_YARDS of its start, over the ground. A way that goes round comes back
// to such a place late, and a jump there saves the whole round. A place inside a stretch is on no floor and does not
// count.
template <class Points>
Ahead AheadOn(Points const& way, Acore::PathStretches::Stretches const& stretches)
{
    auto const at = [&way](std::size_t index) { return Place{way[index].x, way[index].y, way[index].z}; };
    Place const start = at(0);
    Ahead ahead{start};
    float walked = 0.0f;
    bool overFloor = true;
    auto stretch = stretches.begin();
    for (std::size_t index = 1; index < way.size(); ++index)
    {
        Place const from = at(index - 1);
        Place const to = at(index);
        float const step = Apart(from, to);
        while (stretch != stretches.end() && stretch->to < index)
            ++stretch;

        bool const inStretch = stretch != stretches.end() && stretch->from < index;
        overFloor = overFloor && !inStretch;
        if (Flat(start, to) <= AHEAD_YARDS)
        {
            if (!inStretch || stretch->to == index)
                ahead = {to, walked + step, overFloor};
        }
        else if (std::optional<float> const share = inStretch ? std::nullopt : LeavesAt(start, from, to))
            ahead = {{from.x + (to.x - from.x) * *share, from.y + (to.y - from.y) * *share,
                      from.z + (to.z - from.z) * *share},
                     walked + step * *share,
                     overFloor};

        walked += step;
    }

    return ahead;
}

// Whether a jump can save more than its price. In the air a unit is no faster over the ground than on foot, so no jump
// is shorter than the line. A stretch costs more than its length: there the near move compares.
inline bool MaySave(Ahead const& ahead, Place const& start, float price)
{
    return !ahead.overFloor || ahead.yards - Flat(start, ahead.goal) > price;
}

// The bot's last question
struct Asked
{
    std::optional<Place> goal;
    std::uint32_t atMs = 0;
    std::uint32_t order = 0;  // the motion master's number of the jump that was ordered, 0 for none
    Place landing;            // of that jump
    float seconds = 0.0f;     // its walk to the take-off and its flight
};

// The same goal is asked for once: the answer that costs most is a walk that stays a walk. A jump that something
// interrupted on the way to its take-off is asked for again, and so is the next jump from the landing of the last one.
// `running` is the number of the order that moves the bot until now.
inline bool Asks(Asked const& last, Place const& goal, Place const& here, std::uint32_t running, std::uint32_t nowMs)
{
    if (!last.goal || nowMs - last.atMs > ASKED_MS || Apart(*last.goal, goal) > SAME_GOAL_YARDS)
        return true;

    return last.order && (running == last.order || Apart(last.landing, here) <= AT_LANDING_YARDS);
}
}  // namespace NearMoveRules

#endif
