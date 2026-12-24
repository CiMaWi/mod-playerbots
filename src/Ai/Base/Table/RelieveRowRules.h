/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RELIEVEROWRULES_H
#define PLAYERBOTS_RELIEVEROWRULES_H

#include <cstddef>
#include <cstdint>

#include "SpecTable.h"

// Class combat KC5a-8: the relieve use of Control (KC.23). A Control row of use Relieve is due by RelieveTargetTrigger
// for the row's spell (`relieve target` names an attacker of a member who is no tank), with the KeepForCasts wiring
// of CF.318; a Control row of use Cc keeps the hold of CF.162 (`cc target`). An Instead row keeps its registered
// trigger. Pure: `SpecRowTrigger.cpp` builds the trigger these name; the selftest `spec-table` decides them
namespace RelieveRowRules
{
#ifdef RELIEVE_ROW_MUTANTS
// The selftest's wrong rule, switched at run time; none of it exists outside the test's build
enum class Mutant : uint8_t
{
    None,
    RelieveAsCc  // the Relieve use resolved to `cc target` (hamstring waits for a crowd-control pick)
};

inline Mutant mutant = Mutant::None;
#endif

// The rule a Control row's kind gives it
enum class ControlRule : uint8_t
{
    None,          // no Control row, or an Instead row (its registered trigger decides)
    CcTarget,      // HasCcTargetTrigger: `cc target` for the row's spell has a unit
    RelieveTarget  // RelieveTargetTrigger: `relieve target` for the row's spell has a unit
};

inline ControlRule RuleOf(spec::Row const& row)
{
    if (row.kind != spec::Kind::Control || !row.instead.empty())
        return ControlRule::None;
#ifdef RELIEVE_ROW_MUTANTS
    if (mutant == Mutant::RelieveAsCc)
        return ControlRule::CcTarget;
#endif
    return row.controlUse == spec::ControlUse::Relieve ? ControlRule::RelieveTarget : ControlRule::CcTarget;
}

// A relieve row of a table: the rows a long heal yields to (CF.153) and the rows the KeepForCasts wiring reads
inline bool IsRelieveRow(spec::Row const& row) { return RuleOf(row) == ControlRule::RelieveTarget; }

// CF.318: a relieve row's tool is kept for a caster's cast when an Interrupt row of the table casts the same spell
// (idOf(row): the spell id the bot knows). An unknown spell (0) keeps nothing
template <typename IdOf>
inline bool KeptForCasts(spec::Row const* rows, std::size_t count, std::uint32_t ownId, IdOf&& idOf)
{
    for (std::size_t i = 0; ownId && i < count; ++i)
        if (rows[i].kind == spec::Kind::Interrupt && idOf(rows[i]) == ownId)
            return true;
    return false;
}
}  // namespace RelieveRowRules

#endif
