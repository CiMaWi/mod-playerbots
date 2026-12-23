/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_OBJECTIVESTATERULES_H
#define _PLAYERBOT_OBJECTIVESTATERULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "ObjectiveTable.h"

// What a player in the zone sees of an objective area (outdoor-pvp-objectives WOP11, plan section 3.1), read from the
// world states the game sends to a client that enters the zone. Game-free. A fact the game does not show stays empty:
// a bot knows no more than a player there. tests/objective-state-selftest.cpp checks it.
namespace Objectives
{
// One world state as the packet carries it
struct WorldStatePair
{
    std::int32_t id;
    std::int32_t value;
};

constexpr std::size_t MAX_POINTS = 5;

struct PointState
{
    // Who owns it (SIDE_NEUTRAL: no one); empty: not shown
    std::optional<std::uint8_t> owner;
    // The side taking neutral ground; empty: no one, or not shown
    std::optional<std::uint8_t> takenBy;

    bool operator==(PointState const&) const = default;
};

// The map's sign at a roost: whose it is, or whose neutral one; None: no sign
enum class Roost : std::uint8_t
{
    None,
    NeutralHorde,
    NeutralAlliance,
    Horde,
    Alliance
};

struct AreaState
{
    std::array<PointState, MAX_POINTS> points{};
    // Terokkar: no point can be taken from the owner while it is locked; the minutes the banner shows
    bool locked{false};
    std::uint32_t lockMinutes{0};
    // Silithus: what each side has delivered, of how much
    std::array<std::uint32_t, SIDES> scores{};
    std::uint32_t scoreTarget{0};
    // Halaa: the guards the banner counts; empty: no side holds the town. The map's sign at each roost (north, south,
    // west, east)
    std::optional<std::uint32_t> guardsLeft;
    std::array<Roost, 4> roosts{};
    // Zangarmarsh: who owns the graveyard, and the side that holds both points
    std::optional<std::uint8_t> graveyard;
    std::optional<std::uint8_t> holdsBoth;

