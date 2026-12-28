/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NATURALPATH_H
#define _PLAYERBOT_NATURALPATH_H

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "Define.h"
#include "PathStretches.h"

// A running bot's turn into an order (awareness INTERFACE.md §7, AV9b): pure, checked by
// tests/turn-curve-selftest.cpp.

constexpr float PATH_PI = 3.14159265358979323846f;
constexpr float PATH_MAX_DZ = 1.5f;  // the pieces of a turn end within this height of the straight order's end

struct PathVec
{
    float X = 0.0f;
    float Y = 0.0f;
    float Z = 0.0f;
};

inline float PathDistance2d(PathVec const& a, PathVec const& b) { return std::hypot(a.X - b.X, a.Y - b.Y); }

// A running bot's turn into an order (awareness INTERFACE.md §7, AV9b): the straight order from its place to `end`
// becomes TURN_POINTS points, so that the turn from its present heading is spread over the first yards. The first two
// pieces head a third and five sixths of the turn on, the last leads to the order's own end, a little beyond the whole
// turn for the yards the first two went aside. At any turn the bot turns at once by half of it at most
constexpr std::size_t TURN_POINTS = 4;
constexpr float TURN_PIECE_SHARE = 0.23f;     // each of the first two pieces, of the order's length: 0.8 of 3.5 yd
constexpr float TURN_PIECE_MIN_YARDS = 0.5f;  // shorter ones are lost in the move packet's grid of 0.25 yd
constexpr float TURN_MIN = PATH_PI / 9.0f;    // 20 degrees: the layer's next direction, 15 off, is no turn
constexpr float TURN_FIRST_SHARE = 1.0f / 3.0f;
constexpr float TURN_SECOND_SHARE = 5.0f / 6.0f;

#ifdef NATURAL_PATH_MUTANTS
// The selftest's wrong rules (tests/turn-curve-selftest.cpp); none of it exists outside the test's build
enum class TurnMutant : uint8
{
    None,
    AtOnce,        // the first piece heads for the end
    LongWayRound,  // the turn is not wrapped
    KeepsRefused,  // a piece the check refused stays
    LastUnasked,   // the piece to the end is not asked
    AnyFloor,      // the ground may end on another floor than the order's end
    NoCorners,     // a walked way's corners stay sharp
    CornersFar,    // a corner's turn takes its whole segment
    TakeoffRound,  // a corner at a stretch is rounded
    IndexStays     // the stretches keep the sharp way's indices
};

inline TurnMutant turnMutant = TurnMutant::None;
#endif

struct TurnPath
{
    std::array<PathVec, TURN_POINTS> Points{};  // the bot's place first, the order's end last
    std::size_t Count = 2;

    bool Curved() const { return Count > 2; }
};

// piece(from, to) is the game's check of one piece: the ground under it (it sets to.Z), and what else the straight
// order was asked. A piece that fails, a turn below TURN_MIN or an order too short for it: the straight order
template <typename Piece>
TurnPath PlanTurn(PathVec const& from, float heading, PathVec const& end, Piece&& piece)
{
    TurnPath straight;
    straight.Points[0] = from;
    straight.Points[1] = end;

    float const yards = PathDistance2d(from, end) * TURN_PIECE_SHARE;
    float turn = std::remainder(std::atan2(end.Y - from.Y, end.X - from.X) - heading, 2.0f * PATH_PI);
#ifdef NATURAL_PATH_MUTANTS
    if (turnMutant == TurnMutant::LongWayRound)
        turn = std::atan2(end.Y - from.Y, end.X - from.X) - heading;
#endif
    if (yards < TURN_PIECE_MIN_YARDS || std::fabs(turn) < TURN_MIN)
        return straight;

    TurnPath path;
    path.Count = TURN_POINTS;
    path.Points[0] = from;
    std::array<float, 2> shares{TURN_FIRST_SHARE, TURN_SECOND_SHARE};
#ifdef NATURAL_PATH_MUTANTS
    if (turnMutant == TurnMutant::AtOnce)
        shares[0] = 1.0f;
#endif
    for (std::size_t index = 1; index < TURN_POINTS; ++index)
    {
        PathVec const& last = path.Points[index - 1];
        PathVec to = end;
        if (index <= shares.size())
        {
            float const angle = heading + turn * shares[index - 1];
            to = PathVec{last.X + yards * std::cos(angle), last.Y + yards * std::sin(angle), last.Z};
        }
        bool passes = piece(last, to);
#ifdef NATURAL_PATH_MUTANTS
        passes = passes || turnMutant == TurnMutant::KeepsRefused ||
                 (turnMutant == TurnMutant::LastUnasked && index > shares.size());
#endif
        if (!passes)
            return straight;
        path.Points[index] = to;
    }

    // The pieces lead to the floor the straight order ends on
    bool sameFloor = std::fabs(path.Points.back().Z - end.Z) <= PATH_MAX_DZ;
#ifdef NATURAL_PATH_MUTANTS
    sameFloor = sameFloor || turnMutant == TurnMutant::AnyFloor;
#endif
    if (!sameFloor)
        return straight;
    path.Points.back() = end;
    return path;
}

