/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RESHIFTRULES_H
#define PLAYERBOTS_RESHIFTRULES_H

#include <cstdint>

// When a druid takes its form again to shed a root or snare (class matchups VM28). The shift empties the energy or
// rage, so the table's "below 40" holds again a global cooldown later, and an enemy in reach renews the snare with its
// next hit: without these two conditions the druid shifts until it dies. Pure: CastReshiftAction reads the facts
namespace ReshiftRules
{
constexpr uint32_t PAUSE_MS = 6000;  // after a shift: a hold that is back by then would come back again

struct Facts
{
    bool melee = false;          // a cat or a bear
    bool targetInReach = false;  // its target is within melee reach
    bool fleeing = false;        // it runs for its life or with the flag: the way counts
    bool shifted = false;        // it has taken its form again before
    uint32_t sinceMs = 0;        // how long ago
};

constexpr bool Worth(Facts const& facts)
{
    if (facts.shifted && facts.sinceMs < PAUSE_MS)
        return false;
    return !facts.melee || !facts.targetInReach || facts.fleeing;
}
}  // namespace ReshiftRules

#endif
