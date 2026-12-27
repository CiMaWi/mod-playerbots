/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WAYROUNDTYPES_H
#define _PLAYERBOT_WAYROUNDTYPES_H

// A place of the way round, for the headers that name one; the rules are in WayRoundRules.h
namespace WayRoundRules
{
struct Spot
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    bool operator==(Spot const&) const = default;
};
}  // namespace WayRoundRules

#endif
