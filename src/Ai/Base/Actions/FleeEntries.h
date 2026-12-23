/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLEEENTRIES_H
#define _PLAYERBOT_FLEEENTRIES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>

#include "SteeringRanks.h"
#include "SteeringRules.h"

// What the flight from enemy players (FleeAttackersAction) states to the steering layer, which takes the steps
// (world PvP WP63; awareness-2's INTERFACE.md §5). Player-free for the selftest (tests/flee-entries-selftest.cpp)
namespace FleeRules
{
// An attacker, where the bot sees him now
struct Foe
{
    std::uint64_t id = 0;
    SteeringRules::Point at;
};

// The layer's step had nowhere to go: blocked all round, or no ground of its own under the bot (a lift's or a ship's
// deck). The bot fights back where it stands, and Judge's clock runs however far off the attackers are: on a deck the
// ones who shoot hold their distance, and only the bound ended such a flight
constexpr bool NowhereToGo(SteeringRules::State state)
{
    return state == SteeringRules::State::NoWay || state == SteeringRules::State::NoGround;
}

// An enemy player who is not in the fight, whom the bot keeps out of the reach of
struct Threat
{
    std::uint64_t id = 0;
    float reachYards = 0.0f;
};

// The nearest of each count: the layer's list has room for LIST_MAX entries of all its sources
constexpr std::size_t FOES_MAX = 8;
constexpr std::size_t THREATS_MAX = 8;
constexpr std::size_t FLEE_ENTRIES_MAX = FOES_MAX + THREATS_MAX + 1;
static_assert(FLEE_ENTRIES_MAX <= SteeringRules::LIST_MAX);
// The trail's point lies this far off, beyond what the bot runs until the entries lapse
constexpr float TRAIL_YARDS = 100.0f;
constexpr float TRAIL_NEAR_YARDS = 3.0f;
// Attackers all round leave a sum of directions this short: no way is the way out
constexpr float NO_WAY_OUT = 0.1f;

// The way straight out, by the sum the layer's filter takes: every attacker weighs the same, however far. Attackers all
// round, or one on the very spot of the bot: away from where it faces
inline float AwayAngle(SteeringRules::Point bot, float facing, Foe const* foes, std::size_t count)
{
    SteeringRules::Point sum;
    for (std::size_t i = 0; i < count; ++i)
    {
        SteeringRules::Point const from = SteeringRules::Sub(bot, foes[i].at);
        float const yards = SteeringRules::Length(from);
        if (yards >= SteeringRules::HOME_NEAR_YARDS)
            sum = SteeringRules::Add(sum, SteeringRules::Scale(from, 1.0f / yards));
    }
    return SteeringRules::Length(sum) > NO_WAY_OUT ? std::atan2(sum.y, sum.x) : facing + std::numbers::pi_v<float>;
}

// The look round: this far, in these steps to both sides of the way straight out, up to a right angle. The layer tests
// the ground of its next stretch only (3.5 yd), which leads into every bay of a cliff or a building
constexpr float LOOK_YARDS = 40.0f;
constexpr int LOOK_SIDES = 4;
constexpr float LOOK_STEP = std::numbers::pi_v<float> / 2.0f / LOOK_SIDES;
// A line ends at an edge; the second one starts this far before it
constexpr float LOOK_BACK_YARDS = 0.5f;
// Nothing leads on over ground this short
constexpr float LOOK_LEAST_YARDS = 1.0f;
// A yard to the side is worth this much of one straight out: before a wall the longer way along it is the better one
constexpr float SIDE_WORTH = 0.1f;
// The way taken keeps its lead over one this much better: no turning back and forth before a wall
constexpr float KEPT_WAY = 1.15f;
// Not oftener than this, though a fight's events bring the AI's checks oftener
constexpr std::uint32_t LOOK_AGAIN_MS = 500;

struct Place
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// What the ground is worth to a flight from `from`, in yards straight out along `away`: the best straight line within a
// right angle of it, with `turns` more from its end, all together no longer than `yards`. `way`: that line's direction;
// `kept`: the one taken before. `ground(from, angle, yards)`: the layer's ground test (SteeringRules::GroundAnswer)
template <typename Ground>
float LooksOut(Place const& from, float away, float yards, int turns, std::optional<float> kept, Ground const& ground,
               float& way)
{
    float best = 0.0f;
    way = away;
    for (int i = 0; i <= 2 * LOOK_SIDES; ++i)
    {
        // Straight on first, then alternately to both sides: the smaller turn wins a tie
        float const off = static_cast<float>((i + 1) / 2 * (i % 2 ? 1 : -1)) * LOOK_STEP;
        float const angle = away + off;
        SteeringRules::GroundAnswer const line = ground(from, angle, yards);
        if (line.status != SteeringRules::Ground::Floor)
            continue;
        float out = line.reached * (std::cos(off) + SIDE_WORTH);
        if (turns > 0 && line.reached >= LOOK_LEAST_YARDS && !SteeringRules::Passes(line, yards))
        {
            Place const end{line.endX - LOOK_BACK_YARDS * std::cos(angle),
                            line.endY - LOOK_BACK_YARDS * std::sin(angle), line.endZ};
            float onward = 0.0f;
            out += LooksOut(end, away, yards - line.reached, turns - 1, std::nullopt, ground, onward);
        }
        if (kept && std::fabs(std::remainder(angle - *kept, 2.0f * std::numbers::pi_v<float>)) <= LOOK_STEP)
            out *= KEPT_WAY;
        if (out > best + 0.01f)
        {
            best = out;
            way = angle;
        }
    }
    return best;
}

// The way out: the straight line that leads farthest from the attackers, one turn at its end counted. Without any
// ground (a lift's deck) straight away
template <typename Ground>
float WayOut(Place const& from, float away, std::optional<float> kept, Ground const& ground)
{
    float way = away;
    LooksOut(from, away, LOOK_YARDS, 1, kept, ground, way);
    return way;
}

// The entries, the attackers nearest first; returns their number. In the order of their ranks:
// - away from each attacker: only steps that gain on them, and the bot never stands. Bound to the player, so a step
//   between two of the AI's checks still leads away from where he is;
// - farther than its reach from each threat: the way out leads into no second fight;
// - towards a point far along the way out (WayOut). A range to the attackers above it would choose the step that gains
//   most now, and lead into the bays the look keeps out of
inline std::size_t EntriesOf(SteeringRules::Point bot, float way, Foe const* foes, std::size_t foeCount,
                             Threat const* threats, std::size_t threatCount,
                             std::array<SteeringRules::Entry, FLEE_ENTRIES_MAX>& out)
{
    using SteeringRules::Anchor;
    using SteeringRules::Entry;
    using SteeringRules::Kind;
    foeCount = std::min(foeCount, FOES_MAX);
    threatCount = std::min(threatCount, THREATS_MAX);
    std::size_t count = 0;
    if (!foeCount)
        return count;
    auto const add = [&](Kind kind, float range, Steering::Rank rank) -> Entry&
    {
        Entry& entry = out[count++];
        entry = Entry{};
        entry.kind = kind;
        entry.range = range;
        entry.rank = Steering::RankValue(rank);
        entry.source = Steering::SourceValue(Steering::Source::PvpFlight);
        return entry;
    };
    for (std::size_t i = 0; i < foeCount; ++i)
    {
        Entry& home = add(Kind::AwayFrom, 0.0f, Steering::Rank::FlightHome);
        home.anchor = Anchor::Unit;
        home.unitId = foes[i].id;
        home.x = foes[i].at.x;
        home.y = foes[i].at.y;
    }
    for (std::size_t i = 0; i < threatCount; ++i)
    {
        Entry& reach = add(Kind::FartherThan, threats[i].reachYards, Steering::Rank::FlightReach);
        reach.anchor = Anchor::Unit;
        reach.unitId = threats[i].id;
    }
    Entry& trail = add(Kind::Within, TRAIL_NEAR_YARDS, Steering::Rank::FlightTrail);
    trail.x = bot.x + TRAIL_YARDS * std::cos(way);
    trail.y = bot.y + TRAIL_YARDS * std::sin(way);
    return count;
}
}  // namespace FleeRules

#endif
