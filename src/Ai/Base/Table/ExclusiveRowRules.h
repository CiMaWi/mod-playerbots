/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_EXCLUSIVEROWRULES_H
#define PLAYERBOTS_EXCLUSIVEROWRULES_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

#include "SpecTable.h"

// Class combat KC5a-6 (KC.21): exclusive effects from the core's data. Every Renewal row without Instead reads, once at
// `Resolve`, its effect's specific and spell_group siblings. (a) Family: the rows of one table on one unit whose
// effects share a specific the core keeps one per caster or one per target; only the first eligible row in table order
// can be due, and casting it replaces the family's old effect. (b) Siblings: a row whose effect is missing is not due
// while its unit carries an effect that excludes it. Pure: `SpecRowTrigger.cpp` reads the core's spell data and the
// unit's auras into these facts; the selftest `spec-exclusive` decides them
namespace ExclusiveRowRules
{
#ifdef SPEC_EXCLUSIVE_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    OwnFamilyBlocks,         // (b) counts the bot's own effect of the table's rows as a blocker (seals never switch)
    NoOtherSourceSkip,       // (a) keeps a row whose effect another source provides as the family's choice
    HighestWithoutStrength,  // (b) any same-effect or highest sibling blocks, however weak
    TargetMineApart          // Target and TargetMine as two units (two curse families on one target)
};

inline Mutant mutant = Mutant::None;
#endif

// The core's spell_group stack rules, in its order (SpellMgr.h SpellGroupStackRule)
enum class StackRule : uint8_t
{
    Default,
    Exclusive,
    ExclusiveFromSameCaster,
    ExclusiveSameEffect,
    ExclusiveHighest
};

// For whom the core keeps one effect of a specific: per caster (seals, auras, stings, curses, aspects, corruption) or
// per target (armors, shields, presences); SpellInfo::IsAuraExclusiveBySpecific(PerCaster)With
enum class Scope : uint8_t
{
    None,
    PerCaster,
    PerTarget
};

// A row effect's spell, read once at Resolve: its first rank (0: the core keeps no spell of the name exclusive), its
// specific (SpellSpecificType, 0 normal) and that specific's scope
struct SpellFacts
{
    uint32_t firstRank = 0;
    uint32_t specific = 0;
    Scope scope = Scope::None;
};

// A spell the effect shares a spell_group with (its first rank) and that group's rule
struct Sibling
{
    uint32_t firstRank = 0;
    StackRule rule = StackRule::Default;
};

// One aura on the row's unit
struct Present
{
    uint32_t firstRank = 0;
    uint32_t specific = 0;
    bool fromBot = false;  // the bot cast it
};

// An aura effect's type and amount: the row's at its stack target, the unit's as the core applies it (0 while disabled)
struct Amount
{
    uint32_t auraType = 0;
    int32_t amount = 0;
};

using Amounts = std::array<Amount, 3>;

// The unit whose effects a row's rule reads. Target and TargetMine name the bot's target, one unit; Tank the `main
// tank` value's (KC.22); Party picks its member elsewhere and has no family or siblings here
enum class Unit : uint8_t
{
    None,
    Self,
    Target,
    TargetMine,  // only the selftest's mutant gives it
    Pet,
    Attacker,
    Tank
};

inline Unit UnitOf(spec::Subject subject)
{
    switch (subject)
    {
        case spec::Subject::Self:
            return Unit::Self;
        case spec::Subject::Target:
            return Unit::Target;
        case spec::Subject::TargetMine:
#ifdef SPEC_EXCLUSIVE_MUTANTS
            if (mutant == Mutant::TargetMineApart)
                return Unit::TargetMine;
#endif
            return Unit::Target;
        case spec::Subject::Pet:
            return Unit::Pet;
        case spec::Subject::Attacker:
            return Unit::Attacker;
        case spec::Subject::Tank:
            return Unit::Tank;
        default:
            return Unit::None;
    }
}

// The rule reads a row: a Renewal row without Instead on a unit read here
inline bool Applies(spec::Row const& row)
{
    return row.kind == spec::Kind::Renewal && row.instead.empty() && UnitOf(row.subject) != Unit::None;
}

// Two rows act on one unit; an Attacker row's unit is its own action's pick and shares no family
inline bool SameUnit(spec::Subject a, spec::Subject b)
{
    Unit const unit = UnitOf(a);
    return unit != Unit::None && unit != Unit::Attacker && unit == UnitOf(b);
}

