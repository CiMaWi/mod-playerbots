/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_THREATRULES_H
#define _PLAYERBOT_THREATRULES_H

#include <algorithm>
#include <cstdint>
#include <limits>

// The bot's threat on a target as a percentage of the top living tank's (ThreatValue).
// Player-free for the selftest (tests/threat-rules-selftest.cpp)
namespace ThreatRules
{
// What the callers read as "above the tank" (ThreatMultiplier vetoes from 50 for area actions, 80 otherwise)
constexpr std::uint8_t ABOVE_TANK = 100;

// tankThreat is the highest among living tanks; without one it is below 0
inline std::uint8_t Percent(float botThreat, float tankThreat, bool hasTank, bool targetInCombat, bool fleeing)
{
    if (!hasTank && tankThreat <= 0.0f)
        return 0;

    if (hasTank && fleeing)
        return 0;

    // A tank without threat leaves nothing to divide by: any threat of the bot is above it
    if (tankThreat <= 0.0f)
        return botThreat > 0.0f || targetInCombat ? ABOVE_TANK : 0;

    float const highest = std::numeric_limits<std::uint8_t>::max();
    return static_cast<std::uint8_t>(std::min(botThreat * 100.0f / tankThreat, highest));
}
}  // namespace ThreatRules

#endif
