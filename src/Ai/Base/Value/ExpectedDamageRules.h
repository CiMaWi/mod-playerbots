/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_EXPECTEDDAMAGERULES_H
#define PLAYERBOTS_EXPECTEDDAMAGERULES_H

#include <array>
#include <cstddef>

// The damage a bot is expected to deal (KC.267), free of core objects so tests/expected-damage-selftest.cpp proves it
// offline. "estimated group dps" adds the gear and the group
namespace ExpectedDamage
{
struct Knot
{
    float level;
    float perSecond;
};

// Damage a second one creature takes from a damage dealer in the gear of its level (KC.267, the class-combat stores)
constexpr std::array<Knot, 6> KNOTS = {{{1, 6}, {10, 15}, {30, 55}, {60, 300}, {70, 580}, {80, 950}}};

// Straight lines between the points; the ends' values below the first and above the last
constexpr float PerSecond(float level)
{
    if (level <= KNOTS.front().level)
        return KNOTS.front().perSecond;
    for (std::size_t i = 1; i < KNOTS.size(); ++i)
    {
        Knot const& from = KNOTS[i - 1];
        Knot const& to = KNOTS[i];
        if (level <= to.level)
            return from.perSecond + (to.perSecond - from.perSecond) * (level - from.level) / (to.level - from.level);
    }
    return KNOTS.back().perSecond;
}

// The role's share holds in a group; a bot alone deals about a damage dealer's damage in any role
constexpr float RoleShare(bool alone, bool tank, bool heal) { return alone ? 1.0f : tank ? 0.3f : heal ? 0.1f : 1.0f; }
}  // namespace ExpectedDamage

#endif
