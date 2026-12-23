/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MEMBERROWRULES_H
#define PLAYERBOTS_MEMBERROWRULES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "SpecTable.h"

// Class combat KC5a-7: the named member (KC.22) and the save scope (KC.24). A Renewal row of subject Tank acts on the
// `main tank` value's unit and counts the bot's own effect there when the core lets the spell from two casters sit on
// one unit, else anyone's. A Party row whose effect the core keeps on one unit per caster is due only while the bot's
// own effect is on no unit. A Heal row of scope Protect is due by the protect pick. Pure: `SpecRowTrigger.cpp` reads
// the spell's facts once per rank and asks these; the selftest `spec-member` decides them from plain facts
namespace MemberRowRules
{
#ifdef SPEC_MEMBER_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    StackDropped,         // a Tank row never counts its own (a second paladin never beacons)
    SingleTargetDecides,  // IsSingleTarget in the stack answer's place (two paladins recast sacred shield in turn)
    ClauseDropped,        // the single-target clause dropped (vigilance hops from member to member)
    ScopeFromHeal         // the save scope read from the heal pick (a tank gets hand of protection)
};

inline Mutant mutant = Mutant::None;
#endif

// The periodic aura types whose effects from two casters the core lets stack on one unit (Aura::CanStackWith), values
// as the core has them (checked in SpecRowTrigger.cpp)
enum class PeriodicAura : uint32_t
{
    PeriodicDamage = 3,
    PeriodicHeal = 8,
    ObsModHealth = 20,
    ObsModPower = 21,
    PeriodicTriggerSpell = 23,
    PeriodicEnergize = 24,
    PeriodicLeech = 53,
    PowerBurn = 162,
    PeriodicManaLeech = 64,
    PeriodicDummy = 226,
    PeriodicTriggerSpellWithValue = 227
};

inline constexpr std::array<PeriodicAura, 11> PERIODIC_AURAS{PeriodicAura::PeriodicDamage,
                                                             PeriodicAura::PeriodicHeal,
                                                             PeriodicAura::ObsModHealth,
                                                             PeriodicAura::ObsModPower,
                                                             PeriodicAura::PeriodicTriggerSpell,
                                                             PeriodicAura::PeriodicEnergize,
                                                             PeriodicAura::PeriodicLeech,
                                                             PeriodicAura::PowerBurn,
                                                             PeriodicAura::PeriodicManaLeech,
                                                             PeriodicAura::PeriodicDummy,
                                                             PeriodicAura::PeriodicTriggerSpellWithValue};

// One effect of the spell: its aura type (0 none) and whether it aims at an area
struct Effect
{
    uint32_t auraType = 0;
    bool area = false;
};

// A row effect's spell as the stack answer reads it, once per rank
struct StackFacts
{
    bool channeled = false;
    bool dotStacking = false;     // SPELL_ATTR3_DOT_STACKING_RULE
    bool paladinAura = false;     // SPELL_SPECIFIC_AURA
    bool perTarget = false;       // a specific the core keeps one per target (the elemental shields)
    bool exclusiveGroup = false;  // in a spell_group of rule exclusive or exclusive-highest
    bool singleTarget = false;    // SpellInfo::IsSingleTarget: on one unit per caster
    std::array<Effect, 3> effects{};
};

// A periodic effect of the core's list that aims at no area
inline bool StackingPeriodic(Effect const& effect)
{
    if (effect.area)
        return false;
    for (PeriodicAura const aura : PERIODIC_AURAS)
        if (effect.auraType == static_cast<uint32_t>(aura))
            return true;
    return false;
}

// KC.22: the core lets the spell from two casters sit on one unit: the different-caster branch of Aura::CanStackWith
// for one spell (channeled, the dot-stacking attribute, a periodic effect not aimed at an area, a paladin aura), unless
// a check before that branch refuses the spell with itself (a per-target specific; an exclusive or exclusive-highest
// spell_group, where the core makes no same-spell exception)
inline bool StacksFromTwoCasters(StackFacts const& facts)
{
    if (facts.perTarget || facts.exclusiveGroup)
        return false;
    if (facts.channeled || facts.dotStacking || facts.paladinAura)
        return true;
    for (Effect const& effect : facts.effects)
        if (StackingPeriodic(effect))
            return true;
    return false;
}

// Whose effect a Renewal row counts: a Tank row the bot's own when the spell stacks from two casters, else anyone's;
// the other subjects as spec::CountsOwnOnly
inline bool CountsOwn(spec::Subject subject, StackFacts const& facts)
{
    if (subject != spec::Subject::Tank)
        return spec::CountsOwnOnly(subject);
#ifdef SPEC_MEMBER_MUTANTS
    if (mutant == Mutant::StackDropped)
        return false;
    if (mutant == Mutant::SingleTargetDecides)
        return facts.singleTarget;
#endif
    return StacksFromTwoCasters(facts);
}

// The single-target clause: a Party row whose effect the core keeps on one unit per caster may be due only while the
// bot's own effect is on no unit (the bot's single-cast auras), so it is cast once and not moved member to member
inline bool SingleCastFree(spec::Subject subject, bool singleTarget, bool ownOnAnyUnit)
{
#ifdef SPEC_MEMBER_MUTANTS
    if (mutant == Mutant::ClauseDropped)
        return true;
#endif
    return subject != spec::Subject::Party || !singleTarget || !ownOnAnyUnit;
}

// KC.24: the protect pick (PartyMemberToProtect, outside the Protect tactic): a grouped member under 30 % with
// attackers, no tank and no flag carrier; the lowest such member is the unit
inline constexpr float PROTECT_HEALTH_PCT = 30.0f;

struct Member
{
    float healthPct = 100.0f;
    bool attacked = false;
    bool tank = false;
    bool flagCarrier = false;
};

inline bool Protectable(Member const& member)
{
    return !member.flagCarrier && !member.tank && member.attacked && member.healthPct < PROTECT_HEALTH_PCT;
}

// The trigger a Heal row of scope Protect is due by: `protect party member`, due while `party member to protect` names
// a unit, the value the row's action casts on. tierRule: the trigger of the One scope at the row's tier
inline std::string_view ProtectRule([[maybe_unused]] std::string_view tierRule)
{
#ifdef SPEC_MEMBER_MUTANTS
    if (mutant == Mutant::ScopeFromHeal)
        return tierRule;
#endif
    return "protect party member";
}
}  // namespace MemberRowRules

#endif
