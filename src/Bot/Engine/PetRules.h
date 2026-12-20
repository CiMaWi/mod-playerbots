/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PETRULES_H
#define _PLAYERBOT_PETRULES_H

#include <cstdint>
#include <span>

// The pet follows the fight (combat-foundation CF19b, design 3.7): when the bot orders its pet onto its target
// (CF.306) and which of the pet's spells autocast (CF.307). Free of core objects so tests/pet-rules-selftest.cpp proves
// them offline; the triggers and PetsAction fill the facts
namespace PetRules
{
// The pet's own state is the one truth (CF.306 (3)): a stay, a passive stance or a follow counts whoever gave it
struct OrderFacts
{
    bool botAttacksTarget = false;    // the bot's victim is its current target, alive
    bool petOnTarget = false;         // the pet's victim is that unit
    bool passive = false;             // REACT_PASSIVE
    bool stay = false;                // the command state stay
    bool returning = false;           // CharmInfo::IsReturning
    bool commandFollow = false;       // CharmInfo::IsCommandFollow: with returning, a follow on its way back
    bool channelling = false;         // the pet channels a spell: an order would cut it
    bool targetHeld = false;          // the target under a breakable control (CombatTarget::BreakableControl)
    bool dungeonOutOfCombat = false;  // grouped in a dungeon, the target out of combat
};

inline bool Orders(OrderFacts const& facts)
{
    bool const followingBack = facts.returning && facts.commandFollow;
    return facts.botAttacksTarget && !facts.petOnTarget && !facts.passive && !facts.stay && !followingBack &&
           !facts.channelling && !facts.targetHeld && !facts.dungeonOutOfCombat;
}

// One effect of a pet spell as the area test reads it (PetsAction fills it from SpellInfo)
struct EffectFacts
{
    bool damage = false;             // school, weapon, normalized or percent weapon damage
    bool area = false;               // a radius or an area target
    std::uint32_t chainTargets = 0;  // the effect's chain, its first target included
};

// An area damage (CF.307 (1)): one effect deals damage to an area or along a chain of more than one (Thunderstomp, the
// Felguard's Cleave)
inline bool IsAreaDamage(std::span<EffectFacts const> effects)
{
    for (EffectFacts const& effect : effects)
        if (effect.damage && (effect.area || effect.chainTargets > 1))
            return true;
    return false;
}

struct AutocastFacts
{
    bool disabled = false;    // in the disabled list (the bot presses it, or it harms the fight)
    bool taunt = false;       // IsTaunt
    bool ableTank = false;    // a group member able to tank (ThreatAbleTank, CF.231)
    bool areaDamage = false;  // IsAreaDamage
    bool held = false;        // the bot's fight holds a unit under a breakable control (the attackers' held bit)
};

// On, unless disabled; a taunt while an able tank fights; an area damage while the fight holds a unit
inline bool Autocast(AutocastFacts const& facts)
{
    if (facts.disabled)
        return false;
    if (facts.taunt && facts.ableTank)
        return false;
    return !(facts.areaDamage && facts.held);
}

// The rule's two inputs as one key, never 0 (0: nothing applied yet), so a trigger compares the last applied pair
inline std::uint8_t Inputs(bool ableTank, bool held)
{
    return static_cast<std::uint8_t>(1 | (ableTank ? 2 : 0) | (held ? 4 : 0));
}
}  // namespace PetRules

#endif
