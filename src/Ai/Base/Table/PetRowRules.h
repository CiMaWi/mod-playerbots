/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PETROWRULES_H
#define PLAYERBOTS_PETROWRULES_H

#include <cstdint>

#include "SpecTable.h"

// Class combat KC5a-4 (KC.19): when a Pet row (its use Summon or Order), a Heal row of scope Pet or a Renewal row of
// subject Pet is due. Pure: the triggers (`SpecRowTrigger.cpp`) read the facts, the selftest `spec-pet` decides them
// from plain structs
namespace PetRowRules
{
#ifdef SPEC_PET_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    OrderForgets,  // Order keeps no pet guid: due on every tick with a pet
    SummonMounted  // Summon ignores the mount
};

inline Mutant mutant = Mutant::None;
#endif

constexpr uint32_t SUMMON_CHECK_MS = 5000;  // the old `no pet` trigger's interval

// Summon: due while the bot has no pet, minion, guardian or charm and is not mounted
struct SummonFacts
{
    bool anyPet = false;  // a pet, a minion, a guardian or a charm
    bool mounted = false;
};

inline bool SummonDue(SummonFacts const& facts)
{
#ifdef SPEC_PET_MUTANTS
    if (mutant == Mutant::SummonMounted)
        return !facts.anyPet;
#endif
    return !facts.anyPet && !facts.mounted;
}

// Order: due once per new pet per row. The row's memory holds the pet guid it saw last (0: none), so a pet that goes
// and comes back is new again, as the old `new pet` trigger had it
struct OrderMemory
{
    uint64_t seen = 0;
};

inline bool OrderDue(OrderMemory& memory, uint64_t petGuid)
{
#ifdef SPEC_PET_MUTANTS
    if (mutant == Mutant::OrderForgets)
        return petGuid != 0;
#endif
    bool const fresh = petGuid != 0 && petGuid != memory.seen;
    memory.seen = petGuid;
    return fresh;
}

// Heal of scope Pet: due while the pet lives, the bot is not mounted and the pet's health is below the row's tier line
struct HealFacts
{
    bool petAlive = false;
    bool mounted = false;
    float healthPct = 100.0f;  // the pet's
    float linePct = 0.0f;      // the row's tier line, percent (the config's, as the health triggers read it)
};

constexpr bool HealDue(HealFacts const& facts)
{
    return facts.petAlive && !facts.mounted && facts.healthPct < facts.linePct;
}

// Renewal of subject Pet: the Renewal rule on the bot's pet, never without one
constexpr bool RenewalDue(bool petOut, spec::EffectState const& effect, uint32_t stackTarget, uint32_t leadMs)
{
    return petOut && spec::RenewalDue(effect, stackTarget, leadMs);
}
}  // namespace PetRowRules

#endif
