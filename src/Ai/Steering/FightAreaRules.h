/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTAREARULES_H
#define _PLAYERBOT_FIGHTAREARULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>  // SteeringRules.h uses it without its own include

#include "FightPlaceRules.h"
#include "SteeringRules.h"

// The harmful areas a fight's step hands FightPlaceRules (FP6 as CF.116 amends it; step CF19a): when a search is due,
// how its hits become the facts' areas, an area's damage per second, and whether Fight's rule runs at all. Game-free,
// std only, no allocation; the game side (FightAreas.cpp) finds the hits, Steering.cpp's fight step calls these.
// Proven offline by tests/fight-place-selftest.cpp under its mutants.
// - A search is due at most once in SEARCH_MS while the bot is harmed: its health fell since the last search, a
//   ground aura is on it, or the last search found an area. The last search's areas are the facts until the next, so
//   they are never older than SEARCH_MS while they matter; a search that finds none ends the searching.
// - I-FP6 ("a step out of an area ends outside it and in no other known one"): every area near the bot is known, not
//   only the one it stands in, so the merge keeps the AREAS_MAX nearest edges of all the hits.
namespace FightAreaRules
{
using FightPlaceRules::Area;
using FightPlaceRules::AREAS_MAX;
using FightPlaceRules::AreaSource;
using SteeringRules::Point;

constexpr std::uint32_t SEARCH_MS = 1000;  // at most one search in this long
constexpr float SEARCH_YARDS = 15.0f;      // the search's radius around the bot
constexpr float UNKNOWN_DPS = 1.0e9f;      // a damage no health outlives LIVE_SECONDS (CF.107 never stays in it)
constexpr float SAME_CENTRE_YARDS = 0.1f;  // two hits this near with the same radius are one area
constexpr float SAME_RADIUS_YARDS = 0.01f;
constexpr std::uint32_t DANGER_WAIT_MS = 10000;  // CF.108: danger rows with the target out of reach this long: a row
constexpr std::size_t HITS_MAX = 32;             // the hits one search hands the merge

// One area a search found: its centre, the radius it harms in, its damage per second to this bot
struct Hit
{
    float x = 0.0f;
    float y = 0.0f;
    float radius = 0.0f;
    float damagePerSecond = 0.0f;
    float z = 0.0f;
    AreaSource source = AreaSource::Ground;
};

inline bool SearchDue(std::uint32_t sinceSearchMs, bool harmed, bool inAura, bool foundLast)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (FightPlaceRules::mutant == FightPlaceRules::Mutant::SearchEndsWithHarm)
        foundLast = false;
#endif
    return sinceSearchMs >= SEARCH_MS && (harmed || inAura || foundLast);
}

// The hits as the facts' areas: a radius of 0 or above maxRadius left out; hits at the same centre with the same
// radius one area, the higher damage kept; nearest edge (distance from the bot less the radius) first; at most
// AREAS_MAX. Returns the count written to out
inline std::size_t Merge(Point bot, Hit const* hits, std::size_t count, float maxRadius, Area* out)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (FightPlaceRules::mutant == FightPlaceRules::Mutant::AreasFirstOnly)
        count = std::min<std::size_t>(count, 1);
#endif
    std::array<Area, AREAS_MAX> kept{};
    std::array<float, AREAS_MAX> edge{};
    std::size_t n = 0;
    for (std::size_t h = 0; hits && h < count; ++h)
    {
        Hit const& hit = hits[h];
        if (!(hit.radius > 0.0f) || hit.radius > maxRadius)
            continue;
        bool merged = false;
        for (std::size_t k = 0; k < n && !merged; ++k)
        {
            if (std::fabs(kept[k].x - hit.x) > SAME_CENTRE_YARDS || std::fabs(kept[k].y - hit.y) > SAME_CENTRE_YARDS ||
                std::fabs(kept[k].radius - hit.radius) > SAME_RADIUS_YARDS)
                continue;
            if (hit.damagePerSecond > kept[k].damagePerSecond)
            {
                kept[k].damagePerSecond = hit.damagePerSecond;
                kept[k].source = hit.source;
            }
            merged = true;
        }
        if (merged)
            continue;
        float const e = std::hypot(hit.x - bot.x, hit.y - bot.y) - hit.radius;
        if (n == AREAS_MAX && e >= edge[AREAS_MAX - 1])
            continue;
        std::size_t at = std::min(n, AREAS_MAX - 1);
        n = std::min(n + 1, AREAS_MAX);
        for (; at > 0 && edge[at - 1] > e; --at)
        {
            kept[at] = kept[at - 1];
            edge[at] = edge[at - 1];
        }
        kept[at] = Area{hit.x, hit.y, hit.radius, hit.damagePerSecond, hit.z, hit.source};
        edge[at] = e;
    }
    std::copy_n(kept.begin(), n, out);
    return n;
}

// What a damage per second is when the spell does not say (a dummy, a trigger without a damage effect, no period)
inline float UnknownDps()
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (FightPlaceRules::mutant == FightPlaceRules::Mutant::UnknownDpsZero)
        return 0.0f;
#endif
    return UNKNOWN_DPS;
}

// A periodic effect: its amount every periodMs
inline float PeriodicDps(float amount, std::uint32_t periodMs)
{
    return amount > 0.0f && periodMs ? amount * 1000.0f / static_cast<float>(periodMs) : UnknownDps();
}

// A periodic effect of a share of the bot's maximum health: percent of it every periodMs
inline float PercentDps(float percent, float maxHealth, std::uint32_t periodMs)
{
    return PeriodicDps(percent * 0.01f * maxHealth, periodMs);
}

// A strike (a trap's or a trigger's): its damage once every everyMs (the trap's cooldown, the trigger aura's period)
inline float StrikeDps(float damage, std::uint32_t everyMs) { return PeriodicDps(damage, everyMs); }

// Fight's gate (Steering.cpp's fight step): its rule runs while the bot casts, a refused row's hold runs, an action's
// row is latched on, or the facts hold a harmful area (CF.116); otherwise Fight has no entries and the step reads no
// near picture
inline bool FightRuns(bool casting, bool refused, bool latched, std::size_t areas)
{
#ifdef FIGHT_PLACE_RULES_MUTANTS
    if (FightPlaceRules::mutant == FightPlaceRules::Mutant::GateIgnoresAreas)
        areas = 0;
#endif
    return casting || refused || latched || areas > 0;
}
}  // namespace FightAreaRules

#endif
