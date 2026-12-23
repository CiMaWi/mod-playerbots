/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CASTATMEROWRULES_H
#define PLAYERBOTS_CASTATMEROWRULES_H

#include <array>
#include <cstdint>

// Class combat KC5a-8: the cast-at-me atom (KC.25). `CastAtMe()` holds while the bot's current target casts a spell
// whose unit target is the bot and whose school the row's spell stops: a school-absorb or school-reflect aura stops
// the schools of its misc value (Fire Ward, Frost Ward), a reflect-spells aura every magic school (Spell Reflection).
// The cast is the caster's current generic spell while it is prepared or on its way (a missile in flight still lands
// after a ward). Pure: `SpecRowTrigger.cpp` reads the row spell's effects once per rank and the caster's spell every
// tick into these facts; the selftest `spec-cast-at-me` decides them
namespace CastAtMeRowRules
{
#ifdef SPEC_CAST_AT_ME_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    SchoolDropped,  // any school counts (fire ward against a frost cast)
    TargetDropped   // a cast at anyone counts (a ward against a heal or a bolt at another unit)
};

inline Mutant mutant = Mutant::None;
#endif

// The aura types that stop a school, values as the core has them (checked in SpecRowTrigger.cpp)
enum class StopAura : uint32_t
{
    ReflectSpells = 28,       // SPELL_AURA_REFLECT_SPELLS: every magic school
    SchoolAbsorb = 69,        // SPELL_AURA_SCHOOL_ABSORB: the schools of its misc value
    ReflectSpellsSchool = 74  // SPELL_AURA_REFLECT_SPELLS_SCHOOL: the schools of its misc value
};

// SPELL_SCHOOL_MASK_MAGIC: holy, fire, nature, frost, shadow, arcane (checked in SpecRowTrigger.cpp)
inline constexpr uint32_t MAGIC_SCHOOLS = 0x7E;

// One aura effect of the row's spell: its aura type (0: none, or no aura) and misc value
struct Effect
{
    uint32_t auraType = 0;
    int32_t miscValue = 0;
};

// The schools the row's spell stops (0: none, the atom never holds)
inline uint32_t StoppedSchools(std::array<Effect, 3> const& effects)
{
    uint32_t schools = 0;
    for (Effect const& effect : effects)
    {
        if (effect.auraType == static_cast<uint32_t>(StopAura::ReflectSpells))
            schools |= MAGIC_SCHOOLS;
        else if (effect.auraType == static_cast<uint32_t>(StopAura::SchoolAbsorb) ||
                 effect.auraType == static_cast<uint32_t>(StopAura::ReflectSpellsSchool))
            schools |= static_cast<uint32_t>(effect.miscValue);
    }
    return schools;
}

// The current target's cast as the atom reads it
struct Cast
{
    bool casting = false;  // a current generic spell, prepared or on its way
    bool atBot = false;    // its unit target is the bot
    uint32_t schools = 0;  // its school mask
};

inline bool Holds(uint32_t stopped, Cast const& cast)
{
    if (!cast.casting)
        return false;
    bool atBot = cast.atBot;
    bool stops = (cast.schools & stopped) != 0;
#ifdef SPEC_CAST_AT_ME_MUTANTS
    if (mutant == Mutant::TargetDropped)
        atBot = true;
    if (mutant == Mutant::SchoolDropped)
        stops = true;
#endif
    return atBot && stops;
}
}  // namespace CastAtMeRowRules

#endif
