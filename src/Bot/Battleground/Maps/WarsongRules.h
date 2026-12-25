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
constexpr uint32_t SPOT_LEAST_MS = 12000;  // at one spot, before the carrier leaves it again
constexpr float RETURN_REACH = 10.0f;      // who is this near a dropped flag returns it now
constexpr float RETURN_SPARE_SECONDS = 2.0f;

// `bothOutMs`: how long both flags have been away from their stands, nothing when one is at home
inline bool Presses(MapRules const& rules, std::optional<uint32_t> bothOutMs, Aim const& aim)
{
    return bothOutMs && aim.Kind != AimKind::KeepLead &&
           (*bothOutMs >= rules.PressMinutes * 60u * 1000u || aim.Kind == AimKind::MustScore);
}

// With both flags out three stay together with ours and the others go together after theirs. Who presses leaves one
// with the carrier; who keeps a lead leaves four.
inline MapRules WarsongRulesFor(MapRules rules, std::optional<uint32_t> bothOutMs, Aim const& aim, size_t hands)
{
    if (!bothOutMs)
        return rules;
    rules.BothOut = true;
    rules.Escorts = rules.EscortsBothOut;
    if (Presses(rules, bothOutMs, aim))
        rules.Escorts = rules.EscortsPressing;
    else if (aim.Kind == AimKind::KeepLead && hands >= rules.SmallSide)
        rules.Escorts = rules.EscortsKeeping;
    return rules;
}

// Who presses goes into their room when even, else only with one more than its defenders
inline Purpose RoomPurpose(MapRules const& rules, std::optional<uint32_t> bothOutMs, Aim const& aim)
{
    return Presses(rules, bothOutMs, aim) ? Purpose::Fight : Purpose::Room;
}

// Which of the hiding places the carrier uses
struct CarrierSpot
{
    size_t Index = 0;
    uint32_t SinceMs = 0;
};

struct Spot
{
    Point At;
    float Z = 0.0f;
};

// Off the ledge and not yet down: nobody can stand there, a jump was broken off
inline bool HangsBetween(Spot const& ledge, Spot const& landing, Spot const& at)
{
    constexpr float stepped = 1.5f;
    constexpr float beside = 2.0f;
    return at.Z < ledge.Z - stepped && at.Z > landing.Z + stepped &&
           Straight(ledge.At, at.At) + Straight(at.At, landing.At) < Straight(ledge.At, landing.At) + beside;
}

constexpr float CHASE_YARDS = 40.0f;

// Who is around a carrier on its way
struct Chase
{
    int Enemies = 0;
    int Mates = 0;
    float OwnHealth = 100.0f;
    float EnemyHealth = 100.0f;  // of the last one counted
    float HomeYards = 0.0f;      // that are left
    bool IsHit = false;          // the enemy is after the carrier
};

// A carrier does not outrun one who hits it from behind: alone with that one and healthy enough it fights, unless it is
// nearly there. `before`: it does already, and goes on until it is losing
inline bool Turns(Chase const& chase, bool before)
{
    constexpr float nearlyThere = 80.0f;
    constexpr float least = 50.0f;
    constexpr float leastInFight = 25.0f;
    constexpr float behind = 25.0f;  // percent of health the enemy may have more
    if (chase.Enemies != 1 || chase.Mates || !chase.IsHit)
        return false;

    if (before)
        return chase.OwnHealth >= leastInFight || chase.OwnHealth >= chase.EnemyHealth;

    return chase.HomeYards > nearlyThere && chase.OwnHealth >= least && chase.OwnHealth + behind >= chase.EnemyHealth;
}

constexpr float COMPANY_YARDS = 25.0f;
constexpr float BEHIND_YARDS = 90.0f;

// Who could go with the carrier
struct Company
{
    int With = 0;     // mates within COMPANY_YARDS
    int Behind = 0;   // more of them within BEHIND_YARDS
    int Hunters = 0;  // enemies who are after the carrier
    float HomeYards = 0.0f;
    uint32_t WaitedMs = 0;  // on this trip
};

// How long a carrier has waited on one trip, of all its stops together
class WaitClock
{
public:
    void Start() { *this = {}; }

    uint32_t WaitedMs(uint32_t nowMs)
    {
        if (_since)
            _waitedMs += nowMs - *_since;
        _since.reset();
        return _waitedMs;
    }

    void Wait(uint32_t nowMs) { _since = nowMs; }
    void GoOn() { _since.reset(); }

private:
    uint32_t _waitedMs = 0;
    std::optional<uint32_t> _since;  // none: it does not wait
};

// A carrier that runs ahead of its own people meets the next enemies alone. While nobody is after it, it gives them
// time
inline bool WaitsForCompany(Company const& company, uint32_t mostMs)
{
    constexpr int wanted = 2;
    constexpr float nearlyThere = 150.0f;
    return company.With < wanted && company.With + company.Behind >= wanted && !company.Hunters &&
           company.HomeYards > nearlyThere && company.WaitedMs < mostMs;
}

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