    bool operator==(AreaState const&) const = default;
};

// The sign of a roost `side` can fly from, and of one it can build
constexpr Roost ReadyRoost(std::uint8_t side) { return side == SIDE_ALLIANCE ? Roost::Alliance : Roost::Horde; }
constexpr Roost RuinedRoost(std::uint8_t side)
{
    return side == SIDE_ALLIANCE ? Roost::NeutralAlliance : Roost::NeutralHorde;
}

// `side` holds the town and the other side can fly against it
inline bool RoostThreatens(AreaState const& state, std::uint8_t side)
{
    return state.points[0].owner == side && std::ranges::count(state.roosts, ReadyRoost(1 - side)) != 0;
}

// A Plant area's side may fetch its standard: it holds both points and not the graveyard
inline bool StandardDue(AreaState const& state, std::uint8_t side)
{
    return state.holdsBoth == side && state.graveyard && *state.graveyard != side;
}

namespace StateIds
{
constexpr std::int32_t SCORE_ALLIANCE = 2313;
constexpr std::int32_t SCORE_HORDE = 2314;
constexpr std::int32_t SCORE_TARGET = 2317;
constexpr std::int32_t LOCKED_NEUTRAL = 2508;
constexpr std::int32_t LOCKED_ALLIANCE = 2767;
constexpr std::int32_t LOCKED_HORDE = 2768;
constexpr std::int32_t LOCK_HOURS = 2509;
constexpr std::int32_t LOCK_MINUTES_ONES = 2510;
constexpr std::int32_t LOCK_MINUTES_TENS = 2512;
constexpr std::int32_t GUARDS_LEFT = 2491;
constexpr std::int32_t GUARDS_ALLIANCE = 2502;
constexpr std::int32_t GUARDS_HORDE = 2503;
// Per roost (north, south, west, east) the ids of Roost's signs in its order
constexpr std::int32_t ROOSTS[4][4] = {
    {2762, 2662, 2663, 2664}, {2760, 2670, 2668, 2669}, {2761, 2667, 2665, 2666}, {2763, 2659, 2660, 2661}};
constexpr std::int32_t GRAVEYARD_NEUTRAL = 2647;
constexpr std::int32_t GRAVEYARD_ALLIANCE = 2648;
constexpr std::int32_t GRAVEYARD_HORDE = 2649;
constexpr std::int32_t BOTH_ALLIANCE = 2655;
constexpr std::int32_t BOTH_HORDE = 2658;
}  // namespace StateIds

namespace Detail
{
// What the client holds of an id after the packet: the last value sent; 0 for one that was not
inline std::int32_t Shown(std::span<WorldStatePair const> pairs, std::int32_t id)
{
    if (!id)
        return 0;
    for (std::size_t at = pairs.size(); at-- > 0;)
        if (pairs[at].id == id)
            return pairs[at].value;
    return 0;
}

inline std::uint32_t Count(std::span<WorldStatePair const> pairs, std::int32_t id)
{
    return static_cast<std::uint32_t>(std::max(Shown(pairs, id), 0));
}

inline std::optional<std::uint8_t> SideShown(std::span<WorldStatePair const> pairs, std::int32_t neutral,
                                             std::int32_t alliance, std::int32_t horde)
{
    if (Shown(pairs, alliance))
        return SIDE_ALLIANCE;
    if (Shown(pairs, horde))
        return SIDE_HORDE;
    if (Shown(pairs, neutral))
        return SIDE_NEUTRAL;
    return std::nullopt;
}
}  // namespace Detail

// The area's state from the packet of a client that enters its zone. Unknown ids are passed over; an empty packet
// shows nothing
inline AreaState Decode(AreaRow const& row, std::span<WorldStatePair const> pairs)
{
    AreaState state;
    for (std::size_t at = 0; at < row.points.size() && at < MAX_POINTS; ++at)
    {
        PointStates const& ids = row.points[at].states;
        PointState& point = state.points[at];
        if (Detail::Shown(pairs, ids.allianceTakes))
            point = {SIDE_NEUTRAL, SIDE_ALLIANCE};
        else if (Detail::Shown(pairs, ids.hordeTakes))
            point = {SIDE_NEUTRAL, SIDE_HORDE};
        else
            point.owner = Detail::SideShown(pairs, ids.neutral, ids.alliance, ids.horde);
    }
    switch (row.area)
    {
        case Area::Silithus:
            state.scores = {Detail::Count(pairs, StateIds::SCORE_ALLIANCE),
                            Detail::Count(pairs, StateIds::SCORE_HORDE)};
            state.scoreTarget = Detail::Count(pairs, StateIds::SCORE_TARGET);
            break;
        case Area::TerokkarForest:
            state.locked = Detail::Shown(pairs, StateIds::LOCKED_NEUTRAL) ||
                           Detail::Shown(pairs, StateIds::LOCKED_ALLIANCE) ||
                           Detail::Shown(pairs, StateIds::LOCKED_HORDE);
            if (state.locked)
                state.lockMinutes = 60 * Detail::Count(pairs, StateIds::LOCK_HOURS) +
                                    10 * Detail::Count(pairs, StateIds::LOCK_MINUTES_TENS) +
                                    Detail::Count(pairs, StateIds::LOCK_MINUTES_ONES);
            break;
        case Area::Halaa:
            if (Detail::Shown(pairs, StateIds::GUARDS_ALLIANCE) || Detail::Shown(pairs, StateIds::GUARDS_HORDE))
                state.guardsLeft = Detail::Count(pairs, StateIds::GUARDS_LEFT);
            for (std::size_t roost = 0; roost < state.roosts.size(); ++roost)
                for (std::size_t sign = 0; sign < 4; ++sign)
                    if (Detail::Shown(pairs, StateIds::ROOSTS[roost][sign]))
                        state.roosts[roost] = static_cast<Roost>(sign + 1);
            break;
        case Area::Zangarmarsh:
            state.graveyard = Detail::SideShown(pairs, StateIds::GRAVEYARD_NEUTRAL, StateIds::GRAVEYARD_ALLIANCE,
                                                StateIds::GRAVEYARD_HORDE);
            state.holdsBoth = Detail::SideShown(pairs, 0, StateIds::BOTH_ALLIANCE, StateIds::BOTH_HORDE);
            break;
        default:
            break;
    }
    return state;
}

// The bar of a point as the client draws it inside the radius: 0 all horde, 100 all alliance (the scripts' own phase)
inline std::uint32_t BarOf(float value, float maxValue)
{
    if (!(maxValue > 0.0f))
        return 50;
    return static_cast<std::uint32_t>(
        std::clamp(std::ceil((value + maxValue) / (2.0f * maxValue) * 100.0f), 0.0f, 100.0f));
}

// The owner by a point's raw value, as the core decides it (OPvPCapturePoint::Update): past the neutral band
inline std::uint8_t OwnerOf(float value, float neutralValue)
{
    return value > neutralValue ? SIDE_ALLIANCE : value < -neutralValue ? SIDE_HORDE : SIDE_NEUTRAL;
}

// A town with guards changes hands only at the bar's end (OPvPCapturePointNA::Update): short of it nobody has it
inline std::uint8_t TownOwnerOf(float value, float maxValue)
{
    return maxValue <= 0.0f     ? SIDE_NEUTRAL
           : value >= maxValue  ? SIDE_ALLIANCE
           : value <= -maxValue ? SIDE_HORDE
                                : SIDE_NEUTRAL;
}

// Whether a bot of `side` has something to do at a point it knows this of: take it, or defend it while the other side
// is taking neutral ground there. A point whose state is not known counts as one
inline bool HasWork(PointState const& point, std::uint8_t side) { return !point.owner || *point.owner != side; }
}  // namespace Objectives

#endif
