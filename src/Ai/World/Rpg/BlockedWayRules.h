/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BLOCKEDWAYRULES_H
#define _PLAYERBOT_BLOCKEDWAYRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "BlockedWayTypes.h"

// What shut a walk's way (awareness-supervised INTERFACE.md §6): the creatures' places and radii, kept for NOTE_MS.
// The way round reads them as circles not seen now; the route search leaves out every walk that passes within one
namespace BlockedWay
{
constexpr std::uint32_t NOTE_MS = 10 * 60 * 1000;

#ifdef BLOCKED_WAY_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    NoLeaving,     // a walk that begins inside a circle is shut even where it only leaves
    SightIgnored,  // a note stays whatever the bot sees
    TimeRenewed    // a creature noted again starts its ten minutes anew
};
inline Mutant mutant = Mutant::None;
#endif

inline bool Lives(Spot const& spot, std::uint32_t nowMs) { return nowMs - spot.notedMs < NOTE_MS; }

// The getMSTime() at which the note ends and its way opens again
inline std::uint32_t EndsMs(Spot const& spot) { return spot.notedMs + NOTE_MS; }

// A creature noted again takes its old place and, while that note lives, keeps its first time: no note lives longer
// than NOTE_MS. A full list drops the oldest
inline void Note(Notes& notes, Spot spot, std::uint32_t nowMs)
{
    spot.notedMs = nowMs;
    std::size_t at = 0;
    while (at < notes.count && notes.spots[at].id != spot.id)
        ++at;
    bool keeps = at < notes.count && Lives(notes.spots[at], nowMs);
#ifdef BLOCKED_WAY_MUTANTS
    keeps = keeps && mutant != Mutant::TimeRenewed;
#endif
    if (keeps)
        spot.notedMs = notes.spots[at].notedMs;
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

// What the bot sees of one note now (awareness-6 AY4): a note counts only while the bot does not see better
struct Sight
{
    bool seen = false;          // the creature is in the bot's sight, at x, y, z
    bool beatable = false;      // seen, and the walk would fight it
    bool dead = false;          // its corpse is in sight
    bool maybeThere = false;    // the picture holds it out of sight, or left units out: its absence tells nothing
    bool placeInSight = false;  // no wall between the bot and the noted place
    float placeYards = 0.0f;    // from the bot to the noted place
    float sightYards = 0.0f;    // how far the walk's sight reaches (WayRoundRules::InSight)
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// Whether the note stays. It goes when the bot sees the creature dead or beatable, or its place empty; a creature seen
// and still shut takes its note with it
inline bool Seen(Spot& spot, Sight const& sight)
{
#ifdef BLOCKED_WAY_MUTANTS
    if (mutant == Mutant::SightIgnored)
        return true;
#endif
    if (sight.dead || (sight.seen && sight.beatable))
        return false;
    if (sight.seen)
    {
        spot.x = sight.x;
        spot.y = sight.y;
        spot.z = sight.z;
        return true;
    }
    return sight.maybeThere || !sight.placeInSight || sight.placeYards - spot.radius >= sight.sightYards;
}

// Every note asked of the bot's sight; those that go leave the list, the others keep their order
template <class SightOf>
void Reconsider(Notes& notes, SightOf&& sightOf)
{
    std::size_t kept = 0;
    for (std::size_t i = 0; i < notes.count; ++i)
    {
        Spot spot = notes.spots[i];
        if (Seen(spot, sightOf(spot)))
            notes.spots[kept++] = spot;
    }
    notes.count = kept;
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
