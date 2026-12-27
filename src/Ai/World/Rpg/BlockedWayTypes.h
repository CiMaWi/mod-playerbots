/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BLOCKEDWAYTYPES_H
#define _PLAYERBOT_BLOCKEDWAYTYPES_H

#include <array>
#include <cstddef>
#include <cstdint>

// The creatures that shut a walk's way, as a bot keeps them; the rules are in BlockedWayRules.h
namespace BlockedWay
{
constexpr std::size_t SPOTS_MAX = 16;

struct Spot
{
    std::uint64_t id = 0;  // the creature
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float radius = 0.0f;
    float bandYards = 0.0f;  // the circle holds within this height of z
    std::uint32_t notedMs = 0;
};

struct Notes
{
    std::array<Spot, SPOTS_MAX> spots{};
    std::size_t count = 0;
};
}  // namespace BlockedWay

#endif
