/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVETYPES_H
#define _PLAYERBOT_OBJECTIVETYPES_H

#include <cstddef>
#include <cstdint>

// The outdoor PvP areas and sides (outdoor-pvp-objectives WOP10) by themselves, for the headers every bot's AI
// includes; what an area is made of is in ObjectiveTable.h
namespace Objectives
{
// The core's TeamId numbers
constexpr std::uint8_t SIDE_ALLIANCE = 0;
constexpr std::uint8_t SIDE_HORDE = 1;
constexpr std::uint8_t SIDE_NEUTRAL = 2;
constexpr std::size_t SIDES = 2;

enum class Area : std::uint8_t
{
    EasternPlaguelands,
    Silithus,
    HellfirePeninsula,
    TerokkarForest,
    Zangarmarsh,
    Halaa,
    VentureBay,
    Count
};
constexpr std::size_t AREA_COUNT = static_cast<std::size_t>(Area::Count);
}  // namespace Objectives

#endif
