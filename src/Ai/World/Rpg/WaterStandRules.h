/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WATERSTANDRULES_H
#define _PLAYERBOT_WATERSTANDRULES_H

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "StandRules.h"

// A header of its own: StandRules.h is included by much of the module. Pure, as that one is
namespace StandRules
{
// The stand points of a target under water (water-movement WM8a): open water round it, in place of the grid's floor.
// Three rings across the region, eight bearings, a few heights about the target's floor
inline constexpr std::array<float, 4> WATER_STAND_HEIGHTS{0.0f, 1.5f, -1.5f, 3.0f};
constexpr int WATER_STAND_RINGS = 3;
constexpr int WATER_STAND_BEARINGS = 8;
// A stand this near another bot's place or claim is left to it
constexpr float WATER_APART_YARDS = 1.0f;

// open(place): the place lies in the water boxes (a place in none is rock, air or unknown water)
template <class OpenFn>
std::vector<std::array<float, 3>> WaterPoints(Target const& target, Ring const& ring, OpenFn&& open)
{
    std::vector<std::array<float, 3>> points;
    for (int r = 0; r < WATER_STAND_RINGS; ++r)
    {
        float const across = ring.least + (ring.greatest - ring.least) * (static_cast<float>(r) + 0.5f) /
                                              static_cast<float>(WATER_STAND_RINGS);
        for (int b = 0; b < WATER_STAND_BEARINGS; ++b)
        {
            float const angle = 6.2831853f * static_cast<float>(b) / static_cast<float>(WATER_STAND_BEARINGS);
            for (float const height : WATER_STAND_HEIGHTS)
            {
                std::array<float, 3> const place{target.x + std::cos(angle) * across,
                                                 target.y + std::sin(angle) * across, FloorZ(target) + height};
                if (InRegion(target, ring, place) && open(place))
                    points.push_back(place);
            }
        }
    }
    return points;
}

// The stand judged: of the points the nearest to the bot that no other bot holds, of all of them when every one is
// held; points.size() for none
template <class Point, class PlaceFn>
std::size_t NearestStand(std::vector<Point> const& points, std::array<float, 3> const& bot,
                         std::vector<std::array<float, 3>> const& occupants, PlaceFn&& placeOf)
{
    std::size_t best = points.size();
    bool bestHeld = true;
    float bestYards = 0.0f;
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        std::array<float, 3> const place = placeOf(points[i]);
        bool held = false;
        for (std::array<float, 3> const& other : occupants)
            held = held || Distance(place[0], place[1], place[2], other[0], other[1], other[2]) < WATER_APART_YARDS;
        float const yards = Distance(bot[0], bot[1], bot[2], place[0], place[1], place[2]);
        if (best == points.size() || (bestHeld && !held) || (bestHeld == held && yards < bestYards))
        {
            best = i;
            bestHeld = held;
            bestYards = yards;
        }
    }
    return best;
}
}  // namespace StandRules

#endif
