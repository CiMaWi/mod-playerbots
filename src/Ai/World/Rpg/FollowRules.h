/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FOLLOWRULES_H
#define _PLAYERBOT_FOLLOWRULES_H

#include <cstdint>

// How a follower reaches its master (pathing PA169 design §3 case 2, PA.53; PA170). Near, the core's follow generator
// walks the corner search's way. With no way within the follow search's bound, the follow code holds a trip to the
// master's spot (a taxi master's: its flight's end), asked at once and dropped once a near way exists again; it is
// asked again when the master's spot moved away from the trip's end. Pure and O(1): the near search and the trip are
// the caller's (NewRpgInternal::FollowFarStep)
namespace FollowFar
{
constexpr float BOUND_YARDS = 200.0f;      // the follow search's straight bound (core SearchBound.h): beyond, no way
constexpr float REASK_YARDS = 30.0f;       // the goal moved this far from the trip's end: the trip is asked again
constexpr float APART_YARDS = 5.0f;        // a standing follower this far beyond its formation distance stopped short
constexpr std::uint32_t SEARCH_MS = 2000;  // the near search's cadence while it decides the switch

enum class Act : std::uint8_t
{
    Near,    // the follow generator moves the bot (a held trip has ended)
    Search,  // one bounded near search decides (AfterSearch)
    Begin,   // a trip to the goal is asked
    Step,    // the held trip steps
    Reask,   // the held trip ends and a trip to the new goal is asked
    Stand    // nothing moves the bot: a taxi master lands nearby, or the record of failed attempts refuses the goal
};

struct View
{
    bool held = false;       // the follow code holds a trip
    bool onFoot = false;     // its bot walks (no vessel, flight, passenger motion or route under way): it may end now
    bool flight = false;     // the master is on a taxi flight: the goal is the flight's end, never the generator's
    bool refused = false;    // the record of failed attempts refuses the goal
    bool standing = false;   // the follow generator stands apart from the formation's place (its no-way stop)
    bool searchDue = false;  // SEARCH_MS since the last near search
    float straight = 0.0f;   // the bot to the goal, on the map
    float moved = 0.0f;      // a held trip's end to the goal
};

constexpr Act Decide(View const& v)
{
    if (v.held)
    {
        if (v.moved > REASK_YARDS && v.onFoot)
            return v.refused ? Act::Near : Act::Reask;
        if (!v.flight && v.onFoot && v.straight < BOUND_YARDS && v.searchDue)
            return Act::Search;
        return Act::Step;
    }
    if (v.flight)
        return v.refused || v.straight <= REASK_YARDS ? Act::Stand : Act::Begin;
    if (v.straight >= BOUND_YARDS)
        return v.refused ? Act::Stand : Act::Begin;
    if (v.refused)
        return Act::Near;
    return v.standing && v.searchDue ? Act::Search : Act::Near;
}

// The near search's answer: a way hands the bot to the generator (a held trip is dropped), none asks or keeps the trip
constexpr Act AfterSearch(bool held, bool way) { return way ? Act::Near : (held ? Act::Step : Act::Begin); }

// The follow code's memory per bot (BotTravel::FollowMemo)
struct Memo
{
    std::uint32_t searchMs = 0;  // the last near search (SEARCH_MS)
};

namespace Proof
{
constexpr View Far()
{
    View v;
    v.straight = 300.0f;
    return v;
}
constexpr View StandingApart(bool due)
{
    View v;
    v.straight = 60.0f;
    v.standing = true;
    v.searchDue = due;
    return v;
}
constexpr View Held(float straight, float moved, bool onFoot, bool due)
{
    View v;
    v.held = true;
    v.straight = straight;
    v.moved = moved;
    v.onFoot = onFoot;
    v.searchDue = due;
    return v;
}
constexpr View Flight(float straight)
{
    View v;
    v.flight = true;
    v.straight = straight;
    return v;
}
constexpr View Refused(View v)
{
    v.refused = true;
    return v;
}
}  // namespace Proof

static_assert(Decide(Proof::Far()) == Act::Begin, "beyond the bound a trip is asked at once");
static_assert(Decide(Proof::Refused(Proof::Far())) == Act::Stand, "a refused goal asks no trip");
static_assert(Decide(Proof::StandingApart(true)) == Act::Search && Decide(Proof::StandingApart(false)) == Act::Near,
              "the generator's no-way stop is searched once per cadence");
static_assert(AfterSearch(false, false) == Act::Begin && AfterSearch(false, true) == Act::Near,
              "no near way: a trip at once; a way: the generator");
static_assert(Decide(View{}) == Act::Near, "a follower beside its master is the generator's");
static_assert(Decide(Proof::Held(150.0f, 0.0f, true, true)) == Act::Search && AfterSearch(true, true) == Act::Near,
              "a held trip is dropped once a near way exists");
static_assert(Decide(Proof::Held(150.0f, 0.0f, false, true)) == Act::Step, "a trip aboard or flying is not dropped");
static_assert(Decide(Proof::Held(300.0f, 0.0f, true, true)) == Act::Step, "beyond the bound the trip steps");
static_assert(Decide(Proof::Held(300.0f, 40.0f, true, false)) == Act::Reask, "a master gone far is asked again");
static_assert(Decide(Proof::Held(300.0f, 40.0f, false, false)) == Act::Step, "aboard, the ride goes on first");
static_assert(Decide(Proof::Flight(500.0f)) == Act::Begin && Decide(Proof::Flight(20.0f)) == Act::Stand,
              "a taxi master: a trip to its flight's end");
}  // namespace FollowFar

#endif
