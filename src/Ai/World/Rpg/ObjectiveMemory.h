/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_OBJECTIVEMEMORY_H
#define _PLAYERBOT_OBJECTIVEMEMORY_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "ObjectiveStateRules.h"
#include "ObjectiveTable.h"
#include "ObjectiveTokenRules.h"

// What one bot remembers of the outdoor PvP areas (outdoor-pvp-objectives WOP11, plan section 3.1): the state it saw
// when it was last in the zone, and when its last visits ended. Plain data, on the bot's own map thread; a reset keeps
// it, a restart does not. Times are getMSTime() values, 0: never.
namespace Objectives
{
struct AreaMemory
{
    std::optional<AreaState> seen;
    std::uint32_t seenMs{0};
    std::uint32_t leftMs{0};    // its last visit's end
    std::uint32_t failedMs{0};  // its last visit's end that gave nothing
    std::uint32_t askedMs{0};   // it last asked for a party for it
};
struct Memory
{
    std::array<AreaMemory, AREA_COUNT> areas{};
    std::uint32_t results{0};  // points it helped to take and loads it delivered: its visits' progress
    std::vector<TokenWant> wants;  // ObjectiveTokens: the pieces honor and tokens would buy it
    std::uint32_t wantsMs{0};      // when it last looked
    std::uint32_t wantsMap{0};     // and on which map: their vendors stand there

    AreaMemory& Of(Area area) { return areas[static_cast<std::size_t>(area)]; }
    AreaMemory const& Of(Area area) const { return areas[static_cast<std::size_t>(area)]; }
};
}  // namespace Objectives

#endif
