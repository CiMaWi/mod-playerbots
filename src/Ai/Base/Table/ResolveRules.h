/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_RESOLVERULES_H
#define PLAYERBOTS_RESOLVERULES_H

#include <cstdint>

// When a table row resolves again (SpecRowTrigger): what it takes from spell ids must follow a spell learned later
namespace ResolveRules
{
#ifdef RESOLVE_RULES_MUTANTS
enum class Mutant
{
    None,
    BuildOnly  // the table's standing is not asked
};
inline Mutant mutant = Mutant::None;
#endif

// What the last resolve saw
struct Stamp
{
    std::uint32_t build = 0;     // the combat engine's build
    std::uint32_t standing = 0;  // the table's standing version; 0: no table
    bool resolved = false;
};

// standing() refreshes the table's standing and gives its version. It is not asked after a new engine build, because
// the row's table object may be gone then
template <typename Standing>
inline bool Due(Stamp const& seen, std::uint32_t build, Standing&& standing)
{
    if (!seen.resolved || build != seen.build)
        return true;
#ifdef RESOLVE_RULES_MUTANTS
    if (mutant == Mutant::BuildOnly)
        return false;
#endif
    return standing() != seen.standing;
}

// A Cooldown row keeps its rule only for a known spell that is big (CF.203); an unknown row is not live, and learning
// its spell moves the standing version
template <typename Big>
inline bool KeepsCooldown(std::uint32_t spellId, Big&& big)
{
    return spellId && big(spellId);
}
}  // namespace ResolveRules

#endif
