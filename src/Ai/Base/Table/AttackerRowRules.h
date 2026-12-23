/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ATTACKERROWRULES_H
#define PLAYERBOTS_ATTACKERROWRULES_H

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "SpecTable.h"

// Class combat KC5a-5 (KC.20): the attacker subject. A Renewal row of subject Attacker acts on the unit its own
// action's target value names (`attacker without aura` or `melee attacker without aura` of the action's spell, read
// once at `Resolve`), and counts the row's `.Effect` there, never the action's name. Pure: `SpecRowTrigger.cpp` asks
// UnitValue and RowEffect; the selftest `spec-attacker` decides them, with the values' pick as plain facts (PickFoe)
namespace AttackerRowRules
{
#ifdef SPEC_ATTACKER_MUTANTS
// The selftest's wrong rules, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    UnitFixed,        // the unit always the old triggers' `attacker without aura`, whatever the action names
    EffectFromAction  // the effect named after the action ("vampiric touch on attacker": never found, always due)
};

inline Mutant mutant = Mutant::None;
#endif

// The value that names an Attacker row's unit: the row action's own target value. `fixed` would build the old
// triggers' fixed `attacker without aura` pick; only the selftest's mutant calls it
template <class V, class Fixed>
V UnitValue(V actionTarget, [[maybe_unused]] Fixed&& fixed)
{
#ifdef SPEC_ATTACKER_MUTANTS
    if (mutant == Mutant::UnitFixed)
        return fixed();
#endif
    return actionTarget;
}

// The effect a row's rule counts: its `.Effect`, else the spell its action casts; never the action's own name
inline std::string_view RowEffect(std::string_view rowEffect, std::string_view castSpell,
                                  [[maybe_unused]] std::string_view action)
{
#ifdef SPEC_ATTACKER_MUTANTS
    if (mutant == Mutant::EffectFromAction)
        return action;
#endif
    return rowEffect.empty() ? castSpell : rowEffect;
}

// The picks of the values the attacker actions name (AttackerWithoutAuraTargetValue.cpp), as facts for the selftest
enum class Pick : uint8_t
{
    Attacker,      // `attacker without aura`: in the spell's range
    MeleeAttacker  // `melee attacker without aura`: in melee range and in front of the bot
};

struct Foe
{
    uint32_t health = 0;
    bool inSpellRange = true;
    bool inMeleeFront = false;
    std::string_view ownAura;    // the bot's own effect on the foe ("" none)
    std::string_view otherAura;  // another caster's effect on it
    int32_t leftMs = -1;         // the own effect's time left (-1 without an end)
};

// The values' pick: the healthiest foe in the pick's reach without the bot's own `aura` (a later foe wins a tie, as
// the values' loop has it); -1 none
inline int PickFoe(Foe const* foes, size_t count, Pick pick, std::string_view aura)
{
    int found = -1;
    uint32_t best = 0;
    for (size_t i = 0; i < count; ++i)
    {
        Foe const& foe = foes[i];
        if (!(pick == Pick::MeleeAttacker ? foe.inMeleeFront : foe.inSpellRange) || foe.health < best)
            continue;
        if (foe.ownAura != aura)
        {
            best = foe.health;
            found = static_cast<int>(i);
        }
    }
    return found;
}

// The Renewal rule on the unit: the effect counted is the bot's own (CountsOwnOnly), looked up by name
inline bool DueOn(Foe const& unit, std::string_view effect, uint32_t leadMs)
{
    spec::EffectState state;
    if (!effect.empty() && unit.ownAura == effect)
    {
        state.present = true;
        state.stacks = 1;
        state.leftMs = unit.leftMs;
    }
    return spec::RenewalDue(state, 1, leadMs);
}
}  // namespace AttackerRowRules

#endif
