/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVECROWDSTATE_H
#define _PLAYERBOT_OBJECTIVECROWDSTATE_H

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "ObjectiveTypes.h"

// How many bots of a side visit an outdoor PvP area, on their way included (outdoor-pvp-objectives WOP14). A visit
// holds a seat, which counts for as long as the visit's data lives: no end, reset or logout can leave one behind.
// Game-free; any thread. tests/objective-wish-selftest.cpp checks it.
namespace Objectives
{
namespace Detail
{
inline std::atomic<std::uint32_t>& Seats(Area area, std::uint8_t side)
{
    static std::array<std::atomic<std::uint32_t>, AREA_COUNT * SIDES> seats{};
    return seats[static_cast<std::size_t>(area) * SIDES + side];
}
}  // namespace Detail

class CrowdSeat
{
public:
    CrowdSeat() = default;
    CrowdSeat(CrowdSeat const& other) { Take(other._area, other._side); }
    CrowdSeat& operator=(CrowdSeat const& other)
    {
        Take(other._area, other._side);
        return *this;
    }
    ~CrowdSeat() { Leave(); }

    // Free to repeat
    void Take(Area area, std::uint8_t side)
    {
        if (area == _area && side == _side)
            return;
        Leave();
        if (area >= Area::Count || side >= SIDES)
            return;
        _area = area;
        _side = side;
        Detail::Seats(area, side).fetch_add(1, std::memory_order_relaxed);
    }

private:
    void Leave()
    {
        if (_area < Area::Count)
            Detail::Seats(_area, _side).fetch_sub(1, std::memory_order_relaxed);
        _area = Area::Count;
        _side = SIDE_NEUTRAL;
    }

    Area _area{Area::Count};
    std::uint8_t _side{SIDE_NEUTRAL};
};
}  // namespace Objectives

#endif
