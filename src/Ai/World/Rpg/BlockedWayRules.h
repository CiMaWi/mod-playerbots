/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BLOCKEDWAYRULES_H
#define _PLAYERBOT_BLOCKEDWAYRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// What shut a walk's way (awareness-supervised INTERFACE.md §6): the creatures' places and radii, kept for NOTE_MS.
// The way round reads them as circles not seen now; the route search leaves out every walk that passes within one
namespace BlockedWay
{
constexpr std::uint32_t NOTE_MS = 10 * 60 * 1000;
constexpr std::size_t SPOTS_MAX = 16;

struct Spot
{
    std::uint64_t id = 0;  // the creature
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float radius = 0.0f;
    float bandYards = 0.0f;  // the circle holds within this height of z
    std::uint32_t notedMs = 0;
};

struct Notes
{
    std::array<Spot, SPOTS_MAX> spots{};
    std::size_t count = 0;
};

#ifdef BLOCKED_WAY_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    NoLeaving  // a walk that begins inside a circle is shut even where it only leaves
};
inline Mutant mutant = Mutant::None;
#endif

inline bool Lives(Spot const& spot, std::uint32_t nowMs) { return nowMs - spot.notedMs < NOTE_MS; }

// A creature noted again takes its old place; a full list drops the oldest
inline void Note(Notes& notes, Spot spot, std::uint32_t nowMs)
{
    spot.notedMs = nowMs;
    std::size_t at = 0;
    while (at < notes.count && notes.spots[at].id != spot.id)
        ++at;
    if (at == SPOTS_MAX)
    {
        at = 0;
        for (std::size_t i = 1; i < notes.count; ++i)
            if (nowMs - notes.spots[i].notedMs > nowMs - notes.spots[at].notedMs)
                at = i;
    }
    notes.spots[at] = spot;
    notes.count = std::max(notes.count, at + 1);
}

inline std::vector<Spot> Live(Notes const& notes, std::uint32_t nowMs)
{
    std::vector<Spot> live;
    for (std::size_t i = 0; i < notes.count; ++i)
        if (Lives(notes.spots[i], nowMs))
            live.push_back(notes.spots[i]);
    return live;
}

// Whether the straight walk from a to b enters the circle. One that begins inside it may leave it: it passes only where
// it comes nearer to the creature than it began
inline bool Passes(Spot const& spot, std::uint32_t mapId, float ax, float ay, float az, float bx, float by, float bz)
{
    if (mapId != spot.mapId)
        return false;
    float const dx = bx - ax;
    float const dy = by - ay;
    float const length2 = dx * dx + dy * dy;
    float const share =
        length2 > 0.0f ? std::clamp(((spot.x - ax) * dx + (spot.y - ay) * dy) / length2, 0.0f, 1.0f) : 0.0f;
    if (std::fabs(az + (bz - az) * share - spot.z) > spot.bandYards)
        return false;
    float const nearest = std::hypot(ax + dx * share - spot.x, ay + dy * share - spot.y);
#ifdef BLOCKED_WAY_MUTANTS
    if (mutant == Mutant::NoLeaving)
        return nearest < spot.radius;
#endif
    return nearest < std::min(spot.radius, std::hypot(ax - spot.x, ay - spot.y)) - 0.01f;
}
}  // namespace BlockedWay

#endif
