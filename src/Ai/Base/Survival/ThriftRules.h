/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_THRIFTRULES_H
#define PLAYERBOTS_THRIFTRULES_H

#include <cstdint>

// What a healer leaves out in an arena because it costs much mana and heals little (class matchups VM24, VM25; the
// hub's research/pvp-refinement/defensive-play). Between two sides with a healer each the one that runs dry loses, so
// the tables' rows with the trigger "mana to spare" rest there. Before the gates open a cast costs nothing, and in a
// battleground, in the open world and against creatures nothing changes. Pure: Thrift.h reads the game
namespace ThriftRules
{
struct Facts
{
    bool healer = false;
    bool arena = false;
    bool gatesOpen = false;     // the match runs
    std::uint32_t perSide = 0;  // the arena's size
};

constexpr bool Spares(Facts const& facts) { return facts.healer && facts.arena && facts.gatesOpen; }

// Lifebloom kept rolling on a friend nobody hurts was most of a druid's mana. In 5v5 the fight ends before the mana
// does and the heal held back is missed (measured: the druid alone lost there), so only in 2v2
constexpr float ROLL_BELOW_PERCENT = 85.0f;

constexpr bool Rolls(Facts const& facts, float healthPercent)
{
    return !Spares(facts) || facts.perSide != 2 || healthPercent <= ROLL_BELOW_PERCENT;
}
}  // namespace ThriftRules

#endif
