/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WAYCIRCLERULES_H
#define _PLAYERBOT_WAYCIRCLERULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "AwarenessRules.h"
#include "SteeringRules.h"
#include "WayRoundRules.h"

// What the way round is asked with (awareness-supervised INTERFACE.md §1, *Input*): the notice circles from the
// awareness picture, and the floor's points as WayRoundRules::Floor takes them. Game-free, for the selftest
// (tests/way-circle-selftest.cpp)
namespace WayCircleRules
{
using AwarenessRules::Seen;
using WayRoundRules::Circle;
using WayRoundRules::Spot;

static_assert(AwarenessRules::PICTURE_SIZE <= WayRoundRules::CIRCLES_MAX);
static_assert(AwarenessRules::PATH_AHEAD_POINTS <= WayRoundRules::AHEAD_MAX);

// The floor's height band, up and down from the bot: the highest straight climb the cells join over the disc
constexpr float FLOOR_BAND_YARDS = WayRoundRules::CLIMB * WayRoundRules::FLOOR_RADIUS_YARDS;
// How far on the map and in height a place may lie from the floor it stands on, as Acore::Straight::PlaceOf has it
constexpr float STANDS_YARDS = 1.0f;
constexpr float STANDS_HEIGHT = 3.0f;

#ifdef WAY_CIRCLE_RULES_MUTANTS
// The selftest's wrong rules; none of it exists outside the test's build
enum class Mutant : std::uint8_t
{
    None,
    BusyHasCircle,
    PictureIsNew,
    StaysBehind,
    LatticeOfTheBot,
    CutsTheLast,
    OnePiece,
    LandsBelow,
    StandsNowhere,
    PetForgotten,
    WaySightLeftOut,
    NotAskedIsSeen,
    AnyPlayerHasCircle,
    PlayerForgottenAtOnce
};
inline Mutant mutant = Mutant::None;
inline bool Is(Mutant one) { return mutant == one; }
#endif

// A creature that would attack the bot on sight and is not busy
inline bool HasCircle(Seen const& seen)
{
    if (!AwarenessRules::CountsForPoint(seen))
        return false;
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::BusyHasCircle))
        return true;
#endif
    return seen.busy == AwarenessRules::Busy::Idle || seen.busy == AwarenessRules::Busy::OnPath;
}

// It wanders or has a path, also while it pauses
inline bool Moves(Seen const& seen)
{
    return seen.wanderYards > 0.0f || seen.motion == AwarenessRules::Motion::Wandering ||
           seen.motion == AwarenessRules::Motion::Path;
}

// Its circle `ageSeconds` after the picture was made, not judged yet (shut). placeNow: its place where
// the caller knows it; else a creature on a path has gone on along it. petYards: how far off the bot's pet follows (0:
// none out); the pet must not be noticed either, and the layer keeps as much (AV.35)
inline Circle CircleOf(Seen const& seen, Spot const* placeNow, float ageSeconds, float petYards)
{
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::PetForgotten))
        petYards = 0.0f;
#endif
    Circle circle;
    circle.id = seen.guid;
    circle.at = {seen.x, seen.y, seen.z};
    circle.radius = seen.reachYards + petYards;
    circle.bandYards = seen.bandYards;
    float yards = 0.0f;
    Spot from = circle.at;
    for (std::size_t i = 0; i < seen.aheadCount && seen.aheadSpeed > 0.0f; ++i)
    {
        Spot const to{seen.aheadX[i], seen.aheadY[i], seen.aheadZ[i]};
        yards += WayRoundRules::Yards(from, to);
        circle.ahead[i] = to;
        circle.aheadSeconds[i] = yards / seen.aheadSpeed;
        ++circle.aheadCount;
        from = to;
    }

    float age = ageSeconds;
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::PictureIsNew))
        age = 0.0f;
#endif
    Spot now = placeNow ? *placeNow : WayRoundRules::PlaceAt(circle, age);
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::StaysBehind) && !placeNow)
        now = circle.at;
#endif
    std::uint8_t left = 0;
    for (std::size_t i = 0; i < circle.aheadCount; ++i)
        if (circle.aheadSeconds[i] > age)
        {
            circle.ahead[left] = circle.ahead[i];
            circle.aheadSeconds[left++] = circle.aheadSeconds[i] - age;
        }
    circle.aheadCount = left;
    circle.at = now;
    return circle;
}

// A player the bot keeps away from has one while its height and the bot's sight of it count for the layer's keep-out
// (INTERFACE.md §9). The unit is the near picture's
inline bool HasCircle(SteeringRules::Unit const& unit)
{
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::AnyPlayerHasCircle))
        return unit.player;
    if (Is(Mutant::PlayerForgottenAtOnce) && !unit.inSight)
        return false;
