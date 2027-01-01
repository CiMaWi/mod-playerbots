/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTMOTIONRULES_H
#define _PLAYERBOT_BOTMOTIONRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "BotMotionHold.h"
#include "MovementPriority.h"
#include "SteeringRanks.h"
#include "SteeringRaw.h"

// The rules of the one door for a bot's movement: the record of its last order, how that order ended, who gives way to
// whom, and when the layer's look at a walk is armed. Game-free: the door reads the engine into a Look and does what
// the answer says. Proven by tests/bot-motion-selftest.cpp.
//
// The door's order of work: take a Look, ask Decide, do the order, then Note what was done. A stop is noted before it
// is done, so the end it causes finds its owner.
//
// What is left of a walk has one answer, LeftYards: what its present spline has left, and what the order's way has
// beyond that spline's end. Both are read from the engine and not from a clock, so a halt or another speed changes
// nothing. A spline that leads to no point of the way says nothing about the rest: then the yards are not known.
namespace BotMotionRules
{
// The place where a move ends and the order's target may differ by the snap to the ground mesh
constexpr float ARRIVED_YARDS = 1.0f;
// More than this above or below the target is another floor
constexpr float ARRIVED_HEIGHT_YARDS = 4.0f;
// Two orders this near to each other in each value are the same order
constexpr float SAME_YARDS = 0.01f;

constexpr std::size_t NAME_SIZE = 32;

// The selftest's wrong rules; outside its build Wrong is false at compile time
enum class Mutant : std::uint8_t
{
    None,
    SplineIsIdentity,
    AddressIsIdentity,
    TurnStops,
    RefusedStamps,
    NumberKept,
    EndIsArrival,
    StopToLastOwner,
    LaunchUnwatched,
    RepeatUnwatched,
    LowerReplaces,
    EqualRefused,
    HoldYieldsToEqual,
    FootworkReplaces,
    EngineYields,
    IdleReplaces,
    HideHoldsOrder,
    StoppedStillRuns,
    RepeatKeepsLowerOwner,
    BareNeverReplaced,
    MapIgnored,
    StopLasts,
    PathIsAnother,
    LayerStopPauses,
    EndPausesAgain,
    OldEndPauses,
    OldLaunchPauses,
    ShortWayPauses,
    PathLaunchPauses,
    LaunchPausesNot,
    StandingStopPauses,
    PauseGoesBack,
    ClockPerOrder,
    EndPausesLate,
    HoldEndIsAbsolute,
    LowerHoldWeakens,
    LowerHoldShortens,
    EqualWaitsNot,
    StandingWaits,
    LowerPassesStanding,
    FollowWaits,
    LayerWaits,
    LaunchWaitsOn,
    LaunchBoundIsAbsolute,
    RenewalPassesHold,
    RenewalPassesHigher,
    RepeatIsAbsolute,
    RepeatWithoutMove,
    ReleasedWaits,
    LeadIgnored,
    LeadFreesLower,
    StoppedFollowKept,
    ArrivedFollowRenewed,
    FreshFollowRenewed,
    FollowClockIsAbsolute,
    FollowFreesWaiters,
    FollowHoldsWholeWalk,
    ArcIsAnother,
    LayerJumpIsAnother,
    StopInAirLost,
    StopOutlivesOrder,
    StopWaitsForStand,
    StopDueInAir,
    FirstPieceIsWay,
    NearPointIsEnd,
    LostWayIsWhole,
    Count
};

#ifdef BOT_MOTION_RULES_MUTANTS
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#else
constexpr bool Wrong(Mutant) { return false; }
#endif

enum class Owner : std::uint8_t
{
    None,
    Engine,
    Layer,   // the steering layer; Order::source names its part
    Action,  // an action of the bot's AI
    Glide,   // a spline that dungeon code launches itself, not as an action's order: it has no walk wait of its own
    Test     // a scenario's order
};

enum class Word : std::uint8_t
{
    Move,
    Follow,
    Chase,
    Jump,
    Stop,
    Turn
};

enum class Answer : std::uint8_t
{
    Made,
    StillRuns,  // the same order runs already
    Refused,    // a higher owner or a higher priority moves the bot
    Held        // a hold waits for its time
};

enum class End : std::uint8_t
{
    None,  // no order yet
    Runs,  // also while it waits below a movement of the engine
    Arrived,
    Stopped,    // by MoveRecord::stopOwner
    Replaced,   // a newer order took its slot
    EndedShort  // by itself, off its target: no way, a cast, a loss of control
};

struct Place
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// What somebody asks of the door
struct Order
{
    Owner owner = Owner::None;
    std::uint8_t source = 0;  // Steering::Source of the layer, else 0
    Word word = Word::Move;
    Steering::Raw kind = Steering::Raw::Move;
    std::uint64_t target = 0;  // the unit's guid, 0 for a place
    Place place;               // of a Move or a Jump
    float distance = 0.0f;     // near enough to the place or the unit
    float angle = 0.0f;
    MovementPriority priority = MovementPriority::MOVEMENT_NORMAL;
    bool walksFirst = false;   // of a Jump: a near move, which walks to its take-off
    std::uint32_t leadMs = 0;  // the next order of its priority may come this long before the walk's end
};

// The bot's last order through the door; its map thread owns it
struct MoveRecord
{
    Order asked;
    std::array<char, NAME_SIZE> name{};  // the action's name, cut to the size
    std::uint32_t order = 0;             // the core's number of the order, 0 for a bare spline
    std::uint32_t spline = 0;            // the spline's id, only for a bare spline
    std::uint32_t atMs = 0;
    Owner stopOwner = Owner::None;
    std::uint8_t stopSource = 0;
    std::uint32_t stopArc = 0;  // the arc in whose flight the stop came (0: none): the stop is done at its landing
    End end = End::None;
    std::uint32_t launch = 0;  // counts the bot's launches: a chase over a chase keeps the core's number
    Place wayEnd;              // where the way that was found ends: short of the place when no way leads there
    bool wayDone = false;      // the order ended there, wherever its place is
    bool released = false;     // an action gave the walk up: it runs on, but keeps no order waiting (WalkKeeps)
};

// What the steering layer's entries say, also while the bot stands
enum class LayerHold : std::uint8_t
{
    None,  // no entries, or only the footwork's
    Full,  // the flight, the recovery, the way round danger or a test
    Hide   // the bot is behind cover: only an order of kind Raw::Order ends that
};

// The engine as the door finds it
struct Look
{
    std::uint32_t running = 0;     // MotionMaster::GetRunningOrderNumber
    std::uint32_t slot = 0;        // the number in the slot of the recorded order, 0 while that slot is empty
    std::uint32_t controlled = 0;  // the number in the controlled slot
    bool arc = false;              // ... which is a jump's arc (MotionMaster::IsArcInFlight)
    std::uint32_t spline = 0;
    bool splineRuns = false;
    std::uint32_t leftMs = 0;  // ... for this long
    Place splineEnd;           // ... to here
    float velocity = 0.0f;     // ... at this speed
    float beyond = 0.0f;       // yards of the order's way behind splineEnd (YardsBeyond), below 0: not known
    bool walks = false;        // ... and leads on from where the unit stands; a turn's does not
    bool otherMap = false;     // the bot left the map of the order: its place there says nothing
    Place place;
    LayerHold layer = LayerHold::None;
};

// What the engine gave to an order that was made
struct Launch
{
    std::uint32_t order = 0;
    std::uint32_t spline = 0;
    std::uint32_t atMs = 0;
    Place wayEnd{};
};

// ---- Who may interrupt whom, highest first ----

enum class Standing : std::uint8_t
{
    Engine,   // fear, charge, knockback: gives way to nothing
    Safety,   // the layer's flight, recovery and way round danger, and a test
    Action,   // among themselves by MovementPriority
    Footwork  // the layer's footwork of a fight
};

constexpr Standing StandingOf(Owner owner, std::uint8_t source)
{
    switch (owner)
    {
        case Owner::Engine:
            return Standing::Engine;
        case Owner::Test:
            return Standing::Safety;
        case Owner::Layer:
            return Steering::FIGHT_SOURCES & (1u << source) ? Standing::Footwork : Standing::Safety;
        default:
            return Standing::Action;
    }
}

// ---- The words ----

constexpr bool IsLaunch(Word word) { return word != Word::Stop && word != Word::Turn; }

// Follow and Chase have no place of their own: the engine keeps them until somebody ends them
constexpr bool HasPlace(Word word) { return word == Word::Move || word == Word::Jump; }

// A jump from where the bot stands is an order of the controlled slot. All others are orders of the active slot; the
// arc of a near move goes on top of its order
constexpr bool InControlledSlot(Order const& order) { return order.word == Word::Jump && !order.walksFirst; }

// The order of a near move, which ends at its landing
inline Order NearMoveOrder(Owner owner, Place const& landing,
                           MovementPriority priority = MovementPriority::MOVEMENT_NORMAL)
{
    Order order;
    order.owner = owner;
    order.word = Word::Jump;
    order.place = landing;
    order.priority = priority;
    order.walksFirst = true;
    return order;
}

// ---- The record against the engine ----

// A walk, a follow or a near move jumps on its way: that arc runs above its order, with a number of its own
inline bool FliesOnWay(MoveRecord const& record, Look const& look)
{
    return look.arc && !InControlledSlot(record.asked);
}

// Whether the recorded order moves the bot now. The number is the identity: a running order launches new splines, and a
// new order may get the memory of the last one
inline bool OwnRuns(MoveRecord const& record, Look const& look)
{
    if (record.order && Wrong(Mutant::AddressIsIdentity))
        return look.running != 0;
    if (record.order && FliesOnWay(record, look) && !Wrong(Mutant::ArcIsAnother))
        return look.slot == record.order;
    if (record.order && !Wrong(Mutant::SplineIsIdentity))
        return look.running == record.order;
    return record.spline && look.splineRuns && look.spline == record.spline;
}

inline bool AtTarget(Order const& asked, Place const& place)
{
    return HasPlace(asked.word) &&
           std::hypot(place.x - asked.place.x, place.y - asked.place.y) <= std::max(asked.distance, ARRIVED_YARDS) &&
           std::fabs(place.z - asked.place.z) <= ARRIVED_HEIGHT_YARDS;
}

// How the recorded order stands. The door writes the answer into MoveRecord::end: an end stays, wherever the bot goes
// next. An order that ended by itself has arrived only at its target
inline End EndOf(MoveRecord const& record, Look const& look)
{
    if (record.end != End::Runs)
        return record.end;
    // The slot and not the running number: an engine's movement above the order only delays it, and below an ended
    // order the idle movement runs with a number of its own
    std::uint32_t const holder = Wrong(Mutant::IdleReplaces) ? look.running : look.slot;
    if (record.order ? holder == record.order : OwnRuns(record, look))
        return End::Runs;
    if (record.order && holder)
        return End::Replaced;
    if ((AtTarget(record.asked, look.place) && (!look.otherMap || Wrong(Mutant::MapIgnored))) ||
        Wrong(Mutant::EndIsArrival))
        return End::Arrived;
    // A bare spline has no slot of its own: any order or spline that moves the bot after it took its place
    if (!record.order && (look.slot || look.splineRuns) && !Wrong(Mutant::BareNeverReplaced))
        return End::Replaced;
    if (record.stopOwner != Owner::None || Wrong(Mutant::StopToLastOwner))
        return End::Stopped;
    return End::EndedShort;
}

inline bool SameOrder(Order const& one, Order const& other)
{
    auto const same = [](float a, float b) { return std::fabs(a - b) <= SAME_YARDS; };
    return one.word == other.word && one.walksFirst == other.walksFirst && one.target == other.target &&
           same(one.place.x, other.place.x) && same(one.place.y, other.place.y) && same(one.place.z, other.place.z) &&
           same(one.distance, other.distance) && same(one.angle, other.angle);
}

// A stop ends the spline alone: the order keeps its slot until the core's next update, or longer for a follow. So an
// order that was stopped is over for whoever asks next, although it has its number still
inline bool WasStopped(MoveRecord const& record)
{
    return record.stopOwner != Owner::None && !Wrong(Mutant::StoppedStillRuns);
}

// A stop in the air ends nothing: the core flies the arc to its landing and then walks the order on. So the record
// keeps such a stop, and the door does it once that arc is over, also when the next arc of the way began at once. A
// newer order or the order's end takes it away
inline bool StopDue(MoveRecord const& record, Look const& look)
{
    if (record.end != End::Runs || !record.stopArc || look.slot != record.order)
        return false;
    if (Wrong(Mutant::StopWaitsForStand))
        return !look.controlled;
    return look.controlled != record.stopArc || Wrong(Mutant::StopDueInAir);
}

// Writes how the order stands. Where its way ended is asked here alone: the bot may go on at once
inline void Close(MoveRecord& record, Look const& look)
{
    bool const ran = record.end == End::Runs;
    record.end = EndOf(record, look);
    record.wayDone =
        record.wayDone || (ran && record.end != End::Runs && HasPlace(record.asked.word) && !look.otherMap &&
                           std::hypot(look.place.x - record.wayEnd.x, look.place.y - record.wayEnd.y) <= ARRIVED_YARDS);
}

// The door's look at each update: how the order stands. A stop ends the spline alone and the core's point movement
// starts a new one, so an order that walks again is not stopped any more
inline void Settle(MoveRecord& record, Look const& look)
{
    Close(record, look);
    // The spline of an arc, and of the walk after it, takes no kept stop back
    if (record.end != End::Runs || !record.order || record.stopArc || !look.walks || !OwnRuns(record, look) ||
        Wrong(Mutant::StopLasts))
        return;
    record.stopOwner = Owner::None;
    record.stopSource = 0;
}

// Whether the recorded order moves its unit; ask with a settled record
inline bool Runs(MoveRecord const& record, Look const& look)
{
    return record.end == End::Runs && OwnRuns(record, look) && !WasStopped(record);
}

inline bool StillRuns(MoveRecord const& record, Order const& order, Look const& look)
{
    return IsLaunch(order.word) && SameOrder(record.asked, order) && OwnRuns(record, look) && !WasStopped(record);
}

// A follow that was stopped without a word to the door keeps its number, and the core walks it on only once its target
// moves
constexpr std::uint32_t FOLLOW_RENEW_MS = 1000;

// Whether a follow that is asked for again goes on as it is. It is ordered anew only for a bot that stands off its
// place (`atPlace`: near enough to its target), and once in FOLLOW_RENEW_MS at the most
inline bool FollowGoesOn(MoveRecord const& record, Order const& order, Look const& look, bool atPlace,
                         std::uint32_t nowMs)
{
    if (!StillRuns(record, order, look))
        return false;
    if (look.walks || (atPlace && !Wrong(Mutant::ArrivedFollowRenewed)) || Wrong(Mutant::StoppedFollowKept))
        return true;
    if (Wrong(Mutant::FollowClockIsAbsolute))
        return record.atMs + FOLLOW_RENEW_MS > nowMs;
    return nowMs - record.atMs < FOLLOW_RENEW_MS && !Wrong(Mutant::FreshFollowRenewed);
}

// Whether a follow of this target was ordered just before this one
inline bool FollowsAgain(MoveRecord const& record, Order const& order, std::uint32_t nowMs)
{
    return record.asked.word == Word::Follow && order.word == Word::Follow && record.asked.target == order.target &&
           nowMs - record.atMs < FOLLOW_RENEW_MS;
}

// ---- The answer ----

// Times are compared as differences: the millisecond clock wraps after 49.7 days
inline bool Holds(Hold const& hold, std::uint32_t nowMs)
{
    if (Wrong(Mutant::HoldEndIsAbsolute))
        return hold.atMs + hold.ms > nowMs;
    return nowMs - hold.atMs < hold.ms;
}

// A hold gives way only to a higher priority
inline bool HoldKeeps(Hold const& hold, MovementPriority priority, std::uint32_t nowMs)
{
    return Holds(hold, nowMs) &&
           (priority < hold.priority || (priority == hold.priority && !Wrong(Mutant::HoldYieldsToEqual)));
}

// What is left of a hold, 0 once it is over
inline std::uint32_t HoldLeftMs(Hold const& hold, std::uint32_t nowMs)
{
    return Holds(hold, nowMs) ? hold.ms - (nowMs - hold.atMs) : 0;
}

// The hold after an action asked for a wait of `ms`. A higher one that runs keeps its priority and lasts at least as
// long as the new one; any other is replaced, so a wait of 0 ends it
inline Hold SetHold(Hold const& kept, std::uint32_t ms, MovementPriority priority, std::uint32_t nowMs)
{
    if (!Holds(kept, nowMs) || kept.priority <= priority || Wrong(Mutant::LowerHoldWeakens))
        return Hold{nowMs, ms, priority};
    return Hold{nowMs, Wrong(Mutant::LowerHoldShortens) ? ms : std::max(HoldLeftMs(kept, nowMs), ms), kept.priority};
}

// The answer to a move or a stop; a turn is PlayerbotAI::Face's. Made: the door may do it. A stop has no priority: it
// yields to a higher owner alone
inline Answer Decide(MoveRecord const& record, Order const& order, Look const& look, Hold const& hold,
                     std::uint32_t nowMs)
{
    Standing const asks = StandingOf(order.owner, order.source);
    bool const runs = EndOf(record, look) == End::Runs;

    // The bot's own jump sits in the controlled slot too
    if (look.controlled && !(runs && look.controlled == record.order) && !Wrong(Mutant::EngineYields))
        return Answer::Refused;
    if (look.layer == LayerHold::Full && asks > Standing::Safety)
        return Answer::Refused;
    if (look.layer == LayerHold::Hide && asks == Standing::Action &&
        (order.kind != Steering::Raw::Order || Wrong(Mutant::HideHoldsOrder)))
        return Answer::Refused;

    // A higher owner gives the same order anew: a repeat leaves the record alone, and the lower owner's could be taken
    // away again by those that the higher one goes before
    Standing const has = StandingOf(record.asked.owner, record.asked.source);
    if (StillRuns(record, order, look) && (asks >= has || Wrong(Mutant::RepeatKeepsLowerOwner)))
        return Answer::StillRuns;

    bool const byPriority = asks == Standing::Action && IsLaunch(order.word);
    if (byPriority && HoldKeeps(hold, order.priority, nowMs))
        return Answer::Held;
    if (!runs || WasStopped(record))
        return Answer::Made;

    if (asks > has && !Wrong(Mutant::FootworkReplaces))
        return Answer::Refused;
    if (byPriority && has == Standing::Action &&
        ((order.priority < record.asked.priority && !Wrong(Mutant::LowerReplaces)) ||
         (order.priority == record.asked.priority && Wrong(Mutant::EqualRefused))))
        return Answer::Refused;
    return Answer::Made;
}

// ---- "My last move is still under way": what the actions ask before they order ----

// An action gives the last walk up without a stop, so that its next order can take the walk's place. A new launch keeps
// others waiting again
inline void Release(MoveRecord& record) { record.released = true; }

constexpr float YARDS_UNKNOWN = -1.0f;

// Look::beyond: the yards of the order's way from the point where the spline ends to the way's end. The core walks a
// way by pieces, and a piece, an arc and a turn at a take-off all end at a point of the way
template <class Way>
float YardsBeyond(Way const& way, Place const& splineEnd)
{
    float nearest = ARRIVED_YARDS;
    float beyond = Wrong(Mutant::LostWayIsWhole) ? 0.0f : YARDS_UNKNOWN;
    float rest = 0.0f;
    for (std::size_t i = way.size(); i-- > 0;)
    {
        if (i + 1 < way.size())
            rest += std::hypot(way[i + 1].x - way[i].x, way[i + 1].y - way[i].y, way[i + 1].z - way[i].z);
        // A rounded corner has points nearer to each other than the snap
        float const off = std::hypot(way[i].x - splineEnd.x, way[i].y - splineEnd.y, way[i].z - splineEnd.z);
        if (off > nearest)
            continue;
        nearest = Wrong(Mutant::NearPointIsEnd) ? ARRIVED_YARDS : off;
        beyond = rest;
    }
    return beyond;
}

inline float Beyond(Look const& look) { return Wrong(Mutant::FirstPieceIsWay) ? 0.0f : look.beyond; }

// Whether the order walks on after its present spline: that one ends at a take-off, or with one move packet's piece
inline bool WayGoesOn(Look const& look)
{
    return look.splineRuns && (Beyond(look) < 0.0f || Beyond(look) > ARRIVED_YARDS);
}

// What is left of the walk's whole way while its spline runs; YARDS_UNKNOWN when that is not known
inline float LeftYards(Look const& look)
{
    return Beyond(look) < 0.0f ? YARDS_UNKNOWN : look.leftMs / 1000.0f * look.velocity + Beyond(look);
}

// ... and the time it takes at the present speed; the spline's alone when the rest is not known
inline std::uint32_t LeftMs(Look const& look)
{
    if (!WayGoesOn(look) || Beyond(look) < 0.0f || look.velocity <= 0.0f)
        return look.leftMs;
    return look.leftMs + static_cast<std::uint32_t>(Beyond(look) / look.velocity * 1000.0f);
}

// Whether an action's walk keeps an action's order of this priority waiting. A lower one waits while the order runs; an
// equal one only while the bot moves, so that who asks anew each moment does not order the walk anew each moment, and
// Order::leadMs less.
// A follow and a chase have no end of their own and keep nobody waiting; the layer's moves are asked of the layer
inline bool WalkKeeps(MoveRecord const& record, MovementPriority priority, Look const& look)
{
    if (!Runs(record, look) || (record.asked.owner != Owner::Action && !Wrong(Mutant::LayerWaits)) ||
        (!HasPlace(record.asked.word) && !Wrong(Mutant::FollowWaits)))
        return false;
    if (record.released && !Wrong(Mutant::ReleasedWaits))
        return false;
    bool const ends =
        look.splineRuns && !WayGoesOn(look) && look.leftMs < record.asked.leadMs && !Wrong(Mutant::LeadIgnored);
    if (priority < record.asked.priority)
        return (look.splineRuns || !Wrong(Mutant::LowerPassesStanding)) && !(ends && Wrong(Mutant::LeadFreesLower));
    return priority == record.asked.priority && (look.splineRuns || Wrong(Mutant::StandingWaits)) && !ends &&
           !Wrong(Mutant::EqualWaitsNot);
}

// The question of the callers (IsWaitingForLastMove)
inline bool WaitsForLast(MoveRecord const& record, Hold const& hold, MovementPriority priority, Look const& look,
                         std::uint32_t nowMs)
{
    return HoldKeeps(hold, priority, nowMs) || WalkKeeps(record, priority, look);
}

// The same question at the launch of a move to another place. A walk keeps an equal order waiting for `boundMs` at the
// most: a bot whose goal changed must not walk a long way to the old one first. `renews`: the caller's own walk after a
// moving target is due for a new point (TrackRefreshDue); it passes that walk, but no hold and no higher order
inline bool LaunchWaits(MoveRecord const& record, Hold const& hold, MovementPriority priority, Look const& look,
                        std::uint32_t nowMs, std::uint32_t boundMs, bool renews)
{
    if (HoldKeeps(hold, priority, nowMs) && !(renews && Wrong(Mutant::RenewalPassesHold)))
        return true;
    if (!WalkKeeps(record, priority, look))
        return false;
    if (priority < record.asked.priority)
        return !(renews && Wrong(Mutant::RenewalPassesHigher));
    bool const within =
        Wrong(Mutant::LaunchBoundIsAbsolute) ? record.atMs + boundMs > nowMs : nowMs - record.atMs < boundMs;
    return !renews && (within || Wrong(Mutant::LaunchWaitsOn));
}

// The hold once a follow or a chase takes the place of a walk that keeps others waiting: they wait on for what the walk
// had left, within the bound of a launch. Without it an action that walks to a point, and follows while that is
// refused, would give the two orders in turn at each check
inline Hold HoldForWalk(MoveRecord const& record, Hold const& hold, Look const& look, std::uint32_t nowMs,
                        std::uint32_t boundMs)
{
    std::uint32_t const passedMs = nowMs - record.atMs;
    if (!WalkKeeps(record, record.asked.priority, look) || passedMs >= boundMs || Wrong(Mutant::FollowFreesWaiters))
        return hold;
    std::uint32_t const leftMs = LeftMs(look);
    std::uint32_t const waitMs = Wrong(Mutant::FollowHoldsWholeWalk) ? leftMs : std::min(leftMs, boundMs - passedMs);
    return SetHold(hold, waitMs, record.asked.priority, nowMs);
}

// Whether a move at `atMs` (0: none) is recent enough that the same place again is a repeat (IsDuplicateMove)
inline bool RepeatsWithin(std::uint32_t atMs, std::uint32_t windowMs, std::uint32_t nowMs)
{
    if (!atMs && !Wrong(Mutant::RepeatWithoutMove))
        return false;
    return Wrong(Mutant::RepeatIsAbsolute) ? atMs + windowMs >= nowMs : nowMs - atMs <= windowMs;
}

// ---- The record's one writer ----

// Notes what the door did. Only a move or a stop that was made changes the record: not a refused or repeated order, and
// not a turn. `look` is the one the answer came from; `launch` counts only for a move
inline void Note(MoveRecord& record, Order const& order, std::string_view name, Answer answer, Look const& look,
                 Launch const& launch)
{
    if (answer != Answer::Made && !Wrong(Mutant::RefusedStamps))
        return;
    if (!IsLaunch(order.word))
    {
        if (order.word == Word::Turn && !Wrong(Mutant::TurnStops))
            return;
        Close(record, look);
        // A stop with nothing left to end belongs to no order
        if (record.end != End::Runs)
            return;
        record.stopOwner = order.owner;
        record.stopSource = order.source;
        if (record.order && FliesOnWay(record, look) && !record.stopArc && !Wrong(Mutant::StopInAirLost))
            record.stopArc = look.controlled;
        return;
    }
    std::uint32_t const number = Wrong(Mutant::NumberKept) && record.order ? record.order : launch.order;
    std::uint32_t const launches = record.launch + 1;
    std::uint32_t const stopArc = Wrong(Mutant::StopOutlivesOrder) ? record.stopArc : 0;
    record = MoveRecord{};
    record.stopArc = stopArc;
    record.launch = launches;
    record.wayEnd = launch.wayEnd;
    record.asked = order;
    std::copy_n(name.begin(), std::min(name.size(), NAME_SIZE - 1), record.name.begin());
    record.order = number;
    record.spline = launch.order && !Wrong(Mutant::SplineIsIdentity) ? 0 : launch.spline;
    record.atMs = launch.atMs;
    record.end = End::Runs;
}

// ---- The layer's look at a walk ----

// Whether the door arms it after this answer: at each launch, and at each repeat of an order that runs. The look goes
// to rest when the bot stands, so a long follow or a walk that paused needs the repeat
inline bool ArmsWatch(Word word, Answer answer)
{
    return (answer == Answer::Made && IsLaunch(word) && !Wrong(Mutant::LaunchUnwatched)) ||
           (answer == Answer::StillRuns && !Wrong(Mutant::RepeatUnwatched));
}

// ---- What the fight's step knows of the bot's moves ----

// What moves the bot now: the record, settled, beside the engine of the bot itself (the recorded order may be its
// vehicle's)
struct Moves
{
    MoveRecord record;
    bool runs = false;       // the recorded order moves its unit
    bool own = false;        // ... and that unit is the bot, not its vehicle
    bool generator = false;  // an order of the core runs, whoever gave it
    std::uint8_t generatorType = 0;
    bool spline = false;
    bool walks = false;  // the spline leads on from where the bot stands; a turn's does not
    float yards = 0.0f;  // left of the order's whole way (LeftYards)
};

// What the step keeps between two looks. Another's move has the bot until its end; a launch of an action and a stop by
// anybody else keep the footwork waiting for a second (`pauseMs`, 0: none)
struct FightLook
{
    std::uint32_t seenLaunch = 0;  // the last launch and the last ended one that were taken in
    std::uint32_t seenEnd = 0;
    std::uint32_t pathLaunch = 0;  // the path that an action ordered for the fight (0: none)
    bool path = false;             // ... and it moved the bot at the last look
    bool other = false;            // so did another's move, of this generator and since then
    std::uint8_t otherGenerator = 0;
    std::uint32_t otherSinceMs = 0;
    std::uint32_t askedMs = 0;  // an action asked while the bot stood: a move, or a stop with nothing to stop
    std::uint32_t pauseMs = 0;
    std::uint32_t stillLaunch = 0;  // the order that walks no more, and since when (0: it walks)
    std::uint32_t stillMs = 0;
};

inline bool LayerMoves(Moves const& now) { return now.runs && now.own && now.record.asked.owner == Owner::Layer; }

inline bool PathMoves(FightLook const& kept, Moves const& now)
{
    return now.runs && now.own && now.record.asked.owner == Owner::Action && kept.pathLaunch &&
           now.record.launch == kept.pathLaunch && !Wrong(Mutant::PathIsAnother);
}

// The layer's jump is an order of the core; beside its bare splines any order is another's
inline bool OtherMoves(FightLook const& kept, Moves const& now)
{
    bool const layerJumps = LayerMoves(now) && now.record.order && !Wrong(Mutant::LayerJumpIsAnother);
    return ((now.generator && !layerJumps) || (now.spline && !LayerMoves(now))) && !PathMoves(kept, now);
}

// A pause runs from the latest move or stop
inline void Pause(FightLook& kept, std::uint32_t atMs)
{
    atMs = std::max<std::uint32_t>(atMs, 1);
    if (!kept.pauseMs || static_cast<std::int32_t>(atMs - kept.pauseMs) > 0 || Wrong(Mutant::PauseGoesBack))
        kept.pauseMs = atMs;
}

// The fight begins or ends, or a place is named: what was before pauses nothing. An order that runs is watched on
inline void Begin(FightLook& kept, Moves const& now)
{
    kept = FightLook{};
    if (!Wrong(Mutant::OldLaunchPauses))
        kept.seenLaunch = now.record.launch;
    if (now.record.end != End::Runs && !Wrong(Mutant::OldEndPauses))
        kept.seenEnd = now.record.launch;
}

// An action's launch that the engine took is a real move
inline void TakeLaunch(FightLook& kept, Moves const& now)
{
    if (now.record.launch == kept.seenLaunch)
        return;
    kept.seenLaunch = now.record.launch;
    if (now.record.asked.owner == Owner::Action && !Wrong(Mutant::LaunchPausesNot))
        Pause(kept, now.record.atMs);
}

// The path was ordered: its launch is the fight's own
inline void TakePath(FightLook& kept, Moves const& now)
{
    if (!Wrong(Mutant::PathLaunchPauses))
        kept.seenLaunch = now.record.launch;
    if (!now.runs || !now.own || now.record.asked.owner != Owner::Action)
        return;
    kept.pathLaunch = now.record.launch;
    kept.path = true;
}

// Other code asked for a move or a stop that the door does not record, and may do it now. A bot that moves is stopped
// or led away; for one that stands the next look tells whether a move began
inline void TakeAsked(FightLook& kept, bool walks, std::uint32_t nowMs)
{
    if (walks || Wrong(Mutant::StandingStopPauses))
        Pause(kept, nowMs);
    else
        kept.askedMs = std::max<std::uint32_t>(nowMs, 1);
}

// The step's look at the bot's moves
inline void TakeMoves(FightLook& kept, Moves const& now, std::uint32_t nowMs)
{
    TakeLaunch(kept, now);

    // A root or a stun ends the walk at once, but the core keeps the order until it is over: the pause runs from where
    // the walk ended, else the bot would wait a second more after each of them
    if (now.walks || kept.stillLaunch != now.record.launch)
        kept.stillMs = 0;
    kept.stillLaunch = now.record.launch;
    if (!now.walks && !kept.stillMs)
        kept.stillMs = std::max<std::uint32_t>(nowMs, 1);

    // An end is taken once: the layer's order, or the path, that somebody else stopped
    MoveRecord const& r = now.record;
    if ((r.end == End::Stopped || r.end == End::EndedShort) &&
        (r.launch != kept.seenEnd || Wrong(Mutant::EndPausesAgain)))
    {
        kept.seenEnd = r.launch;
        bool const ours = r.asked.owner == Owner::Layer || (kept.pathLaunch && r.launch == kept.pathLaunch);
        bool const byOther = r.end == End::Stopped ? r.stopOwner != Owner::Layer || Wrong(Mutant::LayerStopPauses)
                                                   : !r.wayDone || Wrong(Mutant::ShortWayPauses);
        if (ours && byOther)
            Pause(kept, kept.stillMs && !Wrong(Mutant::EndPausesLate) ? kept.stillMs : nowMs);
    }

    kept.path = PathMoves(kept, now);
    bool const other = OtherMoves(kept, now);
    if (other && kept.askedMs && (now.generator || now.walks))
        Pause(kept, kept.askedMs);
    kept.askedMs = 0;
    // The clock goes by the kind of move, not by the order: a walk that is given anew each moment has had the bot since
    // its first
    if (other && (!kept.other || now.generatorType != kept.otherGenerator || Wrong(Mutant::ClockPerOrder)))
        kept.otherSinceMs = nowMs;
    kept.other = other;
    kept.otherGenerator = now.generatorType;
}
}  // namespace BotMotionRules

#endif
