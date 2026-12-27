/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLIGHTWAYRULES_H
#define _PLAYERBOT_FLIGHTWAYRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "SteeringRanks.h"
#include "SteeringRules.h"

// A flight's way out of a bay (world PvP WP63; found by FleeWay.h): the points on the mesh which the layer walks to one
// after the other, at its own steps and not at the AI's checks. Player-free for the selftest
namespace Steering
{
constexpr std::size_t FLIGHT_WAY_POINTS = 24;
// Nearer than this a point is reached
constexpr float FLIGHT_POINT_YARDS = 1.0f;
// The way is cut short to a point this many ahead
constexpr std::size_t FLIGHT_POINTS_AHEAD = 3;
// A bot that came no nearer to its point for so long lost its way
constexpr std::uint32_t FLIGHT_LOST_MS = 800;

struct FlightWay
{
    std::array<SteeringRules::Point, FLIGHT_WAY_POINTS> points{};
    std::size_t count = 0;
    std::size_t next = 0;
    float left = 0.0f;                      // the least yards to the next point so far
    std::uint32_t gainMs = 0;               // and since when
    float heading = 0.0f;                   // the last leg's: a bot at the way's end runs on until the AI looked anew
    bool open = false;                      // it leads out; false: it ends where the ground ends
    std::size_t stood = FLIGHT_WAY_POINTS;  // the point the bot has stood on, none at first
    bool stepped = false;                   // and whether it has stepped off it again

    bool Runs() const { return next < count; }
};

// Takes the points passed off the way: those reached whose next leg the ground passes or which the bot reaches for the
// second time, and those before one the ground leads straight to. False when none is left, or when the bot got no
// nearer to the next one for a while (it was thrown off its way). `ground(angle, yards)`: the layer's test from the
// bot's place
template <typename Ground>
bool FollowWay(FlightWay& way, SteeringRules::Point at, std::uint32_t nowMs, Ground const& ground)
{
    auto const yardsTo = [&](std::size_t i) { return SteeringRules::Length(SteeringRules::Sub(way.points[i], at)); };
    auto const leadsTo = [&](std::size_t i)
    {
        SteeringRules::Point const to = SteeringRules::Sub(way.points[i], at);
        float const yards = SteeringRules::Length(to);
        return SteeringRules::Passes(ground(std::atan2(to.y, to.x), yards),
                                     yards - SteeringRules::RANK_TOLERANCE_YARDS);
    };
    std::size_t const before = way.next;
    // A point reached short of its corner is kept until the leg after it is free; the last one is passed. Where no step
    // lands with that leg free the bot would run to and fro about the point: the second time on it, it is passed too
    while (way.Runs() && yardsTo(way.next) < FLIGHT_POINT_YARDS &&
           (way.next + 1 == way.count || (way.stood == way.next && way.stepped) || leadsTo(way.next + 1)))
        ++way.next;
    for (std::size_t i = std::min(way.next + FLIGHT_POINTS_AHEAD, way.count); i-- > way.next + 1;)
    {
        if (!leadsTo(i))
            continue;
        way.next = i;
        break;
    }
    if (!way.Runs())
        return false;
    if (yardsTo(way.next) < FLIGHT_POINT_YARDS)
    {
        way.stood = way.next;
        way.stepped = false;
    }
    else if (way.stood == way.next)
        way.stepped = true;
    SteeringRules::Point const leg = SteeringRules::Sub(way.points[way.next], at);
    way.heading = std::atan2(leg.y, leg.x);
    float const left = SteeringRules::Length(leg);
    if (way.next != before || !way.gainMs || left < way.left - FLIGHT_POINT_YARDS)
    {
        way.left = left;
        way.gainMs = nowMs;
    }
    else if (nowMs - way.gainMs >= FLIGHT_LOST_MS)
        way.next = way.count;
    return way.Runs();
}

// The place the flight's filter points away from lies this far behind the bot on a leg of its way
constexpr float FLIGHT_BEHIND_YARDS = 10.0f;
// And a point on ahead, past the way's end, this far
constexpr float FLIGHT_ON_YARDS = 100.0f;

// Where the bot runs now: the way's next point, or on past its end
inline SteeringRules::Point LegEnd(FlightWay const& way, SteeringRules::Point at)
{
    if (way.Runs())
        return way.points[way.next];
    SteeringRules::Point const ahead{std::cos(way.heading), std::sin(way.heading)};
    return SteeringRules::Add(at, SteeringRules::Scale(ahead, FLIGHT_ON_YARDS));
}

// The flight's entries while its way runs: the bot runs straight to the way's next point, whoever comes nearer
// meanwhile, and only headings towards it are taken
inline void StateLeg(SteeringRules::Entry* entries, std::size_t count, SteeringRules::Point at, SteeringRules::Point to)
{
    using SteeringRules::Entry;
    using SteeringRules::Kind;
    SteeringRules::Point const leg = SteeringRules::Sub(to, at);
    float const yards = std::max(SteeringRules::Length(leg), 0.01f);
    SteeringRules::Point const behind = SteeringRules::Sub(at, SteeringRules::Scale(leg, FLIGHT_BEHIND_YARDS / yards));
    for (std::size_t i = 0; i < count; ++i)
    {
        Entry& entry = entries[i];
        if (entry.source != SourceValue(Source::PvpFlight))
            continue;
        if (entry.kind == Kind::AwayFrom)
        {
            entry.anchor = SteeringRules::Anchor::Point;
            entry.x = behind.x;
            entry.y = behind.y;
        }
        else if (entry.kind == Kind::Within)
        {
            entry.x = to.x;
            entry.y = to.y;
            entry.range = 0.0f;
            entry.close = true;
        }
    }
}
}  // namespace Steering

#endif