// (a) Two rows of one table are one family: both read here, one unit, effects of one specific with a scope (a row is a
// member of its own family when its effect has one)
inline bool SameFamily(spec::Row const& a, SpellFacts const& fa, spec::Row const& b, SpellFacts const& fb)
{
    return Applies(a) && Applies(b) && SameUnit(a.subject, b.subject) && fa.scope != Scope::None &&
           fa.scope == fb.scope && fa.specific == fb.specific;
}

// (a) A family member's facts in a tick
struct Member
{
    bool standing = false;         // the row stands: action, spell known, requirements, option
    bool termsHold = false;        // its `When` terms hold
    bool blocked = false;          // (b) blocks its missing effect
    bool providedByOther = false;  // another source's effect is on the unit and none of the bot's own
};

// In a family of two or more an effect another source provides passes the turn to the next member (two warlocks: the
// second casts its next curse); alone, the row's Renewal rule decides as before
inline bool PassesOn(size_t familySize, bool providedByOther)
{
#ifdef SPEC_EXCLUSIVE_MUTANTS
    if (mutant == Mutant::NoOtherSourceSkip)
        return false;
#endif
    return familySize > 1 && providedByOther;
}

inline bool Eligible(Member const& member, size_t familySize)
{
    return member.standing && member.termsHold && !member.blocked && !PassesOn(familySize, member.providedByOther);
}

// Only the family's choice can be due: no member before the row's position is eligible (the row's own standing and
// terms are its `Live` check, its own block and pass-on its rule's)
template <class EligibleAt>
bool IsChoice(size_t position, EligibleAt&& eligibleAt)
{
    for (size_t i = 0; i < position; ++i)
        if (eligibleAt(i))
            return false;
    return true;
}

// (b) What one aura on the unit does to the row's missing effect
enum class Block : uint8_t
{
    No,
    IfCovered,  // a same-effect or highest sibling: blocks when it covers the row (Covered)
    Yes
};

// The row's own chain is its Renewal rule's. The bot's own effect of a Renewal row of this table on this unit
// (`chains`) is a switch the table's order makes, never a blocker. spell_group: exclusive blocks, exclusive from the
// same caster blocks the bot's own, same effect and highest block when they cover the row (the core keeps the highest
// per effect, Unit.cpp:4377-4390, :6065-6085). Specific: the bot's own of a per-caster one (scorpid sting, seed of
// corruption), another's of a per-target one
inline Block BlockedBy(SpellFacts const& row, Sibling const* siblings, size_t siblingCount, uint32_t const* chains,
                       size_t chainCount, Present const& aura)
{
    if (!aura.firstRank || aura.firstRank == row.firstRank)
        return Block::No;
    bool switches = false;
    for (size_t i = 0; aura.fromBot && i < chainCount && !switches; ++i)
        switches = chains[i] == aura.firstRank;
#ifdef SPEC_EXCLUSIVE_MUTANTS
    if (mutant == Mutant::OwnFamilyBlocks)
        switches = false;
#endif
    if (switches)
        return Block::No;

    Block found = Block::No;
    for (size_t i = 0; i < siblingCount; ++i)
    {
        if (siblings[i].firstRank != aura.firstRank)
            continue;
        switch (siblings[i].rule)
        {
            case StackRule::Exclusive:
                return Block::Yes;
            case StackRule::ExclusiveFromSameCaster:
                if (aura.fromBot)
                    return Block::Yes;
                break;
            case StackRule::ExclusiveSameEffect:
            case StackRule::ExclusiveHighest:
#ifdef SPEC_EXCLUSIVE_MUTANTS
                if (mutant == Mutant::HighestWithoutStrength)
                    return Block::Yes;
#endif
                found = Block::IfCovered;
                break;
            default:
                break;
        }
    }
    if (row.specific && aura.specific == row.specific &&
        ((row.scope == Scope::PerCaster && aura.fromBot) || (row.scope == Scope::PerTarget && !aura.fromBot)))
        return Block::Yes;
    return found;
}

// A same-effect or highest sibling covers the row when every aura effect of the row that carries an amount has one of
// the same aura type at least as strong on the sibling: a part the sibling lacks keeps the row due (Frost Fever's
// damage beside a stronger slow, Curse of the Elements' resistance part beside Earth and Moon); a row without an amount
// is never covered
inline bool Covered(Amounts const& row, Amounts const& other)
{
    bool any = false;
    for (Amount const& own : row)
    {
        if (!own.auraType || !own.amount)
            continue;
        any = true;
        bool matched = false;
        for (Amount const& theirs : other)
            matched |= theirs.auraType == own.auraType && std::abs(theirs.amount) >= std::abs(own.amount);
        if (!matched)
            return false;
    }
    return any;
}
}  // namespace ExclusiveRowRules

#endif
