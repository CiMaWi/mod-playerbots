/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FOLLOWRULES_H
#define _PLAYERBOT_FOLLOWRULES_H

#include <cmath>
#include <cstdint>
#include <string_view>

// How a follower reaches its master (pathing PA169 design §3 case 2, PA.53; PA170). Near, the core's follow generator
// walks the corner search's way. With no way within the follow search's bound, the follow code holds a trip to the
// master's spot (a taxi master's: its flight's end), asked at once and dropped once a near way exists again; it is
// asked again when the master's spot moved away from the trip's end. Pure and O(1): the near search and the trip are
// the caller's (NewRpgInternal::FollowFarStep).
// Rule (a) (PA169 design §4, PA.53): the follower follows its master's floor, not its body. A master with no floor
// place (a jump, a fall, a dive) is followed to the floor round it (a hold); a goal no trip reaches is waited for where
// the master was lost (a wait: no timer, one row per episode). A master on another map: a continent's by a trip, an
// instance's by a wait
namespace FollowFar
{
constexpr float BOUND_YARDS = 200.0f;        // the follow search's straight bound (core SearchBound.h): beyond, no way
constexpr float REASK_YARDS = 30.0f;         // the goal moved this far from the trip's end: the trip is asked again
constexpr float APART_YARDS = 5.0f;          // a standing follower this far beyond its formation distance stopped short
constexpr std::uint32_t SEARCH_MS = 2000;    // the near search's cadence while it decides the switch
constexpr float LEAVE_YARDS = 30.0f;         // a wait ends when the master's spot or the bot (a summon) moved this far
constexpr float REGION_YARDS = 30.0f;        // the floor round a master off the floor: the annulus's outer bound
constexpr float REGION_BAND_YARDS = 100.0f;  // and its height band, open both ways (the height price picks)
constexpr float RESEARCH_YARDS = 5.0f;       // a floor hold ends (and is searched again) once the master moved this far
constexpr std::uint32_t FLOOR_MS = 1000;     // the master's floor test's cadence (the last floor point's sampling)
constexpr std::uint32_t POSE_MS = 1000;      // a player master's stop search's cadence (rule (b) step 1)
constexpr float ELSEWHERE_YARDS = 100000.0f;  // a goal on another map: beyond every bound
constexpr float JUMP_YARDS = 30.0f;           // a jump after the master is asked this near (the near move's reach)
constexpr float JUMP_AGAIN_YARDS = 1.0f;      // and again from a spot, to a spot, once one of them moved this far

enum class Act : std::uint8_t
{
    Near,    // the follow generator moves the bot (a held trip has ended)
    Search,  // one bounded near search decides (AfterSearch)
    Begin,   // a trip to the goal is asked
    Step,    // the held trip steps
    Reask,   // the held trip ends and a trip to the new goal is asked
    Stand,   // nothing moves the bot: a taxi master lands nearby
    Wait     // the bot waits where it lost its master (rule (a) step 4): no trip reaches the goal, or the record of
             // failed attempts refuses it
};

// Why a follower waits (its row's reason). None: no wait (a floor hold round a master off the floor)
enum class WaitCause : std::uint8_t
{
    None,
    OffFloor,  // the master has no floor place and no trip reaches it
    Apart,     // the master stands on a floor no way joins to the bot's and no trip reaches it
    NoRoute,   // no trip reaches the master, or the record of failed attempts refuses its spot
    Instance   // the master is inside an instance, a battleground or an arena: no trip is asked
};

constexpr char const* CauseWord(WaitCause cause)
{
    switch (cause)
    {
        case WaitCause::OffFloor:
            return "off_floor";
        case WaitCause::Apart:
            return "apart";
        case WaitCause::NoRoute:
            return "no_route";
        case WaitCause::Instance:
            return "instance";
        default:
            return "none";
    }
}

constexpr WaitCause CauseOf(bool masterOff, bool apart)
{
    return masterOff ? WaitCause::OffFloor : (apart ? WaitCause::Apart : WaitCause::NoRoute);
}

// Whether a hold ends: a floor hold (None) or an off-floor wait once the master stands on a floor again; a floor hold
// once the master moved RESEARCH_YARDS (its floor is searched again), a wait once it moved LEAVE_YARDS; either once a
// way joins them again (the master walked back) or the bot was moved off (a summon). No timer
constexpr bool HoldEnds(WaitCause cause, bool masterOff, float masterMoved, float botMoved, bool joined)
{
    bool const floorBack = (cause == WaitCause::None || cause == WaitCause::OffFloor) && !masterOff;
    float const reach = cause == WaitCause::None ? RESEARCH_YARDS : LEAVE_YARDS;
    return floorBack || joined || masterMoved > reach || botMoved > LEAVE_YARDS;
}

struct View
{
    bool held = false;       // the follow code holds a trip
    bool onFoot = false;     // its bot walks (no vessel, flight, passenger motion or route under way): it may end now
    bool flight = false;     // the master is on a taxi flight: the goal is the flight's end, never the generator's
    bool riding = false;     // the master is aboard a vessel: beyond the bound its place is no goal
    bool refused = false;    // the record of failed attempts refuses the goal
    bool standing = false;   // the follow generator stands apart from the formation's place, height counted (its no-way
                             // stop; a master below a ledge is apart though it stands a few yards off on the map)
    bool searchDue = false;  // SEARCH_MS since the last near search
    bool nodes = true;       // the bot's map has travel nodes (or the graph still loads): without, no trip begins
    float straight = 0.0f;   // the bot to the goal, on the map
    float moved = 0.0f;      // a held trip's end to the goal
};

constexpr Act Decide(View const& v)
{
    // A master that rides far off is no goal: its place is a car in a tunnel or a ship at sea, and each tick another
    // one. The bot stands (a held trip goes on to its end) and asks the trip once the master has stepped off
    if (v.riding && v.straight >= BOUND_YARDS)
        return v.held ? Act::Step : Act::Stand;
    if (v.held)
    {
        if (v.moved > REASK_YARDS && v.onFoot)
            return v.refused ? Act::Near : (v.nodes ? Act::Reask : Act::Step);
        if (!v.flight && v.onFoot && v.straight < BOUND_YARDS && v.searchDue)
            return Act::Search;
        return Act::Step;
    }
    if (v.flight)
    {
        if (v.refused || v.straight <= REASK_YARDS)
            return Act::Stand;
        return v.nodes ? Act::Begin : Act::Wait;
    }
    if (v.straight >= BOUND_YARDS)
        return v.refused || !v.nodes ? Act::Wait : Act::Begin;
    if (v.refused)
        return v.standing ? Act::Wait : Act::Near;  // a refused goal the generator stops short of: the bot waits
    return v.standing && v.searchDue ? Act::Search : Act::Near;
}

// A follow trip's end that says no trip reaches the master (rule (a) step 4): the trip is asked at once and its route
// searched later, so its failure comes back as the trip's end word (TripEnd::word, bare)
constexpr bool NoTripReaches(std::string_view word)
{
    return word == "no_route" || word == "no_start" || word == "shut_in";
}

// The near search's answer: a way hands the bot to the generator (a held trip is dropped), none keeps the trip, asks
// one, or (on a map without a travel node, where none can begin) waits
constexpr Act AfterSearch(bool held, bool way, bool nodes = true)
{
    if (way)
        return Act::Near;
    if (held)
        return Act::Step;
    return nodes ? Act::Begin : Act::Wait;
}

// A spot on a map (set: one was seen)
struct Spot
{
    std::uint32_t map = 0;
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    bool set = false;
};

// The follow code's memory per bot (BotTravel::FollowMemo)
struct Memo
{
    std::uint32_t searchMs = 0;  // the last near search (SEARCH_MS)
    std::uint32_t floorMs = 0;   // the last floor test of the master (FLOOR_MS)
    bool masterOff = false;      // at that test the master had no floor place
    Spot lastFloor;         // the master's last spot with a floor place: the take-off of a jump, the edge of a fall
    Spot holdAt;            // a hold's point: the floor round a master off the floor, or where the bot waits
    Spot anchor;            // the master's spot when the hold began
    float holdFrom = 0.0f;  // the bot's yards to holdAt when the hold began (its walk there is no summon)
    WaitCause cause = WaitCause::None;  // the wait's cause (None and holdAt set: a floor hold); its row is written once
    std::uint32_t poseMs = 0;  // a player master's stop search (POSE_MS) and its answer (a stop record's index;
    std::uint32_t poseStop = 0xFFFFFFFFu;  // TravelCrossing::NO_STOP: none)
    std::uint32_t jumpOrder = 0;           // the order number of a jump under way (0: none)
    Spot jumpFrom;                         // the last near move ask: where the bot stood and where the master did
    Spot jumpTo;
};

// What the follow code knows of its master (map chunks MC35, MC.35): beyond the reach the list of whereabouts' entry
// (GroupPlaces, written once per world tick), within the reach on the bot's map the live master read now
struct Seen
{
    bool known = false;        // listed or live; false: the master is gone (logged out) and the follow ends
    bool inWorld = false;      // false: on its way to another map (a far teleport)
    bool teleporting = false;  // being teleported
    bool instanced = false;    // its map is an instance, a battleground or an arena
    bool alive = false;
    bool ghost = false;
    bool flying = false;         // on a taxi flight
    bool airborne = false;       // in the air: a jump or a fall under way
    std::uint32_t instance = 0;  // its map's instance (0 on a continent)
    std::uint64_t vessel = 0;    // the transport it rides (raw guid); 0: none
    std::uint32_t counter = 0;   // its guid's counter, for the logs
    Spot at;                     // where it is
    Spot flightEnd;              // set: its flight's end on its map
};

// The far rule's frame of one check, from what is known of the master: End, the follow ends (a held trip with it);
// Hold, it is being teleported to another map (nothing is decided); Instance, it or the bot is in an instance on
// another map (a wait, no trip); Stand, a flight whose end is not known; Go, the goal Decide works on
enum class Frame : std::uint8_t
{
    End,
    Hold,
    Instance,
    Stand,
    Go
};

struct Framed
{
    Frame frame = Frame::End;
    bool elsewhere = false;  // the master is on another map or instance, or out of the world
    bool flight = false;     // on the bot's map, on a taxi flight: the goal is the flight's end
    Spot goal;
};

constexpr Framed FrameOf(Seen const& master, std::uint32_t botMap, std::uint32_t botInstance, bool botInstanced)
{
    Framed f;
    if (!master.known)
        return f;
    f.elsewhere = !master.inWorld || master.at.map != botMap || master.instance != botInstance;
    if (f.elsewhere && master.teleporting)
    {
        f.frame = Frame::Hold;
        return f;
    }
    if (f.elsewhere && (master.instanced || botInstanced))
    {
        f.frame = Frame::Instance;
        return f;
    }
    f.flight = !f.elsewhere && master.flying;
    if (f.flight && !master.flightEnd.set)
    {
        f.frame = Frame::Stand;
        return f;
    }
    f.goal = f.flight ? master.flightEnd : master.at;
    f.frame = Frame::Go;
    return f;
}

// Two spots' yards on the map; spots on two maps lie beyond every bound
inline float Apart(Spot const& a, Spot const& b)
{
    if (a.map != b.map)
        return ELSEWHERE_YARDS;
    float const dx = a.x - b.x;
    float const dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

// Where the follow rule would wait or begin a trip, the near move is asked first: the follower drops or jumps after
// its master (jump-movement JM14, pathing PA.53)
struct JumpView
{
    bool elsewhere = false;  // the master is on another map
    bool flight = false;     // on a taxi flight
    bool riding = false;     // aboard a vessel
    bool aboard = false;     // the bot is aboard one
    bool airborne = false;   // the master is in the air
    bool masterOff = false;  // the master has no floor place
    float straight = 0.0f;   // the bot to the master, on the map
};

// Only a master that stands on a floor, within the near move's reach, is jumped after
constexpr bool AsksJump(JumpView const& v)
{
    return !v.elsewhere && !v.flight && !v.riding && !v.aboard && !v.airborne && !v.masterOff &&
           v.straight <= JUMP_YARDS;
}

// One try per spot: a jump refused at its take-off leaves the bot where it stood
inline bool JumpTried(Memo const& memo, Spot const& bot, Spot const& master)
{
    return memo.jumpFrom.set && Apart(memo.jumpFrom, bot) <= JUMP_AGAIN_YARDS &&
           Apart(memo.jumpTo, master) <= JUMP_AGAIN_YARDS && std::fabs(memo.jumpFrom.z - bot.z) <= JUMP_AGAIN_YARDS &&
           std::fabs(memo.jumpTo.z - master.z) <= JUMP_AGAIN_YARDS;
}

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
constexpr View Riding(View v)
{
    v.riding = true;
    return v;
}
constexpr View Refused(View v)
{
    v.refused = true;
    return v;
}
constexpr View NoNodes(View v)
{
    v.nodes = false;
    return v;
}
}  // namespace Proof

static_assert(Decide(Proof::Far()) == Act::Begin, "beyond the bound a trip is asked at once");
static_assert(Decide(Proof::Refused(Proof::Far())) == Act::Wait, "a refused goal asks no trip: the bot waits");
static_assert(Decide(Proof::Refused(Proof::StandingApart(false))) == Act::Wait &&
                  Decide(Proof::Refused(View{})) == Act::Near,
              "within the bound a refused goal the generator stops short of is waited for (PA170b only-drop)");
static_assert(NoTripReaches("no_route") && NoTripReaches("no_start") && NoTripReaches("shut_in") &&
                  !NoTripReaches("near") && !NoTripReaches("moved") && !NoTripReaches("arrived"),
              "a follow trip whose route is not found begins the wait; one dropped or ended otherwise does not");
static_assert(CauseOf(true, true) == WaitCause::OffFloor && CauseOf(false, true) == WaitCause::Apart &&
                  CauseOf(false, false) == WaitCause::NoRoute,
              "a wait's cause: the master off the floor first, then a floor no way joins");
static_assert(!HoldEnds(WaitCause::OffFloor, true, 29.0f, 0.0f, false) &&
                  HoldEnds(WaitCause::OffFloor, true, 31.0f, 0.0f, false) &&
                  HoldEnds(WaitCause::OffFloor, false, 0.0f, 0.0f, false),
              "an off-floor wait ends when the master moved far or stands on a floor again");
static_assert(!HoldEnds(WaitCause::Apart, false, 10.0f, 10.0f, false) &&
                  HoldEnds(WaitCause::Apart, false, 0.0f, 0.0f, true) &&
                  HoldEnds(WaitCause::NoRoute, false, 0.0f, 31.0f, false),
              "an apart wait ends when a way joins them again or the bot was moved off (a summon); no timer");
static_assert(HoldEnds(WaitCause::None, true, 6.0f, 0.0f, false) && !HoldEnds(WaitCause::None, true, 4.0f, 0.0f, false),
              "a floor hold is searched again once the master moved");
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
static_assert(Decide(Proof::Riding(Proof::Far())) == Act::Stand &&
                  Decide(Proof::Riding(Proof::Held(300.0f, 400.0f, true, true))) == Act::Step &&
                  Decide(Proof::Riding(View{})) == Act::Near,
              "a master riding far off: no trip to the vessel, a held one goes on; near, the aboard rules are asked");
static_assert(Decide(Proof::NoNodes(Proof::Far())) == Act::Wait &&
                  Decide(Proof::NoNodes(Proof::Flight(500.0f))) == Act::Wait &&
                  AfterSearch(false, false, false) == Act::Wait && AfterSearch(false, true, false) == Act::Near,
              "a map without a travel node: the bot waits where it would ask a trip");
static_assert(Decide(Proof::NoNodes(Proof::Held(300.0f, 40.0f, true, false))) == Act::Step &&
                  Decide(Proof::NoNodes(View{})) == Act::Near &&
                  Decide(Proof::NoNodes(Proof::StandingApart(true))) == Act::Search,
              "without a node no trip is asked anew; the near rules stay");
}  // namespace FollowFar

#endif
