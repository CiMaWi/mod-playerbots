/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDEGROUPS_H
#define PLAYERBOTS_SIDEGROUPS_H

#include "SideTypes.h"

// Leaving together, and whether a group goes into a fight, holds it for time, or leaves it
namespace BgSide
{
constexpr float GROUP_GAP_SECONDS = 5.0f;  // between the first and the last to arrive
constexpr float WAVE_SECONDS = 30.0f;
constexpr float ARRIVING_SECONDS = 5.0f;
constexpr uint32_t VERDICT_MS = 5000;

// Whether one member of a group waits for those behind it. `arrivals` are the seconds each of the group still needs;
// `ownSeconds` is this member's. Who comes more than a wave later belongs to the next group.
inline bool WaitsForGroup(float ownSeconds, std::vector<float> const& arrivals, float waitedSeconds,
                          std::optional<float> turnsInSeconds)
{
    if (waitedSeconds >= WAVE_SECONDS)
        return false;
    float last = ownSeconds;
    for (float const seconds : arrivals)
        if (seconds - ownSeconds <= WAVE_SECONDS)
            last = std::max(last, seconds);
    if (last - ownSeconds <= GROUP_GAP_SECONDS)
        return false;
    // Too late with the last of them, still in time without: go
    return !turnsInSeconds || last < *turnsInSeconds;
}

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

struct Force
{
    float Health = 0.0f;  // the sum of shares, 1 for each at full health
    float Healers = 0.0f;
};

// A healer who is covered is worth more than one more attacker
inline float Strength(Force const& force)
{
    constexpr float healerExtra = 0.5f;
    return force.Health + healerExtra * std::min(force.Healers, force.Health);
}

enum class Purpose : uint8_t
{
    Fight,  // nothing but the fight itself
    Delay,  // time gained helps: a place's minute, relief on its way, our carrier getting away
    Room    // their flag room: its defenders come back while we fight
};

enum class Answer : uint8_t
{
    GoIn,
    HoldUp,  // fight on though it is lost, for the time
    Gather,  // wait outside for more
    Leave    // to the group or the next task
};

struct Verdict
{
    Answer Now = Answer::GoIn;
    uint32_t SinceMs = 0;
    bool Given = false;
};

namespace Detail
{
constexpr float ENTER_MARGIN = 0.0f;    // even is good enough to go in
constexpr float LEAVE_MARGIN = -0.75f;  // clearly fewer
constexpr float ROOM_MARGIN = 0.75f;    // the room needs one more than its defenders

inline Answer Judge(float ours, float theirs, Purpose purpose, Verdict const& before)
{
    if (theirs <= 0.0f)
        return Answer::GoIn;
    float const margin = ours - theirs;
    bool const wasIn = before.Given && before.Now == Answer::GoIn;
    if (purpose == Purpose::Room)
        return margin >= (wasIn ? LEAVE_MARGIN + ROOM_MARGIN : ROOM_MARGIN) ? Answer::GoIn : Answer::Gather;
    if (margin >= (wasIn ? LEAVE_MARGIN : ENTER_MARGIN))
        return Answer::GoIn;
    return purpose == Purpose::Delay ? Answer::HoldUp : Answer::Leave;
}
}  // namespace Detail

// `ours` counts those here and those who arrive within ARRIVING_SECONDS. An answer stands for VERDICT_MS.
inline Answer Decide(Verdict& verdict, Force const& ours, Force const& theirs, Purpose purpose, uint32_t nowMs)
{
    if (verdict.Given && nowMs - verdict.SinceMs < VERDICT_MS)
        return verdict.Now;
    Answer const answer = Detail::Judge(Strength(ours), Strength(theirs), purpose, verdict);
    if (!verdict.Given || answer != verdict.Now)
        verdict.SinceMs = nowMs;
    verdict.Now = answer;
    verdict.Given = true;
    return answer;
}
}  // namespace BgSide

#endif
