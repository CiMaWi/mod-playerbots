/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WAYROUTERULES_H
#define _PLAYERBOT_WAYROUTERULES_H

#include <algorithm>
#include <array>
#include <cmath>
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
constexpr float FLOOR_YARDS = 4.0f;         // more above or below is another floor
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
    RestInThePlane,
    ArrivesInThePlane,
    GoesStraightUp,
    CutNeverArrives,
    AnyEndIsOver,
    OnlyAHeldWalkIsAsked,
    LeftByItsGoalOnly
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

// Whether no ground leads straight from one spot to the other: a floor apart, and steeper than a walk climbs
inline bool Climbs(Spot const& from, Spot const& to)
{
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::GoesStraightUp))
        return false;
#endif
    return std::abs(to.z - from.z) > std::max(FLOOR_YARDS, WayRoundRules::Yards(from, to));
}

// Whether `at` is the spot, on its floor
inline bool At(Spot const& at, Spot const& spot)
{
    float const up = std::abs(at.z - spot.z);
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::ArrivesInThePlane))
        return WayRoundRules::Yards(at, spot) <= ARRIVED_YARDS;
#endif
    return WayRoundRules::Yards(at, spot) <= ARRIVED_YARDS && up <= FLOOR_YARDS;
}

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
    // A way that ends under its goal is cut: the way up is the walk's next order
    route.final = route.final && !Climbs(route.goal, *end);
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

// Whether the bot, at the first point, has walked the route: it is at the goal, or at the end of a cut route whose
// goal lies a floor up or down there. Awareness-6 AY5: a bot under its goal had arrived in the plane
inline bool Arrived(Route const& route)
{
    if (At(route.points[0], route.goal))
        return true;
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::CutNeverArrives))
        return false;
#endif
    Spot const& last = route.points[route.count - 1];
    return !route.final && Climbs(last, route.goal) && At(route.points[0], last);
}

// Whether the walk is over (awareness-7 AZ21c): the bot has arrived. A circle beside the last yards does not keep it,
// only an end inside a shut circle that the bot is not in. Asked of a held walk and of one that would begin: a walk not
// ended there is taken again at once
inline bool Over(Route const& route, WayRoundRules::Circle const* circles, std::size_t count,
                 [[maybe_unused]] bool held)
{
    if (!Arrived(route))
        return false;
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::OnlyAHeldWalkIsAsked) && !held)
        return false;
    if (Is(Mutant::AnyEndIsOver))
        return true;
#endif
    for (std::size_t c = 0; c < std::min(count, WayRoundRules::CIRCLES_MAX); ++c)
        if (circles[c].entry == WayRoundRules::Entry::Shut &&
            WayRoundRules::EdgeAt(circles[c], route.goal, 0.0f) < 0.0f &&
            WayRoundRules::EdgeAt(circles[c], route.points[0], 0.0f) >= 0.0f)
            return false;
    return true;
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

// Whether `end` names the walk its caller gives up (Steering::LeaveWalk): the walk's own end, or the place its caller
// said it walks to (an order through a node ends beyond that place)
inline bool EndsAt(Route const& route, Spot const& end)
{
#ifdef WAY_ROUTE_RULES_MUTANTS
    if (Is(Mutant::LeftByItsGoalOnly))
        return SameEnd(route.goal, end, nullptr);
#endif
    return SameEnd(route.goal, end, nullptr) || (route.noted && SameEnd(route.place, end, nullptr));
}
}  // namespace WayRouteRules

#endif
