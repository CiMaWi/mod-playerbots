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

#include "MovementPriority.h"
#include "SteeringRanks.h"
#include "SteeringRaw.h"

// The rules of the one door for a bot's movement: the record of its last order, how that order ended, who gives way to
// whom, and when the layer's look at a walk is armed. Game-free: the door reads the engine into a Look and does what
// the answer says. Proven by tests/bot-motion-selftest.cpp.
//
// The door's order of work: take a Look, ask Decide, do the order, then Note what was done. A stop is noted before it
// is done, so the end it causes finds its owner.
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
    Glide,   // a spline that dungeon code launches without an order of the core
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
    End end = End::None;
    std::uint32_t launch = 0;  // counts the bot's launches: a chase over a chase keeps the core's number
    Place wayEnd;              // where the way that was found ends: short of the place when no way leads there
    bool wayDone = false;      // the order ended there, wherever its place is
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
    std::uint32_t spline = 0;
    bool splineRuns = false;
    bool walks = false;     // ... and leads on from where the unit stands; a turn's does not
    bool otherMap = false;  // the bot left the map of the order: its place there says nothing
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

// A wait that an action asked for; ms 0: none
struct Hold
{
    std::uint32_t atMs = 0;
    std::uint32_t ms = 0;
    MovementPriority priority = MovementPriority::MOVEMENT_IDLE;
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

// ---- The record against the engine ----

// Whether the recorded order moves the bot now. The number is the identity: a running order launches new splines, and a
// new order may get the memory of the last one
inline bool OwnRuns(MoveRecord const& record, Look const& look)
{
    if (record.order && Wrong(Mutant::AddressIsIdentity))
        return look.running != 0;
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
    return one.word == other.word && one.target == other.target && same(one.place.x, other.place.x) &&
           same(one.place.y, other.place.y) && same(one.place.z, other.place.z) && same(one.distance, other.distance) &&
           same(one.angle, other.angle);
}

// A stop ends the spline alone: the order keeps its slot until the core's next update, or longer for a follow. So an
// order that was stopped is over for whoever asks next, although it has its number still
inline bool WasStopped(MoveRecord const& record)
{
    return record.stopOwner != Owner::None && !Wrong(Mutant::StoppedStillRuns);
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
    if (record.end != End::Runs || !record.order || !look.walks || !OwnRuns(record, look) || Wrong(Mutant::StopLasts))
        return;
    record.stopOwner = Owner::None;
    record.stopSource = 0;
}

inline bool StillRuns(MoveRecord const& record, Order const& order, Look const& look)
{
    return IsLaunch(order.word) && SameOrder(record.asked, order) && OwnRuns(record, look) && !WasStopped(record);
}

// ---- The answer ----

inline bool Holds(Hold const& hold, std::uint32_t nowMs) { return nowMs - hold.atMs < hold.ms; }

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
    if (byPriority && Holds(hold, nowMs) &&
        (order.priority < hold.priority || (order.priority == hold.priority && !Wrong(Mutant::HoldYieldsToEqual))))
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
        return;
    }
    std::uint32_t const number = Wrong(Mutant::NumberKept) && record.order ? record.order : launch.order;
    std::uint32_t const launches = record.launch + 1;
    record = MoveRecord{};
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
};

inline bool Runs(MoveRecord const& record, Look const& look)
{
    return record.end == End::Runs && OwnRuns(record, look) && !WasStopped(record);
}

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

inline bool OtherMoves(FightLook const& kept, Moves const& now)
{
    return (now.generator || (now.spline && !LayerMoves(now))) && !PathMoves(kept, now);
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
