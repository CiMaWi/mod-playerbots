/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CASTVETORULES_H
#define PLAYERBOTS_CASTVETORULES_H

#include <cstdint>

// The veto on a long cast at a dying target (combat-foundation CF.82, I-C7): pure, so tests/cast-veto-selftest.cpp
// drives it. The combat strategy's multiplier (CastVetoMultiplier) gives it the facts
namespace CastVeto
{
// A hard cast (cast time above 0; not a channel, which deals damage from its first tick; not an area at a place, which
// hits others) at the bot's hostile current target is vetoed when its cast time exceeds the target's expected life:
// its health over the others' damage per second (the group's estimate less the bot's own, as the bot deals none
// while it casts). Others' damage of 0, a bot alone, vetoes nothing
constexpr bool Vetoes(std::uint32_t castMs, bool channel, bool areaAtPlace, std::uint64_t health, float othersDps)
{
    if (castMs == 0 || channel || areaAtPlace || othersDps <= 0.0f)
        return false;
    return static_cast<float>(castMs) > 1000.0f * static_cast<float>(health) / othersDps;
}

// The multiplier's value: a veto, never a fraction (R4)
constexpr float Value(bool vetoes) { return vetoes ? 0.0f : 1.0f; }
}  // namespace CastVeto

#endif
