/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMBOFINISHRULES_H
#define PLAYERBOTS_COMBOFINISHRULES_H

#include <algorithm>
#include <cmath>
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
    // the target's expected life (EstimatedLifeSeconds); infinite without an estimate
    float lifeS = std::numeric_limits<float>::infinity();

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

// The target dies before the next point: its expected life is at most the time to the next point. Any point held
// counts (spent from one); no estimate (an infinite life) or a dead target, no claim
inline bool DiesBeforeNextPoint(Facts const& f)
{
    if (f.comboPoints == 0 || !std::isfinite(f.lifeS) || f.lifeS <= 0.0f)
        return false;
    return f.lifeS <= NextPointS(f);
}

// Rupture ticks long: a finisher's Rupture asks for this much of a creature's life (class-combat-3 KE1b)
constexpr float RUPTURE_LIFE_SECONDS = 12.0f;
// Slice and Dice against one creature (KE.2): from this level only, and only on a creature that lives this long
constexpr uint32_t SLICE_ONE_CREATURE_LEVEL = 42;
constexpr float SLICE_LIFE_SECONDS = 9.0f;

// The points may go to a finisher's Rupture: always against a player
inline bool RuptureWorth(bool againstPlayer, float lifeS) { return againstPlayer || lifeS >= RUPTURE_LIFE_SECONDS; }

struct SliceFacts
{
    bool hasTarget = false;
    bool player = false;
    uint32_t comboPoints = 0;
    uint32_t finishPoints = 0;  // the points a finisher on a player takes
    uint32_t enemies = 0;       // the attackers
    uint32_t level = 0;
    float lifeS = std::numeric_limits<float>::infinity();
};

// Slice and Dice may take the points (KE.2): on a player below the finisher's count, against two or more enemies
// always, against one creature from level 42 and only when it lives long enough
inline bool SliceWorth(SliceFacts const& f)
{
    if (!f.hasTarget)
        return true;
    if (f.player)
        return f.comboPoints < f.finishPoints;
    return f.enemies >= 2 || (f.level >= SLICE_ONE_CREATURE_LEVEL && f.lifeS >= SLICE_LIFE_SECONDS);
}
}  // namespace ComboFinishRules

#endif
