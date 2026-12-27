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
    bool weakUntouched = false;       // a creature the pet soon kills (Weak) that no player has damaged
    bool holdPending = false;         // the bot holds a neighbour first (HoldFirstRules::State::Pending)
    bool pullWaits = false;           // the pulled target still stands near its group (PullPetRules::Waits)
};

// The core pays experience and loot only for a creature a player damaged, and a pet kills one of so few of its swings
// before the bot's first hit: the bot hits it first, and the core sends the pet with that hit
constexpr float WEAK_SWINGS = 3.0f;

inline bool Weak(float health, float swing) { return health <= WEAK_SWINGS * swing; }

inline bool Orders(OrderFacts const& facts)
{
    bool const followingBack = facts.returning && facts.commandFollow;
    return facts.botAttacksTarget && !facts.petOnTarget && !facts.passive && !facts.stay && !followingBack &&
           !facts.channelling && !facts.targetHeld && !facts.dungeonOutOfCombat && !facts.weakUntouched &&
           !facts.holdPending && !facts.pullWaits;
}

// One attack order per target: the core takes the target from a pet that finds no path to it, and an order repeated
// for that would take the bot's turns. The core itself sends an idle pet at the bot's next cast or swing. Raw GUIDs, 0
// for none; the value "pet attack order"
struct SentOrder
{
    std::uint64_t target = 0;
    std::uint64_t pet = 0;
};

// The sent order as it still counts: another target or pet, or a control on the target, makes a new order due. A pet
// called back (follow, a control's call-off) and a new fight clear it where they happen
inline SentOrder StillSent(SentOrder const& sent, std::uint64_t target, std::uint64_t pet, bool targetHeld)
{
    return sent.target == target && sent.pet == pet && !targetHeld ? sent : SentOrder{};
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
    bool costsFocus = false;  // paid in focus, not a taunt
    bool focusShort = false;  // FocusShort, asked only while the pet's taunt is on (KC.85)
};

// On, unless disabled; a taunt while an able tank fights; an area damage while the fight holds a unit; another focus
// spell while the pet's taunt needs the focus
inline bool Autocast(AutocastFacts const& facts)
{
    if (facts.disabled)
        return false;
    if (facts.taunt && facts.ableTank)
        return false;
    if (facts.costsFocus && facts.focusShort)
        return false;
    return !(facts.areaDamage && facts.held);
}

inline constexpr std::uint32_t GROWL_FOCUS = 15;   // Growl at every rank
inline constexpr std::uint32_t STRIKE_FOCUS = 25;  // Claw, Bite and Smack at every rank, which have no cooldown

// A strike now would leave the pet's next Growl unpaid (KC.85)
inline bool FocusShort(std::uint32_t focus) { return focus < GROWL_FOCUS + STRIKE_FOCUS; }

inline constexpr std::uint8_t FOCUS_INPUT = 8;

// The rule's three inputs and the pet they were applied to as one key, never 0 (0: nothing applied yet), so a trigger
// compares the last applied ones. The pet's counter is part of it: a pet that comes out in a fight has the core's
// default autocasts, whatever was applied to the one before
inline std::uint64_t Inputs(std::uint32_t petCounter, bool ableTank, bool held, bool focusShort)
{
    return (static_cast<std::uint64_t>(petCounter) << 8) | 1 | (ableTank ? 2 : 0) | (held ? 4 : 0) |
           (focusShort ? FOCUS_INPUT : 0);
}

// The focus input flips every few seconds: a change of it alone does not resend the pet bar
inline bool ResendsBar(std::uint64_t applied, std::uint64_t now) { return (applied ^ now) != FOCUS_INPUT; }
}  // namespace PetRules

#endif