#endif
    return SteeringRules::IsThreat(unit) && SteeringRules::InBandAndSight(unit);
}

// That player's circle where it is now, shut; its places ahead are WalkChoiceRules::MovesOn's
inline Circle CircleOf(SteeringRules::Unit const& unit, float petYards)
{
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::PetForgotten))
        petYards = 0.0f;
#endif
    Circle circle;
    circle.id = unit.id;
    circle.at = {unit.x, unit.y, unit.z};
    circle.radius = unit.aggroReach + petYards;
    circle.bandYards = unit.bandYards;
    return circle;
}

// The bot does not see the creature: neither the picture, which asks from the bot's place, nor the layer's memory of it
// (null: none), which also asks from the way. The way and the layer's keep-out must know the same creatures (AV.36).
// Not Unit::inSight: that is also true where nobody asked
inline bool Hidden(Seen const& seen, SteeringRules::SightMemo const* memo)
{
    bool asked = memo && memo->known;
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::NotAskedIsSeen))
        asked = memo != nullptr;
#endif
    bool way = memo && memo->wayKnown && memo->waySight;
#ifdef WAY_CIRCLE_RULES_MUTANTS
    way = way && !Is(Mutant::WaySightLeftOut);
#endif
    return !seen.inSight && !(asked && (memo->sight || way));
}

// What a grid whose points lie at centre + offset + k * FLOOR_STEP_YARDS adds, in [0, FLOOR_STEP_YARDS), to lie at
// whole multiples of the step
inline float LatticeOffset(float centre)
{
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (Is(Mutant::LatticeOfTheBot))
        return 0.0f;
#endif
    double const step = WayRoundRules::FLOOR_STEP_YARDS;
    float const offset = static_cast<float>(std::ceil(centre / step) * step - centre);
    return offset < WayRoundRules::FLOOR_STEP_YARDS ? offset : 0.0f;
}

// The straight line of `yards` from a place at height `z` has floor when asked from its far end, which stands on the
// floor (`stands`): `reached` of it, ending at `endZ`. The route's points are corners of the mesh and the bot may stand
// just beside it: a line that starts there may end at once
inline bool WholeFromBehind(bool stands, float reached, float endZ, float yards, float z)
{
    // Without it a line no longer than STANDS_YARDS would be whole with no floor at all
#ifdef WAY_CIRCLE_RULES_MUTANTS
    stands = stands || Is(Mutant::StandsNowhere);
#endif
    if (!stands)
        return false;
    bool lands = std::abs(endZ - z) <= STANDS_HEIGHT;
#ifdef WAY_CIRCLE_RULES_MUTANTS
    lands = lands || Is(Mutant::LandsBelow);
#endif
    return lands && reached + STANDS_YARDS >= yards;
}

// More points than the floor has cells: only those nearest to the bot's height stay. heightOf(point): its height
template <class Point, class HeightOf>
void CutByHeight(std::vector<Point>& points, float botZ, HeightOf const& heightOf)
{
    if (points.size() <= WayRoundRules::CELLS_MAX)
        return;
#ifdef WAY_CIRCLE_RULES_MUTANTS
    if (!Is(Mutant::CutsTheLast))
#endif
        std::nth_element(points.begin(), points.begin() + static_cast<std::ptrdiff_t>(WayRoundRules::CELLS_MAX),
                         points.end(), [botZ, &heightOf](Point const& a, Point const& b)
                         { return std::abs(heightOf(a) - botZ) < std::abs(heightOf(b) - botZ); });
    points.erase(points.begin() + static_cast<std::ptrdiff_t>(WayRoundRules::CELLS_MAX), points.end());
}

// Numbers the pieces of floor: a polygon takes the number of the first earlier piece it is the same as, else a new one.
// same(a, b): both lie on one piece
template <class Ref, class Same>
class Pieces
{
public:
    explicit Pieces(Same const& same) : _same(same) {}

    std::uint32_t Of(Ref ref)
    {
#ifdef WAY_CIRCLE_RULES_MUTANTS
        if (Is(Mutant::OnePiece))
            return 0;
#endif
        // Neighbours in the grid mostly share a polygon
        if (_first.empty() || ref != _lastRef)
        {
            std::size_t piece = 0;
            while (piece < _first.size() && _first[piece] != ref && !_same(_first[piece], ref))
                ++piece;
            if (piece == _first.size())
                _first.push_back(ref);
            _lastRef = ref;
            _last = static_cast<std::uint32_t>(piece);
        }
        return _last;
    }

private:
    Same const& _same;
    std::vector<Ref> _first;
    Ref _lastRef{};
    std::uint32_t _last = 0;
};
}  // namespace WayCircleRules

#endif
