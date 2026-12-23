/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CHARGESTANCERULES_H
#define PLAYERBOTS_CHARGESTANCERULES_H

#include <cstdint>

// Class combat KC19d-1 (KC.247): Charge needs Battle Stance and no fight, and Fury and Protection rest in another
// stance. A warrior at rest takes Battle Stance for it and its spec's stance once Charge is over. Pure:
// `WarriorTriggers.cpp` reads the facts, the selftest `spec-warrior` decides them
namespace warrior::ChargeStanceRules
{
#ifdef CHARGE_STANCE_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    AnyRage,   // the stance is taken with rage in hand, which the two swaps would shed
    NeverOver  // the fight does not end the wait: a warrior attacked at rest stays in Battle Stance
};

inline Mutant mutant = Mutant::None;
#endif

// The rage every stance change keeps (Stance Mastery), in points
constexpr uint32_t KEPT_RAGE = 10;

struct Facts
{
    bool knowsCharge = false;
    bool warbringer = false;  // Charge works in every stance and in a fight
    bool cooling = false;
    bool inCombat = false;  // the core's combat, which bars Charge
};

// The spec's stance is due: Charge has no use for Battle Stance (any more)
inline bool ChargeOver(Facts const& facts)
{
    bool inCombat = facts.inCombat;
#ifdef CHARGE_STANCE_MUTANTS
    if (mutant == Mutant::NeverOver)
        inCombat = false;
#endif
    return inCombat || facts.cooling || !facts.knowsCharge || facts.warbringer;
}

// Battle Stance is due at rest. A cooling Charge is ready again before most fights, so it does not count here. With
// more rage than a swap keeps, the swap and the one back would shed it twice for Charge's 15
inline bool StanceDue(Facts const& facts, bool battleStance, bool mounted, uint32_t rage)
{
    if (facts.inCombat || mounted || battleStance || !facts.knowsCharge || facts.warbringer)
        return false;
#ifdef CHARGE_STANCE_MUTANTS
    if (mutant == Mutant::AnyRage)
        return true;
#endif
    return rage <= KEPT_RAGE;
}
}  // namespace warrior::ChargeStanceRules

#endif
