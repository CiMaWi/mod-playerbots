/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GATHERMEMORYSTATE_H
#define _PLAYERBOT_GATHERMEMORYSTATE_H

#include <array>
#include <cstddef>
#include <cstdint>

namespace Gather
{
// A circuit stop's key (WR20b): a gameobject's spawn id as it is, a creature's with CREATURE_STOP set, since the two
// tables' spawn ids overlap. Circuit stops, the planner's gather option and the memory below hold keys
constexpr std::uint32_t CREATURE_STOP = 0x80000000u;

constexpr std::uint32_t StopKey(bool creature, std::uint32_t spawn) { return creature ? spawn | CREATURE_STOP : spawn; }

constexpr bool IsCreatureStop(std::uint32_t key) { return (key & CREATURE_STOP) != 0; }

constexpr std::size_t POOL_DEPTH = 4;  // mother pools followed up from a node's own pool [E]

// One level of a spawn's pool chain (professions WPC27b): the pool (PoolMgr) and the nodes it holds at once, its
// MaxLimit times the level's below (a mother pool spawns MaxLimit of its child pools)
struct PoolLink
{
    std::uint32_t id{0};
    std::uint32_t live{0};
};

// A spawn's pool chain, its own pool first, then the mother pools above it; an id 0 ends it (none: outside a pool).
// The points of one pool, at any level, are alternatives: a mother pool of one node over five spots holds one node
// at one of them
using PoolLinks = std::array<PoolLink, POOL_DEPTH>;

// The outermost pool of the chain that holds one node at once, 0: none. Until a node of it is taken and respawns
// (PoolMgr::UpdatePool draws the next spot through the mother pool then), its other points hold none
constexpr std::uint32_t OneNodePool(PoolLinks const& pools)
{
    std::uint32_t pool = 0;
    for (PoolLink const& link : pools)
    {
        if (!link.id || link.live != 1)
            break;
        pool = link.id;
    }
    return pool;
}

// The bot's respawn memory (professions WR13d, PLAN 3.9): the spawn points it took or found empty lately and when, so
// that neither a circuit's next lap nor the next circuit's plan sends it back before the spawn's respawn. It outlives
// the gather status (NewRpgInfo::gatherMemory); a ring, so a full one overwrites its slots in turn. Plain data: the
// gather status writes it, the planner snapshot and the selftest read it. Times are getMSTime() values (they wrap);
// `spawn` is a stop key (StopKey)
struct Memory
{
    static constexpr std::size_t SIZE = 32;  // above a circuit's stops (CIRCUIT_STOPS 24): a whole lap fits

    struct Entry
    {
        std::uint32_t spawn{0};
        std::uint32_t atMs{0};
        std::uint32_t respawnMs{0};
    };

    std::array<Entry, SIZE> ring{};
    std::size_t next{0};

    // The spawn was taken or found empty at nowMs; an older note of the same spawn is replaced
    void Note(std::uint32_t spawn, std::uint32_t nowMs, std::uint32_t respawnMs)
    {
        if (!spawn)
            return;
        for (Entry& entry : ring)
            if (entry.spawn == spawn)
            {
                entry = {spawn, nowMs, respawnMs};
                return;
            }
        ring[next] = {spawn, nowMs, respawnMs};
        next = (next + 1) % SIZE;
    }

    // The spawn was noted within its respawn: it holds no node the bot knows of
    [[nodiscard]] bool Away(std::uint32_t spawn, std::uint32_t nowMs) const
    {
        for (Entry const& entry : ring)
            if (spawn && entry.spawn == spawn)
                return static_cast<std::uint32_t>(nowMs - entry.atMs) < entry.respawnMs;
        return false;
    }

    // The spawn stays away from nowMs for forMs at least: a note of it that ends later is kept
    void Hold(std::uint32_t spawn, std::uint32_t nowMs, std::uint32_t forMs)
    {
        for (Entry const& entry : ring)
            if (spawn && entry.spawn == spawn && static_cast<std::uint32_t>(nowMs - entry.atMs) < entry.respawnMs &&
                entry.respawnMs - static_cast<std::uint32_t>(nowMs - entry.atMs) >= forMs)
                return;
        Note(spawn, nowMs, forMs);
    }
};

// A circuit given up for danger (professions WPC27c): every stop of it stays out of the bot's circuits for the
// planner's block time, as the goal's stall keeps the goal out. That stall knows the goal by its first stop only
// (GoalApply::GoalKey), so the next plan built the same circuit from another of its stops at once. The circuit's
// stops fit the ring (CIRCUIT_STOPS below SIZE); its oldest notes give way
template <class Stops>
void HoldCircuit(Memory& memory, Stops const& stops, std::uint32_t nowMs, std::uint32_t blockMs)
{
    for (auto const stop : stops)
        memory.Hold(static_cast<std::uint32_t>(stop), nowMs, blockMs);
}
}  // namespace Gather

#endif
