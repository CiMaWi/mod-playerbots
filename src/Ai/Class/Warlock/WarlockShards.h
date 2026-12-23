/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WARLOCKSHARDS_H
#define _PLAYERBOT_WARLOCKSHARDS_H

#include <cstdint>

// The warlock's soul shard facts (class combat KC11d-1, KC.35): one place for the item, the lines and the Drain Soul
// bound, read by the actions and the triggers. Pure functions: the callers pass what they read.
namespace WarlockShards
{
// The item
constexpr uint32_t ITEM = 6265;
// Below this many a Destruction or Demonology warlock drains for one and the handout makes one
constexpr uint32_t KEEP = 6;
// At this many the non-combat upkeep destroys one
constexpr uint32_t CAP = 26;
// What Soul Fire leaves for a pet's summon
constexpr uint32_t PET_RESERVE = 1;

// Affliction drains as its execute under the cap; the other specs only for a shard, and not when the handout makes one
constexpr bool DrainSoulAllows(bool affliction, uint32_t shards, bool handoutGranted)
{
    return affliction ? shards < CAP : shards < KEEP && !handoutGranted;
}

// The handout (a shard from nothing) comes below the keep line, for a bot granted the Reagent upkeep
constexpr bool HandoutAllows(bool handoutGranted, uint32_t shards, bool bagSpace)
{
    return handoutGranted && shards < KEEP && bagSpace;
}

constexpr bool TooMany(uint32_t shards) { return shards >= CAP; }

// Soul Fire leaves the pet's shard (KC.35), except under Decimation, whose buff spares the cast its shard (KC.40)
constexpr bool SoulFireAllows(uint32_t shards, bool decimation) { return decimation || shards > PET_RESERVE; }
}  // namespace WarlockShards

#endif
