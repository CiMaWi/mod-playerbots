/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTCOVERRULES_H
#define _PLAYERBOT_FIGHTCOVERRULES_H

// What FightStandRules.h reads of the place search, as positioning INTERFACE.md §1.4 writes it. VP12 builds the real
// header in src/Ai/Steering; an include from there finds that one first, and this stub goes when both are merged

#include <array>
#include <cstddef>
#include <cstdint>

#include "SteeringRules.h"

namespace FightCoverRules
{
using SteeringRules::Point;

constexpr std::size_t WAY_CORNERS = 4;
constexpr float EXIT_FAR_YARDS = 14.0f;
constexpr float LEFT_YARDS = 2.0f;
constexpr float CELL_YARDS = 1.0f;

struct Place
{
    bool found = false;
    Point at;
    float z = 0.0f;
    float walk = 0.0f;  // yards from the bot to it
    float edge = 0.0f;  // yards until the way is out of that sight for good
    std::array<Point, WAY_CORNERS> corners{};
    std::uint8_t cornerCount = 0;
};

struct Stand
{
    Place place;
    float exitYards = EXIT_FAR_YARDS;
    bool healerSees = true;
    float cost = 0.0f;
};
}  // namespace FightCoverRules

#endif
