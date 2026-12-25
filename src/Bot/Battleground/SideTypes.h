/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SIDETYPES_H
#define PLAYERBOTS_SIDETYPES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// One side of a battleground as its own players know it. The rules beside this file read a SideState and hand out
// tasks. All of it is free of game types, so that tests/bg-side-selftest.cpp and tests/bg-match-selftest.cpp run it.
namespace BgSide
{
using MemberId = uint32_t;
using PlaceId = uint8_t;

constexpr PlaceId NO_PLACE = std::numeric_limits<PlaceId>::max();
constexpr MemberId NO_MEMBER = 0;
constexpr float AT_PLACE = 40.0f;  // who is this near belongs to the place
constexpr float CLOSE = 15.0f;     // tells two spots of one room apart
constexpr float RUN_SPEED = 7.0f;  // yards a second
constexpr float SECOND_MS = 1000.0f;

struct Point
{
    float X = 0.0f;
    float Y = 0.0f;
};

inline float Straight(Point const& a, Point const& b) { return std::hypot(a.X - b.X, a.Y - b.Y); }

enum class Side : uint8_t
{
    Nobody,
    Us,
    Them
};

struct Place
{
    PlaceId Id = NO_PLACE;
    Point At;
    Side Owner = Side::Nobody;
    Side Assault = Side::Nobody;  // whose time is running here
    uint32_t TurnsAtMs = 0;       // when that time is up
    float Worth = 1.0f;           // against the map's other places
};

enum class FlagState : uint8_t
{
    Home,
    Carried,
    Dropped,
    Away  // between a capture and its return
};

struct Flag
{
    Side Owner = Side::Nobody;  // whose base it belongs to; nobody's in Eye of the Storm
    FlagState State = FlagState::Home;
    Point At;  // its stand, the carrier's point on the map, or where it lies
    Side CarriedBy = Side::Nobody;
    MemberId Carrier = NO_MEMBER;       // known for our own side only
    uint32_t ReturnsAtMs = 0;           // a dropped flag
    std::optional<Point> CarryTo = {};  // for our carrier, as the map says
};

enum Ability : uint16_t
{
    ABILITY_STURDY = 1 << 0,
    ABILITY_QUICK = 1 << 1,
    ABILITY_HEALER = 1 << 2,
    ABILITY_FREES = 1 << 3,
    ABILITY_CONTROLS = 1 << 4,
    ABILITY_STEALTH = 1 << 5,
    ABILITY_RANGED = 1 << 6,
    ABILITY_INTERRUPTS = 1 << 7,  // with an instant
    ABILITY_SLOWS = 1 << 8,
    ABILITY_BURST = 1 << 9,
    ABILITY_BUILDS = 1 << 10  // has the rank to have an engine built
};

enum class TaskKind : uint8_t
{
    Guard,
    Relieve,
    Take,         // a place, or a flag
    HoldAssault,  // stay for the time it takes to turn
    Carry,
    Escort,
    Recover,
    Reserve,
    // Alterac, Isle, Strand and Wintergrasp
    Crew,
    Gunner,
    HuntEngine,
    CarryBomb,
    BossGroup,
    Count
};

enum class TaskEnd : uint8_t
{
    PlaceLost,
    Relieved,  // no enemy is left there
    Assaulted,
    Turned,
    FlagHome,
    FlagTaken,
    Time
};

struct TaskKey
{
    TaskKind Kind = TaskKind::Reserve;
    PlaceId Place = NO_PLACE;
    Side FlagOf = Side::Nobody;
    bool AboutFlag = false;
    MemberId OrderedBy = NO_MEMBER;  // who asked for it, when it is about them or about no place of the plan

    bool operator==(TaskKey const&) const = default;
};

// What one slot of a task asks for, the first slot first
struct Fit
{
    uint16_t Wanted = 0;    // any one of these
    uint16_t Unwanted = 0;  // none of these
};

constexpr uint8_t ANY_LANE = 255;

struct Task
{
    TaskKey Key;
    Point At;
    uint8_t Wanted = 0;
    uint8_t Least = 0;  // fewer than this are not worth sending
    uint8_t Spare = 0;  // a flag at its stand: this many more of ours than of theirs, less one; 0 takes it at once
    bool FittestTakes = false;  // who is hurt or heals leaves the flag to a better carrier beside it
    uint8_t Lane = ANY_LANE;    // the way across the field the whole group takes
    std::optional<Point> DriveTo;  // where a crew takes its engine
    std::optional<Point> WaitsAt;  // for the rest of its group, before it sets out
    bool GivesWay = false;         // on its way back to WaitsAt from more enemies than its people there can take on
    bool Tools = false;         // the carrier uses its class's own means on the run
    bool Turns = false;         // the carrier fights a lone pursuer
    uint8_t WaitsFor = 0;       // seconds a trip the carrier may wait for its people
    bool Sticks = false;        // an escort leaves its own fight when its carrier goes on
    float Worth = 0.0f;
    bool Together = false;  // go in as a group
    bool AtOneTime = false;  // it is filled with those who arrive at the same time, not with the nearest
    uint8_t RideOn = 0;     // on the way to the place 1: starts no fight, 2: joins none either
    bool Presses = false;   // who has no enemy on them captures while the others fight
    TaskEnd End = TaskEnd::Time;
    uint32_t EndsAtMs = 0;  // never 0 for TaskEnd::Time
    std::vector<Fit> Fits;
    uint16_t Needs = 0;  // no use to one without all of these
    MemberId Asker = NO_MEMBER;  // a person who ordered it: bots alone fill it, that person's own too
};

struct Member
{
    MemberId Id = NO_MEMBER;
    Point At;  // the graveyard's while dead
    bool Alive = true;
    bool Human = false;
    bool Led = false;           // a bot that follows its own player
    MemberId Leader = NO_MEMBER;  // that player
    bool Drives = false;        // an engine
    bool Fights = false;        // is in combat
    uint32_t StandsUpAtMs = 0;  // while dead
    float Speed = RUN_SPEED;    // with its mount where it can ride
    uint16_t Abilities = 0;
    PlaceId Heading = NO_PLACE;  // where a human is riding to, as far as it shows
    bool Passing = false;        // a human that has not stayed where it is
    std::optional<TaskKey> Holds;
};

// Enemies known at one point
struct Crowd
{
    uint8_t Number = 0;
    uint8_t Healers = 0;
    uint32_t FirstMs = 0;
    uint32_t LastMs = 0;
};

struct SideState
{
    uint32_t NowMs = 0;
    std::vector<Place> Places;
    std::vector<Flag> Flags;
    std::vector<Member> Members;
    std::function<Crowd(Point const&)> Enemies = [](Point const&) { return Crowd(); };
    std::function<Crowd(Point const&)> EnemiesClose = [](Point const&) { return Crowd(); };  // within CLOSE
    std::function<float(Point const&, Point const&)> Way = Straight;                         // yards
    Point Home;                                                                              // our start
    std::vector<Place> Named;  // for calls only: those of a map that lists its tasks itself
    std::vector<Task> Extra;                                                                 // the map's own tasks
};

inline float SecondsTo(SideState const& state, Member const& member, Point const& to)
{
    float const waits =
        !member.Alive && member.StandsUpAtMs > state.NowMs ? (member.StandsUpAtMs - state.NowMs) / SECOND_MS : 0.0f;
    return waits + state.Way(member.At, to) / member.Speed;
}
}  // namespace BgSide

#endif
