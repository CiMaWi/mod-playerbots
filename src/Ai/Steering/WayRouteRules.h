/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WAYROUTERULES_H
#define _PLAYERBOT_WAYROUTERULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "WayRoundRules.h"

// The route a walk's question is asked about (awareness-supervised INTERFACE.md §1, *Input*): the bot's spline on to
// the walk's own end, kept while the layer steers the bot
namespace WayRouteRules
{
using WayRoundRules::Spot;

// The rest of a kept route has one point more than the route
constexpr std::size_t KEPT_MAX = WayRoundRules::ROUTE_MAX - 1;
constexpr float PIECE_END_YARDS = 5.0f;     // a spline that ends this far short of its walk's end is a piece of the way
constexpr float ARRIVED_YARDS = 3.0f;       // the walk itself goes the last yards
constexpr float END_AT_UNIT_YARDS = 10.0f;  // a walk's end this near to a wanted creature goes along with it

#ifdef WAY_ROUTE_RULES_MUTANTS
enum class Mutant : std::uint8_t
{
    None,
    PieceIsTheEnd,
    CutIsFinal,
    RestFromTheStart,
    EndStays,
    AnotherEndIsTheSame,
    EndByItsPlaceOnly,
    RestInThePlane
};
inline Mutant mutant = Mutant::None;
inline bool Is(Mutant one) { return mutant == one; }
#endif

struct Route
{
    std::array<Spot, WayRoundRules::ROUTE_MAX> points{};  // the bot's place first
    std::size_t count = 0;
    bool final = false;  // the last point is the goal
    Spot goal;           // the walk's own end
    // The place its caller walks to, where the order is a noted walk's (Steering::NoteWalkEnd)
    bool noted = false;
    Spot place;
    std::uint64_t unit = 0;  // the unit a follower walks to, 0: none
};

// From the bot along `path` to `end`: the walk's own end, or null when the path ends there. whole: `path` is not cut
inline Route RouteOf(Spot const& bot, Spot const* path, std::size_t count, bool whole, Spot const* end)
{
    Route route;
    route.points[route.count++] = bot;
    std::size_t const taken = std::min(count, KEPT_MAX - 1);
    std::copy_n(path, taken, route.points.begin() + 1);
    route.count += taken;
    route.final = whole && taken == count;
    route.goal = route.points[route.count - 1];
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::CutIsFinal))
        route.final = true;
    if (Is(Mutant::PieceIsTheEnd))
        return route;
#endif
    if (!end || (route.final && WayRoundRules::Yards(route.goal, *end) < PIECE_END_YARDS))
        return route;
    route.goal = *end;
    if (!route.final)
        return route;
    if (route.count < KEPT_MAX)
        route.points[route.count++] = *end;
    else
        route.final = false;
    return route;
}

// The bot's place, the nearest place on the kept route, and the route on from there
inline Route Rest(Route const& kept, Spot const& bot)
{
    Route rest;
    rest.final = kept.final;
    rest.goal = kept.goal;
    rest.noted = kept.noted;
    rest.place = kept.place;
    rest.unit = kept.unit;
    rest.points[rest.count++] = bot;
    std::size_t next = kept.count;
    Spot nearest = bot;
    float least = WayRoundRules::NO_WAY;
    for (std::size_t i = 0; i + 1 < kept.count; ++i)
    {
        Spot const& a = kept.points[i];
        Spot const& b = kept.points[i + 1];
        Spot const at = WayRoundRules::Between(a, b, WayRoundRules::ShareNearest(a, b, bot));
        float off = WayRoundRules::Apart(at, bot);
#ifdef WAY_ROUTE_RULES_MUTANTS
        if (Is(Mutant::RestInThePlane))
            off = WayRoundRules::Yards(at, bot);
#endif
        if (off < least)
        {
            least = off;
            nearest = at;
            next = i + 1;
        }
#ifdef WAY_ROUTE_RULES_MUTANTS
        if (Is(Mutant::RestFromTheStart))
            break;
#endif
    }
    if (next < kept.count && WayRoundRules::Yards(nearest, bot) > WayRoundRules::SAME_PLACE_YARDS)
        rest.points[rest.count++] = nearest;
    for (; next < kept.count && rest.count < rest.points.size(); ++next)
        rest.points[rest.count++] = kept.points[next];
    return rest;
}

// The walk's end moved, as a wanted creature does
inline void MoveEnd(Route& route, Spot const& goal)
{
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::EndStays))
        return;
#endif
    route.goal = goal;
    if (route.final && route.count > 1)
        route.points[route.count - 1] = goal;
}

// Whether the caller still walks to the place it noted at the hold's begin (INTERFACE.md §1, *Whose end it is*).
// `creature`: where the creature is now that the held end goes along with, null: none
inline bool SameEnd(Spot const& noted, Spot const& place, Spot const* creature)
{
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::AnotherEndIsTheSame))
        return true;
    if (Is(Mutant::EndByItsPlaceOnly))
        creature = nullptr;
#endif
    return WayRoundRules::Yards(noted, place) <= WayRoundRules::SAME_GOAL_YARDS ||
           (creature && WayRoundRules::Yards(*creature, place) <= END_AT_UNIT_YARDS);
}

// Whether a route to `goal` is that of the walk ordered to `place` (awareness-5 AX40): its goal is where the path ends,
// up to PIECE_END_YARDS short of the ordered point (RouteOf)
inline bool GoalOf(Spot const& goal, Spot const& place) { return WayRoundRules::Yards(goal, place) < PIECE_END_YARDS; }
}  // namespace WayRouteRules

#endif