// A walked way's corners (awareness INTERFACE.md §7, AV9c): the follower's way is the mesh search's points, sharp at
// every corner. At each point where it turns, and at its first from `heading` (a bot that runs), the planner spreads
// the turn over the first CORNER_YARDS of the next segment, on the outer side of the corner, which the obstacle that
// made the corner is not on. A piece that fails leaves that corner sharp. `rounded` counts the corners curved.
// `stretches` are the way's pieces that are not walked on floor (PathGenerator::GetStretches): no corner one of them
// touches is rounded, so a jump or a swim keeps its two places and the way between them, and their indices are moved to
// the rounded way's
constexpr float CORNER_YARDS = 3.5f;       // a turn's order, as long as the layer's
constexpr float CORNER_REST_YARDS = 0.5f;  // a shorter rest of a segment is the turn's own

template <typename Piece>
std::vector<PathVec> RoundCorners(std::vector<PathVec> const& way, std::optional<float> heading, Piece&& piece,
                                  std::size_t& rounded, Acore::PathStretches::Stretches& stretches)
{
    rounded = 0;
    if (way.size() < 2)
        return way;

    std::vector<PathVec> out;
    out.reserve(way.size() * 2);
    out.push_back(way.front());
    for (std::size_t next = 1; next < way.size(); ++next)
    {
        PathVec const from = out.back();
        PathVec const& to = way[next];
        float const yards = PathDistance2d(from, to);
        std::optional<float> incoming = heading;
        if (out.size() > 1)
        {
            PathVec const& before = out[out.size() - 2];
            incoming = std::atan2(from.Y - before.Y, from.X - before.X);
        }
        // the stretches count the points put in so far: the corner is out's last point, `to` the one after it
        std::uint32_t const at = std::uint32_t(out.size());
        bool sharp = Acore::PathStretches::Touches(stretches, at - 1);
#ifdef NATURAL_PATH_MUTANTS
        sharp = sharp && turnMutant != TurnMutant::TakeoffRound;
#endif
        if (sharp)
            incoming.reset();
#ifdef NATURAL_PATH_MUTANTS
        if (turnMutant == TurnMutant::NoCorners)
            incoming.reset();
#endif
        if (incoming)
        {
            float reach = CORNER_YARDS;
#ifdef NATURAL_PATH_MUTANTS
            if (turnMutant == TurnMutant::CornersFar)
                reach = yards;
#endif
            PathVec end = to;
            if (yards - reach >= CORNER_REST_YARDS)
            {
                float const share = reach / yards;
                end = PathVec{from.X + (to.X - from.X) * share, from.Y + (to.Y - from.Y) * share,
                              from.Z + (to.Z - from.Z) * share};
            }
            TurnPath const turn = PlanTurn(from, *incoming, end, piece);
            if (turn.Curved())
            {
                ++rounded;
                out.insert(out.end(), turn.Points.begin() + 1, turn.Points.begin() + turn.Count);
                if (end.X == to.X && end.Y == to.Y)
                    out.pop_back();  // the turn ends at `to`
                std::uint32_t added = std::uint32_t(out.size()) - at;
#ifdef NATURAL_PATH_MUTANTS
                if (turnMutant == TurnMutant::IndexStays)
                    added = 0;
#endif
                Acore::PathStretches::InsertPoints(stretches, at, added);
            }
        }
        out.push_back(to);
    }
    return out;
}

#endif
