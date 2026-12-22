/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WARSONGRULES_H
#define PLAYERBOTS_WARSONGRULES_H

#include <span>

#include "SideGroups.h"
#include "SideTasks.h"

// Warsong's own situations: both flags out, where the carrier waits, and the end of the match. Free of game types
// (tests/bg-warsong-selftest.cpp).
namespace BgSide
{
constexpr uint32_t PRESS_FROM_MS = 8 * 60 * 1000;  // at ten minutes a carrier begins to take more damage
constexpr uint32_t SPOT_LEAST_MS = 12000;          // at one spot, before the carrier leaves it again
constexpr float RETURN_REACH = 10.0f;              // who is this near a dropped flag returns it now
constexpr float RETURN_SPARE_SECONDS = 2.0f;

// `bothOutMs`: how long both flags have been away from their stands, nothing when one is at home
inline bool Presses(std::optional<uint32_t> bothOutMs, Aim const& aim)
{
    return bothOutMs && aim.Kind != AimKind::KeepLead &&
           (*bothOutMs >= PRESS_FROM_MS || aim.Kind == AimKind::MustScore);
}

// With both flags out three stay together with ours and the others go together after theirs. Who presses leaves one
// with the carrier; who keeps a lead leaves four.
inline MapRules WarsongRulesFor(MapRules rules, std::optional<uint32_t> bothOutMs, Aim const& aim, size_t hands)
{
    constexpr uint8_t pressing = 1;
    constexpr uint8_t keeping = 4;
    if (!bothOutMs)
        return rules;
    rules.BothOut = true;
    if (Presses(bothOutMs, aim))
        rules.Escorts = pressing;
    else if (aim.Kind == AimKind::KeepLead && hands >= rules.SmallSide)
        rules.Escorts = keeping;
    return rules;
}

// Who presses goes into their room when even, else only with one more than its defenders
inline Purpose RoomPurpose(std::optional<uint32_t> bothOutMs, Aim const& aim)
{
    return Presses(bothOutMs, aim) ? Purpose::Fight : Purpose::Room;
}

// Which of the hiding places the carrier uses
struct CarrierSpot
{
    size_t Index = 0;
    uint32_t SinceMs = 0;
};

// Whether the carrier can bring the flag in now, or our own flag is home by the time the carrier is there
inline bool ScoresSoon(SideState const& state, Flag const& ours, Point const& carrier)
{
    if (ours.State == FlagState::Home)
        return true;
    if (ours.State != FlagState::Dropped)
        return false;
    bool const atIt = std::any_of(state.Members.begin(), state.Members.end(), [&](Member const& member)
                                  { return member.Alive && Straight(member.At, ours.At) <= RETURN_REACH; });
    float const liesFor = ours.ReturnsAtMs > state.NowMs ? (ours.ReturnsAtMs - state.NowMs) / SECOND_MS : 0.0f;
    return atIt || liesFor <= Straight(carrier, state.Home) / RUN_SPEED + RETURN_SPARE_SECONDS;
}

// Where our carrier goes: to the stand when that scores, else to a hiding place, and on to another when more enemies
// have found it than its own people can bear, if fewer are known there
inline Point CarryTo(SideState const& state, Flag const& ours, Flag const& theirs, std::span<Point const> spots,
                     CarrierSpot& spot)
{
    if (ScoresSoon(state, ours, theirs.At))
        return state.Home;
    int const friends =
        static_cast<int>(std::count_if(state.Members.begin(), state.Members.end(), [&](Member const& member)
                                       { return member.Alive && Straight(member.At, theirs.At) <= AT_PLACE; }));
    if (Straight(theirs.At, spots[spot.Index]) > RETURN_REACH)
        spot.SinceMs = 0;
    else if (!spot.SinceMs)
        spot.SinceMs = state.NowMs;
    if (!spot.SinceMs || state.Enemies(theirs.At).Number <= friends || state.NowMs - spot.SinceMs < SPOT_LEAST_MS)
        return spots[spot.Index];

    size_t best = spot.Index;
    for (size_t i = 0; i < spots.size(); ++i)
        if (state.EnemiesClose(spots[i]).Number < state.EnemiesClose(spots[best]).Number)
            best = i;
    if (best != spot.Index)
        spot = {best, 0};
    return spots[spot.Index];
}
}  // namespace BgSide

#endif
