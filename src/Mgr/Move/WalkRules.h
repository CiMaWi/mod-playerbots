/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WALKRULES_H
#define _PLAYERBOT_WALKRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "BotMotionRules.h"

// One record and one clock for a walk, kept by whoever started it. A walk gets on when it has at least STEP_YARDS less
// of its way left than at its last count; a clock that runs only while the walk itself has the bot gives it up after
// its limit. Game-free: the caller reads the engine into a Seen. Proven by tests/walk-rules-selftest.cpp.
namespace WalkRules
{
constexpr float STEP_YARDS = 5.0f;
constexpr std::uint32_t TRIP_MS = 90000;
constexpr std::uint32_t WALK_MS = 30000;
constexpr std::uint32_t LOOT_MS = 5000;
constexpr std::uint8_t STRIKES = 2;
constexpr float STILL_YARDS = 2.0f;           // an order that moved the bot less than this moved nothing
constexpr float AT_PLACE_YARDS = 3.0f;        // an order for a place this near is no strike
constexpr std::uint32_t SAME_ORDER_MS = 600;  // an order this soon after the last is that order again
constexpr std::uint32_t GAP_MS = 5000;        // the most one look adds to the clock
constexpr std::size_t BLOCKERS = 4;

// One wrong rule at a time, for the selftest; the server builds with none
enum class Mutant : std::uint8_t
{
    None,
    SmallGainCounts,
    MarkFollowsEveryGain,
    MarkIsLastLook,
    LongerWayRaisesMark,
    PushIgnored,
    NewLaunchRestarts,
    NoSameOrder,
    StruckAtEveryLook,
    AnyEndStrikes,
    NoStrikes,
    OtherOwnerRuns,
    BreathRuns,
    JumpRuns,
    GapCounted,
    WaypointKeepsCount,
    CreatureGoalIsPlace,
    BlockOfAnyLaunch,
    GoalOrderIsForeign,
    WaypointLosesOrder,
    TrailIsNobodys,
    Count
};

#ifdef WALK_RULES_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

enum class Kind : std::uint8_t
{
    Trip,
    Walk,  // every other walk
    Loot
};

enum class Result : std::uint8_t
{
    UnderWay,
    Arrived,
    Stalled,
    Blocked,  // by the creatures of WalkRecord::by
    NoWay
};

// Who has the bot; only the walk itself runs the clock
enum class Who : std::uint8_t
{
    Walk,
    Combat,
    Rest,
    Control,
    Loot,
    Giver,
    Layer,   // the steering layer leads it
    Breath,  // it fills its breath before a dive
    Other    // dead, carried, on a transport
};

struct Goal
{
    std::uint64_t guid = 0;  // of a creature or object, 0 for a place
    BotMotionRules::Place place;
};

// What the walk's owner reads at one look
struct Seen
{
    Goal goal;
    float left = 0.0f;         // yards of its way: the way found at the last order, less what the bot has run of it
    std::uint32_t launch = 0;  // MoveRecord::launch of the walk's last order, 0: none yet
    BotMotionRules::End end = BotMotionRules::End::None;  // of that launch
    float moved = 0.0f;                                   // yards from where that order was given
    float ordered = 0.0f;                                 // yards from there to the order's place
    Who who = Who::Walk;
    bool jumping = false;
    bool pushed = false;   // somebody else moved the bot: `left` may rise
    bool reached = false;  // the goal is reached: the door's arrival at it, or the caller's own reach
};

// Seen::left while the walk's order runs: what is left of its whole way, and `rest`, the yards from that way's end to
// the goal. Not while the door does not know the first (BotMotionRules::YARDS_UNKNOWN)
inline float YardsLeft(BotMotionRules::Moves const& now, float rest) { return std::max(0.0f, now.yards + rest); }

struct WalkRecord
{
    Goal goal;
    Kind kind = Kind::Walk;
    Result result = Result::UnderWay;
    float least = std::numeric_limits<float>::max();  // yards left at the last count, raised by pushes
    float last = std::numeric_limits<float>::max();   // at the last look
    std::uint32_t clockMs = 0;                        // the walk's own time since that count
    std::uint32_t lookMs = 0;
    std::uint32_t launch = 0;
    std::uint32_t given = 0;    // the last order its starter gave, also one that no look saw
    std::uint32_t orderMs = 0;  // when the order being judged was first seen
    std::uint8_t strikes = 0;
    bool judged = false;  // that order's end was counted
    bool ran = false;     // the last look was the walk's own
    std::array<std::uint64_t, BLOCKERS> by{};
    std::uint8_t blockers = 0;
};

constexpr std::uint32_t LimitMs(Kind kind)
{
    return kind == Kind::Trip ? TRIP_MS : kind == Kind::Loot ? LOOT_MS : WALK_MS;
}

inline WalkRecord Begin(Goal const& goal, Kind kind, std::uint32_t nowMs)
{
    WalkRecord record;
    record.goal = goal;
    record.kind = kind;
    record.lookMs = nowMs;
    return record;
}

// A creature that walks is the same goal; a place is the same within the door's snap
inline bool SameGoal(Goal const& one, Goal const& other)
{
    if (one.guid != other.guid)
        return false;
    if (one.guid && !Wrong(Mutant::CreatureGoalIsPlace))
        return true;
    auto const same = [](float a, float b) { return std::fabs(a - b) <= BotMotionRules::SAME_YARDS; };
    return same(one.place.x, other.place.x) && same(one.place.y, other.place.y) && same(one.place.z, other.place.z);
}

// An order that moves the bot, or the orders that a walk calls its own
struct Order
{
    std::uint32_t launch = 0;  // MoveRecord::launch, 0: none
    std::uint64_t goal = 0;    // the creature it goes to, 0 for a place
};

// Whether the order that the steering layer took over is one of this walk: its launch, or an order to its own goal
// creature, which the fight code gave (an attack on a quest's target)
inline bool IsOf(Order const& taken, Order const& walk)
{
    if (Wrong(Mutant::BlockOfAnyLaunch))
        return true;
    return (taken.launch && taken.launch == walk.launch) ||
           (taken.goal && taken.goal == walk.goal && !Wrong(Mutant::GoalOrderIsForeign));
}

inline Order OrderOf(WalkRecord const& record) { return {record.given, record.goal.guid}; }

// The layer found no way round these creatures for an order of this walk (IsOf). It wins over the clock
inline void Block(WalkRecord& record, std::uint64_t const* creatures, std::size_t count)
{
    record.result = Result::Blocked;
    record.blockers = static_cast<std::uint8_t>(std::min(count, BLOCKERS));
    std::copy_n(creatures, record.blockers, record.by.begin());
}

// The record of the next goal. A trip's order can run on through its waypoint: it stays the trip's
inline WalkRecord Renew(WalkRecord const& last, Goal const& goal, Kind kind, std::uint32_t nowMs)
{
    WalkRecord record = Begin(goal, kind, nowMs);
    if (kind == Kind::Trip && !Wrong(Mutant::WaypointLosesOrder))
        record.given = last.given;
    return record;
}

// One look at a walk. A result other than UnderWay stays until another goal or a new Begin
inline Result Look(WalkRecord& record, Seen const& seen, std::uint32_t nowMs)
{
    if (!SameGoal(record.goal, seen.goal) && !Wrong(Mutant::WaypointKeepsCount))
        record = Renew(record, seen.goal, record.kind, nowMs);
    if (record.result != Result::UnderWay)
        return record.result;

    // A span counts when the walk had the bot at both its ends
    bool const runs = (seen.who == Who::Walk || (seen.who == Who::Breath && Wrong(Mutant::BreathRuns)) ||
                       Wrong(Mutant::OtherOwnerRuns)) &&
                      (!seen.jumping || Wrong(Mutant::JumpRuns));
    std::uint32_t const span = nowMs - record.lookMs;
    if (runs && record.ran)
        record.clockMs += Wrong(Mutant::GapCounted) ? span : std::min(span, GAP_MS);
    record.lookMs = nowMs;
    record.ran = runs;

    if (seen.reached)
        return record.result = Result::Arrived;

    if (seen.launch != record.launch)
    {
        if (!record.launch || nowMs - record.orderMs >= SAME_ORDER_MS || Wrong(Mutant::NoSameOrder))
        {
            record.orderMs = nowMs;
            record.judged = false;
        }
        record.launch = seen.launch;
        if (Wrong(Mutant::NewLaunchRestarts))
        {
            record.clockMs = 0;
            record.least = std::numeric_limits<float>::max();
        }
    }
    // In the air the order goes on, and the yards count at the landing
    if (seen.jumping && !Wrong(Mutant::JumpRuns))
        return Result::UnderWay;

    // A push raises the number by what it added, so the yards gained since the last count stay gained
    bool const raise = (seen.pushed && !Wrong(Mutant::PushIgnored)) || Wrong(Mutant::LongerWayRaisesMark);
    if (raise && record.least != std::numeric_limits<float>::max() && seen.left > record.last)
        record.least += seen.left - record.last;
    float const mark = Wrong(Mutant::MarkIsLastLook) ? record.last : record.least;
    float const step = Wrong(Mutant::SmallGainCounts) ? 0.1f : STEP_YARDS;
    if (record.least == std::numeric_limits<float>::max())
        record.least = seen.left;
    else if (seen.left <= mark - step)
    {
        record.least = seen.left;
        record.clockMs = 0;
    }
    else if (Wrong(Mutant::MarkFollowsEveryGain))
        record.least = std::min(record.least, seen.left);
    record.last = seen.left;

    // Two orders in a row that ended by themselves without moving the bot: no way. An order that moved it, however it
    // ended, and somebody else's turn start the count anew
    bool const ended = seen.end == BotMotionRules::End::EndedShort ||
                       (Wrong(Mutant::AnyEndStrikes) && seen.end != BotMotionRules::End::Runs &&
                        seen.end != BotMotionRules::End::None);
    if (seen.who != Who::Walk || seen.pushed || seen.moved >= STILL_YARDS)
    {
        record.strikes = 0;
        record.judged = record.judged || ended;
    }
    else if (ended && (!record.judged || Wrong(Mutant::StruckAtEveryLook)) && !Wrong(Mutant::NoStrikes))
    {
        record.judged = true;
        if (seen.ordered > AT_PLACE_YARDS)
            ++record.strikes;
        else
            record.strikes = 0;
        if (record.strikes >= STRIKES)
            return record.result = Result::NoWay;
    }

    if (record.clockMs >= LimitMs(record.kind))
        record.result = Result::Stalled;
    return record.result;
}
}  // namespace WalkRules

#endif
