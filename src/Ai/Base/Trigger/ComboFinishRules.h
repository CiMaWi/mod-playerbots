/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMBOFINISHRULES_H
#define PLAYERBOTS_COMBOFINISHRULES_H

#include <algorithm>
#include <cstdint>
#include <limits>

// When a combo-point class (the rogue, the cat) spends the points it holds below its full count (class-combat KC.201,
// moved to the base by KC.216): combo points live on the target and die with it, so the points held are spent once the
// target would die before the next point can be built. Pure, no game types: the trigger `target dies before next point`
// (ComboFinishTrigger.h, each class passing its builders) reads the facts, the rogue-finish selftest proves the rule
namespace ComboFinishRules
{
struct Facts
{
    float targetHealth = 0.0f;     // the target's current health
    float groupDps = 0.0f;         // the group's estimated damage per second ("estimated group dps")
    float energy = 0.0f;           // the bot's energy now
    float builderCost = 0.0f;      // the energy of the class's builder (read from the spell)
    float energyPerSecond = 0.0f;  // the core's income: 10 plus the regen modifiers, times the energy rate
    float gcdS = 1.0f;             // one global cooldown: the builder's own swing
    uint32_t comboPoints = 0;      // the points held on the target
};

// Seconds until the next point can be built: the energy short of the builder's cost at the income, plus one global
// cooldown. No income while energy is short: no next point at all
inline float NextPointS(Facts const& f)
{
    float const shortfall = std::max(0.0f, f.builderCost - f.energy);
    if (shortfall <= 0.0f)
        return f.gcdS;
    if (f.energyPerSecond <= 0.0f)
        return std::numeric_limits<float>::infinity();
    return shortfall / f.energyPerSecond + f.gcdS;
}

// The target dies before the next point: its health over the group's damage per second is at most the time to the
// next point. Any point held counts (spent from one); no estimate of the group's damage, no claim
inline bool DiesBeforeNextPoint(Facts const& f)
{
    if (f.comboPoints == 0 || f.groupDps <= 0.0f || f.targetHealth <= 0.0f)
        return false;
    return f.targetHealth / f.groupDps <= NextPointS(f);
}
}  // namespace ComboFinishRules

#endif
