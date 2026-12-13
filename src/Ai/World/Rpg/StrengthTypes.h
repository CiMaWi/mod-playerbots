/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STRENGTHTYPES_H
#define _PLAYERBOT_STRENGTHTYPES_H

#include <cstdint>

// The strength plan's data types that the planner's snapshot holds (StrengthRules.h has the rules on them). Std only
namespace Strength
{
struct Parts
{
    std::uint32_t level{0};
    float gearLag{0.0f};             // GearLag's mean
    std::uint32_t trainWaiting{0};   // abilities waiting at the class trainer
    std::uint32_t trainLag{0};       // levels since the oldest of them became available (the needs list's levelsBehind)
    std::uint32_t rideRankLevel{0};  // the level of the bot's next riding rank; 0 once rank and mount are bought
};
}  // namespace Strength

#endif
