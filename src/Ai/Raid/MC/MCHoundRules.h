/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MCHOUNDRULES_H
#define PLAYERBOTS_MCHOUNDRULES_H

#include <cstdint>
#include <vector>

// Which Core Hound a raid member hits (game-free; tests/mc-hound-rules-selftest.cpp). A hound that would die plays dead
// for 10 s, takes no damage meanwhile and rises at full health while another stands. So the raid's damage is spread
// over them, each is spared once it is at the floor until the last one is at it, and then all are finished together.
// The whole raid on one hound does not do: it takes the last quarter of its health in less time than bots need to turn
// away.
namespace McHoundRules
{
constexpr float FLOOR_PCT = 25.0f;  // one pack falls at any floor from 20 on in the selftest

struct Hound
{
    std::uint64_t guid = 0;
    float healthPct = 0.0f;
    bool down = false;  // plays dead
};

// Whether a hound that stands is still above the floor: the levelling is not over
inline bool Levelling(std::vector<Hound> const& hounds, float floorPct = FLOOR_PCT)
{
    for (Hound const& hound : hounds)
        if (!hound.down && hound.healthPct > floorPct)
            return true;

    return false;
}

// The hound the skull belongs on, for the players who read it (skull: the hound it is on now); 0: none stands
inline std::uint64_t Mark(std::vector<Hound> const& hounds, std::uint64_t skull, float floorPct = FLOOR_PCT)
{
    bool const levelling = Levelling(hounds, floorPct);
    Hound const* most = nullptr;
    for (Hound const& hound : hounds)
    {
        if (hound.down)
            continue;
        if (hound.guid == skull && (!levelling || hound.healthPct > floorPct))
            return skull;
        if (!most || hound.healthPct > most->healthPct)
            most = &hound;
    }

    return most ? most->guid : 0;
}

// Whether damage into this hound is wasted or would bring it down too early
inline bool Spared(std::vector<Hound> const& hounds, std::uint64_t guid, float floorPct = FLOOR_PCT)
{
    for (Hound const& hound : hounds)
        if (hound.guid == guid)
            return hound.down || (hound.healthPct <= floorPct && Levelling(hounds, floorPct));

    return false;
}
// The hound this raid member hits: its own of those not spared, so that the raid spreads over them. When one is taken
// out only its own members change (the highest of a hash of member and hound). 0: none is left to hit
inline std::uint64_t Own(std::vector<Hound> const& hounds, std::uint64_t member, float floorPct = FLOOR_PCT)
{
    std::uint64_t own = 0;
    std::uint64_t highest = 0;
    for (Hound const& hound : hounds)
    {
        if (Spared(hounds, hound.guid, floorPct))
            continue;
        std::uint64_t hash = (member * 0x9E3779B97F4A7C15ull) ^ hound.guid;
        hash = (hash ^ (hash >> 30)) * 0xBF58476D1CE4E5B9ull;
        hash = (hash ^ (hash >> 27)) * 0x94D049BB133111EBull;
        hash ^= hash >> 31;
        if (!own || hash > highest)
        {
            own = hound.guid;
            highest = hash;
        }
    }

    return own;
}

// Whether area damage would bring a hound down too early: one that stands is at the floor, another above it
inline bool AreaWaits(std::vector<Hound> const& hounds, float floorPct = FLOOR_PCT)
{
    for (Hound const& hound : hounds)
        if (!hound.down && Spared(hounds, hound.guid, floorPct))
            return true;

    return false;
}
}  // namespace McHoundRules

#endif
