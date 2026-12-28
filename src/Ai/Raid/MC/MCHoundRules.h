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
// for 10 s, takes no damage meanwhile and rises at full health while another stands. So the raid keeps them even: area
// damage goes on into all of them, and every damage dealer hits one of the healthiest, so the last of them goes down
// soon after the first. Holding damage back from the low ones instead does not do: most of the raid's damage is area
// damage, and without it the others take longer than the 10 s.
namespace McHoundRules
{
constexpr float BAND_PCT = 15.0f;  // hounds within this much of the healthiest one count as even

struct Hound
{
    std::uint64_t guid = 0;
    float healthPct = 0.0f;
    bool down = false;  // plays dead
};

// The health above which a hound that stands is hit: the healthiest one's less the band
inline float Line(std::vector<Hound> const& hounds)
{
    float most = 0.0f;
    for (Hound const& hound : hounds)
        if (!hound.down && hound.healthPct > most)
            most = hound.healthPct;

    return most - BAND_PCT;
}

// The hound the skull belongs on, for the players who read it (skull: the hound it is on now); 0: none stands
inline std::uint64_t Mark(std::vector<Hound> const& hounds, std::uint64_t skull)
{
    float const line = Line(hounds);
    Hound const* most = nullptr;
    for (Hound const& hound : hounds)
    {
        if (hound.down)
            continue;
        if (hound.guid == skull && hound.healthPct >= line)
            return skull;
        if (!most || hound.healthPct > most->healthPct)
            most = &hound;
    }

    return most ? most->guid : 0;
}

// The hound this raid member hits: its own of the healthiest, so that the raid spreads over them. When one falls behind
// the line only its own members change (the highest of a hash of member and hound). 0: none stands
inline std::uint64_t Own(std::vector<Hound> const& hounds, std::uint64_t member)
{
    float const line = Line(hounds);
    std::uint64_t own = 0;
    std::uint64_t highest = 0;
    for (Hound const& hound : hounds)
    {
        if (hound.down || hound.healthPct < line)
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
}  // namespace McHoundRules

#endif
