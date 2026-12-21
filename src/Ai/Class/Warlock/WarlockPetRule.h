/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WARLOCKPETRULE_H
#define _PLAYERBOT_WARLOCKPETRULE_H

#include <cstdint>

// The warlock's pet rule (class combat KC11d-1, KC.34): which pet may be summoned now. KC11d-2 adds the pet by band
// and spec to this header. Pure functions: the callers pass what they read.
namespace WarlockPetRule
{
// A pet is summonable when its spell is known, a shard is held where the spell takes one, and the mana pays the cast
constexpr bool Summonable(bool spellKnown, bool spellTakesShard, uint32_t shards, uint32_t mana, uint32_t manaCost)
{
    return spellKnown && (!spellTakesShard || shards > 0) && mana >= manaCost;
}
}  // namespace WarlockPetRule

#endif
