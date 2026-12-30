/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLACERULES_H
#define _PLAYERBOT_PLACERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "PictureRules.h"
#include "WorthRules.h"

// The point judgement and the safe-point search; part of AwarenessRules.h
namespace AwarenessRules
{
// AW7: the point judgement and the safe-point search (INTERFACE.md §3.2, §3.3). A judgement decides nothing; its
// caller chooses

// The picture's radius, planar: the fill's sight range, so a rule can say what the picture cannot vouch for
constexpr float PICTURE_YARDS = 100.0f;
// Tuning values (§3.2): what a walking creature covers in the picture's 1000 ms, rounded up; the time a risen bot
// needs to be on its feet; the reach of a creature the picture does not hold (5 levels above, detection range 20)
constexpr float POINT_MARGIN_YARDS = 3.0f;
constexpr float PATH_AHEAD_SECONDS = 10.0f;
constexpr float UNSEEN_REACH_YARDS = 25.0f;
// The clearance when no unit counts
constexpr float CLEARANCE_NONE = 1000.0f;
// Tuning values (§3.3): the rings' step, the room that makes every clear point equally good, the walkable tests of
// one call, the ground's height against the centre's, and how much longer than the straight line a path may be
constexpr float RING_STEP_YARDS = 7.75f;
constexpr float COMFORT_YARDS = 10.0f;
constexpr std::uint32_t WALK_TESTS_MAX = 8;
constexpr float WALK_Z_YARDS = 15.0f;
constexpr float WALK_DETOUR = 2.0f;
constexpr float WALK_DETOUR_YARDS = 5.0f;
// AS9: a bot wades water up to this deep (engine depth `level - ground`, AS8 T3: wading read 0.13 to 0.98, a pond 1.55
// and more) and swims deeper
constexpr float WADE_YARDS = 1.2f;
constexpr bool WadeOk(float waterLevel, float ground) { return waterLevel <= ground + WADE_YARDS; }

// AZ14: a unit at height z is in deep water: the water with its surface at `level` over the bed at `bed` is not waded,
// and the unit is in it or on it (not on a bridge over it)
constexpr bool DeepWater(float level, float bed, float z) { return !WadeOk(level, bed) && z <= level + WADE_YARDS; }

#ifdef AWARENESS_FLIGHT_MUTANTS
// AZ14's wrong rule: land is measured the same way as deep water
inline bool landInDepthMutant = false;
#endif
// The most candidates one search judges: the centre and 6 rings, a radius up to 46.5 yd
constexpr std::size_t CANDIDATES_MAX = 127;

// Who reaches a point, and how far outside every reach it lies
struct PointAnswer
{
    bool clear = true;                 // no counting unit reaches it
    std::uint32_t reaching = 0;        // how many reach it
    std::uint64_t nearest = 0;         // the reaching unit with the smallest over, 0 for none
    float clearance = CLEARANCE_NONE;  // the smallest over of all counting units; negative inside a reach
    std::int16_t topLevelDiff = 0;     // the highest level difference among the reaching units
    Rank topRank = Rank::Normal;       // and the highest rank
    bool inView = false;               // the picture can vouch for the point
    std::uint32_t weight = 0;          // AW12: the strength of the units that reach it
    std::uint32_t support = 0;         // AW12: the strength of the allies that stand by it (StandsBy)
    std::uint8_t players = 0;          // WP66: of `reaching`, the players
};

inline bool operator==(PointAnswer const& a, PointAnswer const& b)
{
    return a.clear == b.clear && a.reaching == b.reaching && a.nearest == b.nearest && a.clearance == b.clearance &&
           a.topLevelDiff == b.topLevelDiff && a.topRank == b.topRank && a.inView == b.inView && a.weight == b.weight &&
           a.support == b.support && a.players == b.players;
}

// It counts for a point: a living hostile creature that would attack this bot on sight, whatever it is busy with, and
// (WP66, HasReach) a player the bot keeps away from, as dangerous while it fights a creature as before
constexpr bool CountsForPoint(Seen const& unit)
{
    return unit.side == Side::Enemy && unit.type != UnitType::Pet && HasReach(unit) && unit.busy != Busy::Dead;
}

// AW50 (§3.2): a creature's route ahead, from its place through the `nodes` points (`xs`, `ys`) in the order it walks
// them, cut where the summed length reaches `yards`: at most PATH_AHEAD_POINTS points, a point within 0.1 yd of the
// one before skipped. A wait at a node counts as no time. `zs`: the nodes' heights, else the unit's own
inline void SetRouteAhead(Seen& unit, float const* xs, float const* ys, std::size_t nodes, float yards,
                          float const* zs = nullptr)
{
    unit.aheadCount = 0;
    float fromX = unit.x;
    float fromY = unit.y;
    float fromZ = unit.z;
    float left = yards;
    for (std::size_t i = 0; i < nodes && left > 0.0f && unit.aheadCount < PATH_AHEAD_POINTS; ++i)
    {
        float const step = PlanarDistance(fromX, fromY, xs[i], ys[i]);
        if (step < 0.1f)
            continue;
        float const part = std::min(1.0f, left / step);
        unit.aheadX[unit.aheadCount] = fromX + part * (xs[i] - fromX);
        unit.aheadY[unit.aheadCount] = fromY + part * (ys[i] - fromY);
        float const toZ = zs ? zs[i] : unit.z;
        unit.aheadZ[unit.aheadCount] = fromZ + part * (toZ - fromZ);
        ++unit.aheadCount;
        left -= step;
        fromX = xs[i];
        fromY = ys[i];
        fromZ = toZ;
    }
}

// The planar distance from a point to the segment from a to b (to a where the two are one point)
inline float SegmentDistance(float ax, float ay, float bx, float by, float x, float y)
{
    double const dx = double(bx) - ax;
    double const dy = double(by) - ay;
    double const lengthSq = dx * dx + dy * dy;
    double const along =
        lengthSq > 0.0 ? std::clamp(((double(x) - ax) * dx + (double(y) - ay) * dy) / lengthSq, 0.0, 1.0) : 0.0;
    return static_cast<float>(std::hypot(ax + along * dx - x, ay + along * dy - y));
}

// The planar distance from a unit's ground to a point: an evading creature's home; a creature on a path along its
// route ahead (AW50), without one along the stretch its velocity walks in PATH_AHEAD_SECONDS; every other unit's
// place. A point behind a creature on a path measures from its place
inline float GroundDistance(Seen const& unit, float x, float y)
{
    if (unit.busy == Busy::Evading)
        return PlanarDistance(unit.homeX, unit.homeY, x, y);
    if (unit.busy == Busy::OnPath && unit.aheadCount > 0)
    {
        float distance = SegmentDistance(unit.x, unit.y, unit.aheadX[0], unit.aheadY[0], x, y);
        for (std::size_t i = 1; i < unit.aheadCount && i < PATH_AHEAD_POINTS; ++i)
            distance = std::min(distance, SegmentDistance(unit.aheadX[i - 1], unit.aheadY[i - 1], unit.aheadX[i],
                                                          unit.aheadY[i], x, y));
        return distance;
    }
    if (unit.busy != Busy::OnPath || (unit.moveX == 0.0f && unit.moveY == 0.0f))
        return PlanarDistance(unit.x, unit.y, x, y);
    double const dx = double(unit.moveX) * PATH_AHEAD_SECONDS;
    double const dy = double(unit.moveY) * PATH_AHEAD_SECONDS;
    double const along = ((double(x) - unit.x) * dx + (double(y) - unit.y) * dy) / (dx * dx + dy * dy);
    // A point behind it measures from its place, exactly as for a unit that stands
    if (along <= 0.0)
        return PlanarDistance(unit.x, unit.y, x, y);
    double const t = std::min(along, 1.0);
    return static_cast<float>(std::hypot(unit.x + t * dx - x, unit.y + t * dy - y));
}

// How many yards the point lies outside the unit's reach, measured against its estimate's disc (negative inside). AZ14:
// with the point's height `z` (deep water) the distance is the straight one in three dimensions, as the engine measures
inline float OverOf(Seen const& unit, float x, float y, float const* z = nullptr)
{
    float distance = GroundDistance(unit, x, y);
    if (z)
        distance = std::hypot(distance, (unit.busy == Busy::Evading ? unit.homeZ : unit.z) - *z);
    return std::max(0.0f, distance - unit.estimateRadius) - unit.reachYards;
}

// A mark per slot of a picture (AW56: the units JudgePoint skips)
using UnitMask = std::array<bool, PICTURE_SIZE>;

// How far from the bot the picture holds every creature: PICTURE_YARDS, or while enemies were left out the farthest
// kept enemy, since Admit keeps each side's nearest
inline float ViewYards(Picture const& picture)
{
    if (!picture.leftOut[static_cast<std::size_t>(Side::Enemy)])
        return PICTURE_YARDS;
    float farthest = 0.0f;
    for (std::size_t i = 0; i < picture.count; ++i)
        if (picture.units[i].side == Side::Enemy)
            farthest = std::max(farthest, DistanceToDisc(picture.units[i], picture.self.x, picture.self.y));
    return std::min(PICTURE_YARDS, farthest);
}

// Who reaches this point (§3.2): every counting unit whose over is at most POINT_MARGIN_YARDS. In view when the
// bot's distance to the point plus the larger of UNSEEN_REACH_YARDS and the largest counting reach plus the margin
// stays within what the picture covers (ViewYards).
// Its strengths (§3.8): `weight` of the units that reach it, `support` of the allies that stand by it.
// AW56: the slots `skip` marks (a retreat's chasers, §3.10 part 3) count for neither the reach nor the clearance; the
// view stays the whole picture's. AZ14: `z` is the point's height when the point or the bot is in deep water; with none
// a bot in deep water lends its own
inline PointAnswer JudgePoint(Picture const& picture, float x, float y, UnitMask const* skip = nullptr,
                              float const* z = nullptr)
{
    if (!z && picture.self.deepWater)
        z = &picture.self.z;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (!z && landInDepthMutant)
        z = &picture.self.z;
#endif
    PointAnswer answer;
    float nearestOver = 0.0f;
    float unseenReach = UNSEEN_REACH_YARDS;
    for (std::size_t i = 0; i < picture.count; ++i)
    {
        Seen const& unit = picture.units[i];
        if (StandsBy(unit, x, y))
            answer.support += StrengthOf(unit);
        if (!CountsForPoint(unit) || !InPlayersBand(unit, picture.self.z))
            continue;
        unseenReach = std::max(unseenReach, unit.reachYards);
        if (skip && (*skip)[i])
            continue;
        float const over = OverOf(unit, x, y, z);
        answer.clearance = std::min(answer.clearance, over);
        if (over > POINT_MARGIN_YARDS)
            continue;
        if (!answer.reaching || over < nearestOver || (over == nearestOver && unit.guid < answer.nearest))
        {
            nearestOver = over;
            answer.nearest = unit.guid;
        }
        answer.topLevelDiff = answer.reaching ? std::max(answer.topLevelDiff, unit.levelDiff) : unit.levelDiff;
        answer.topRank = answer.reaching ? std::max(answer.topRank, unit.rank) : unit.rank;
        answer.weight += StrengthOf(unit);
        ++answer.reaching;
        answer.players = static_cast<std::uint8_t>(answer.players + (unit.type == UnitType::Player ? 1 : 0));
    }
    answer.clear = answer.reaching == 0;
    answer.inView =
        PlanarDistance(picture.self.x, picture.self.y, x, y) + unseenReach + POINT_MARGIN_YARDS <= ViewYards(picture);
    return answer;
}

// A candidate of the search
struct Spot
{
    float x = 0.0f;
    float y = 0.0f;
};

// The search's candidates around a centre (§3.3): the centre, then rings every RING_STEP_YARDS out to the radius, ring
// k holding 6k points at even angles from angle 0; a ring that does not fit into `max` is left out whole. AW56: from
// ring `firstRing` on, the centre being ring 0 (the retreat's rings 5 to 7, §3.10 part 3)
inline std::size_t RingSpots(float centreX, float centreY, float radius, Spot* out, std::size_t max, int firstRing = 0)
{
    if (max == 0)
        return 0;
    std::size_t count = 0;
    if (firstRing <= 0)
        out[count++] = Spot{centreX, centreY};
    for (int k = std::max(1, firstRing); static_cast<float>(k) * RING_STEP_YARDS <= radius; ++k)
    {
        std::size_t const points = static_cast<std::size_t>(6 * k);
        if (count + points > max)
            break;
        float const yards = static_cast<float>(k) * RING_STEP_YARDS;
        for (std::size_t j = 0; j < points; ++j)
        {
            double const angle = 6.283185307179586 * static_cast<double>(j) / static_cast<double>(points);
            out[count++] = Spot{centreX + static_cast<float>(yards * std::cos(angle)),
                                centreY + static_cast<float>(yards * std::sin(angle))};
        }
    }
    return count;
}

// A candidate's walkable test: Unknown when it was not tested and no test was allowed
enum class Walk : std::uint8_t
{
    Unknown,
    Yes,
    No
};

// The answer of the caller's walkable test: whether a new test was made for it, and the ground's height there
struct WalkAnswer
{
    Walk walk = Walk::Unknown;
    bool tested = false;
    float z = 0.0f;
};

// Where within a disc nobody reaches
struct SafePoint
{
    bool found = false;  // a walkable candidate in view
    bool clear = false;  // and it is clear
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;           // from the walkable test
    std::int16_t index = -1;  // the winner's candidate index
    PointAnswer answer;
    std::uint32_t unseen = 0;    // candidates not in view
    std::uint32_t tests = 0;     // new walkable tests this call made
    bool outOfTests = false;     // the call stopped at a candidate it could not test; the next call goes on
    bool untestedClear = false;  // and that candidate is a clear one
    bool deep = false;           // AZ14: the candidates were judged at their own heights (deep water)
    // World PvP WP61, of the candidates in view: a player the bot keeps away from reaches one; and such players alone
    // keep one from being clear
    bool playerReaches = false;
    bool onlyPlayers = false;
};

// The search's order (§3.3): a clear candidate by the larger clearance capped at COMFORT_YARDS, else the least
// reached (AW50, Addendum 3: the lower weight, which the ghost's tests after the wait read; then fewer reaching, lower
// top level, larger clearance); then the nearer to `from`, then the lower index. WP61: before the weight the fewer
// players, for beside one the bot keeps away from it never rises
inline bool Safer(PointAnswer const& a, float aYards, std::size_t aIndex, PointAnswer const& b, float bYards,
                  std::size_t bIndex)
{
    if (a.clear != b.clear)
        return a.clear;
    if (a.clear)
    {
        float const aRoom = std::min(a.clearance, COMFORT_YARDS);
        float const bRoom = std::min(b.clearance, COMFORT_YARDS);
        if (aRoom != bRoom)
            return aRoom > bRoom;
    }
    else
    {
        if (a.players != b.players)
            return a.players < b.players;
        if (a.weight != b.weight)
            return a.weight < b.weight;
        if (a.reaching != b.reaching)
            return a.reaching < b.reaching;
        if (a.topLevelDiff != b.topLevelDiff)
            return a.topLevelDiff < b.topLevelDiff;
        if (a.clearance != b.clearance)
            return a.clearance > b.clearance;
    }
    if (aYards != bYards)
        return aYards < bYards;
    return aIndex < bIndex;
}

// The safe-point search (§3.3) over the given candidates (at most CANDIDATES_MAX): each judged by JudgePoint, one
// not in view never returned; `walkable(index, mayTest)` asked lazily in winning order until one passes, a new test
// allowed while fewer than `testsMax` were made; the first candidate it cannot answer ends the call (outOfTests)
template <typename Walkable>
SafePoint FindSafePoint(Picture const& picture, float fromX, float fromY, Spot const* candidates, std::size_t count,
                        Walkable&& walkable, std::uint32_t testsMax = WALK_TESTS_MAX, float const* heights = nullptr)
{
    SafePoint safe;
    safe.deep = heights != nullptr;
    count = std::min(count, CANDIDATES_MAX);
    std::array<PointAnswer, CANDIDATES_MAX> answers{};
    std::array<float, CANDIDATES_MAX> yards{};
    std::array<std::uint8_t, CANDIDATES_MAX> order{};
    std::size_t inView = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        answers[i] = JudgePoint(picture, candidates[i].x, candidates[i].y, nullptr, heights ? &heights[i] : nullptr);
        if (!answers[i].inView)
        {
            ++safe.unseen;
            continue;
        }
        safe.playerReaches = safe.playerReaches || answers[i].players > 0;
        safe.onlyPlayers = safe.onlyPlayers || (answers[i].players > 0 && answers[i].players == answers[i].reaching);
        yards[i] = PlanarDistance(fromX, fromY, candidates[i].x, candidates[i].y);
        order[inView++] = static_cast<std::uint8_t>(i);
    }
    std::sort(order.begin(), order.begin() + inView, [&answers, &yards](std::uint8_t a, std::uint8_t b)
              { return Safer(answers[a], yards[a], a, answers[b], yards[b], b); });
    for (std::size_t k = 0; k < inView; ++k)
    {
        std::size_t const i = order[k];
        WalkAnswer const walk = walkable(i, safe.tests < testsMax);
        if (walk.tested)
            ++safe.tests;
        if (walk.walk == Walk::Unknown)
        {
            safe.outOfTests = true;
            safe.untestedClear = answers[i].clear;
            break;
        }
        if (walk.walk == Walk::No)
            continue;
        safe.found = true;
        safe.clear = answers[i].clear;
        safe.x = candidates[i].x;
        safe.y = candidates[i].y;
        safe.z = walk.z;
        safe.index = static_cast<std::int16_t>(i);
        safe.answer = answers[i];
        break;
    }
    return safe;
}
}  // namespace AwarenessRules

#endif
