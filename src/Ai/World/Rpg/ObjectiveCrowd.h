/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVECROWD_H
#define _PLAYERBOT_OBJECTIVECROWD_H

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "ObjectiveCrowdState.h"
#include "ObjectiveTable.h"

// How crowded an outdoor PvP area is for a side (outdoor-pvp-objectives WOP14), from the seats its visitors hold
// (ObjectiveCrowdState.h). Game-free; any thread. tests/objective-wish-selftest.cpp checks it.
namespace Objectives
{
// The side's bots beyond the company the area's places welcome. `own`: the asking bot is one of them
inline std::uint32_t Crowding(AreaRow const& row, std::uint8_t side, bool own)
{
    if (side >= SIDES)
        return 0;
    std::uint32_t const seats = Detail::Seats(row.area, side).load(std::memory_order_relaxed);
    std::uint32_t const others = seats - (own && seats ? 1u : 0u);
    std::uint32_t const welcome = row.company * static_cast<std::uint32_t>(std::max<std::size_t>(row.points.size(), 1));
    return others > welcome ? others - welcome : 0;
}
}  // namespace Objectives

#endif
