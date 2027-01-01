/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FAILEDATTEMPTRULES_H
#define _PLAYERBOT_FAILEDATTEMPTRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "WorldTravelRules.h"

// Travel's record of failed attempts (WT64c; INTERFACE 5), Player-free: one per bot, in memory, fresh at logout and
// where the RPG memos reset. Travel writes it at the typed end of a leg or a trip from the one cause table below;
// GoTo, the route request, the planner (the last two through a plain copy, CONTRACT C3) and the pickers (Offered,
// KeepOffered: the grind, camp, flight and wander npc picks, PA32) read it.
// tests/failed-attempts-selftest.cpp checks the rules. Rules is a set of static functions so the selftest's mutants
// can break one of them; the server uses Rules itself.
namespace FailedAttempts
{
using WorldTravel::SightPoint;

constexpr std::size_t MAX_ENTRIES = 16;
constexpr float PLACE_YARDS = 10.0f;  // a place, and each end of a walk off the graph, matches within this
constexpr float AREA_YARDS = 150.0f;  // the ground a bot gave up because of a player (world PvP WP68) [E]
constexpr std::string_view ABORT_PREFIX = "abort:";
constexpr std::string_view NO_START_WORD = "no_start";  // a route's start refused at the bot's spot (pathing PA160)
// Planner-8 PQ14 (PQ.10): the bot's spot, whose ways out are refused (TravelRoute::ShutIn). Kind::Start's entry with a
// given life (NoteShutIn): until the first of those ways opens, SHUT_IN_MAX_MS at most and SHUT_IN_MIN_MS at least, so
// that the trip's end is read while it lives
constexpr std::string_view SHUT_IN_WORD = "shut_in";
constexpr std::uint32_t SHUT_IN_MAX_MS = 10 * 60 * 1000;
constexpr std::uint32_t SHUT_IN_MIN_MS = 5 * 1000;
constexpr std::string_view WAY_BLOCKED_WORD = "way_blocked";  // a walk given up at a creature (awareness AS18c)
constexpr std::string_view AREA_CAUSE = "player_near";        // a place given up because of a player (world PvP WP68)

enum class Kind : std::uint8_t
{
    Place,
    Link,  // a link of the travel graph, either way
    Walk,  // a walk off the graph, from its first point to its second
    Way,
    Start,  // a spot where no route starts (no_start, pathing PA160; shut_in): it refuses there a start that asks a
            // route
    Area    // ground the bot gave up (world PvP WP68): no pick takes a place in it; starts, walks and routes stay
};

enum class Way : std::uint8_t
{
    Flying,
    Hearthstone,
    ClassTeleport,  // a class teleport (TravelRoute::CLASS_TELEPORTS): every one the bot knows
    TalkFlight      // the flight a creature's talk offers the bot (TravelRoute::TALK_FLIGHTS)
};

struct Key
{
    Kind kind{Kind::Place};
    SightPoint from;  // a place's point; a walk's first point
    SightPoint to;    // a walk's second point
    std::uint32_t fromNode{0};
    std::uint32_t toNode{0};
    Way way{Way::Flying};
    // A place where the bot stood (off_mesh, takeoff), or a walk refused where it began at the bot's own spot (PA56):
    // it refuses a start within PLACE_YARDS of from
    bool spot{false};
};

struct Entry
{
    Key key;
    std::string_view cause;   // the cause table's word (a literal)
    std::uint32_t lastMs{0};  // getMSTime() of the last failure
    std::uint32_t liveMs{0};  // the expiry after lastMs, fixed when written
    std::uint32_t repeats{0};
    bool given{false};  // its life was given (shut_in, way_blocked): a failure after it starts afresh, never doubles
};

struct Record
{
    std::array<Entry, MAX_ENTRIES> entries{};
    std::size_t count{0};
};

// What failed, as the writer knows it at the end
enum class Leg : std::uint8_t
{
    None,          // a trip's end without a leg (no_route, not_bound)
    GraphWalk,     // a walk along a graph link
    OffGraphWalk,  // a walk off the graph
    LocalPiece,    // GoTo's local move to a place
    Ride,          // a transport leg
    Portal,
    Taxi,
    Fly,
    Hearth,
    Teleport,   // a class teleport leg
    TalkFlight  // a flight leg that a creature's talk starts: no graph link
};

struct Failure
{
    Leg leg{Leg::None};
    std::uint32_t fromNode{0};  // the graph link of a graph walk, a ride, a portal, a taxi path or an air link
    std::uint32_t toNode{0};
    SightPoint walkFrom;  // a walk off the graph
    SightPoint walkTo;
    SightPoint goal;      // the trip's goal, a local piece's place, the inn
    SightPoint spot;      // where the bot stood
    bool airLink{false};  // a fly leg along an air link of the graph
    bool onMesh{true};    // the bot stood on the mesh (the stuck book's condition)
    // A walk off the graph that began where the bot stood (its leg's first piece, TravelLegs::FailureOf; an order's
    // walk from the bot, TravelLegs::RefusedOrderWalk)
    bool startSide{false};
    // The walk was refused because the goal itself is out of every walk's reach (TravelLegs::GoalUnreachable): a
    // refused walk's entry is the goal's place, not the walk or the spot (pathing-2 PB13c)
    bool goalFault{false};
};

// Which entry a cause writes. On a fly leg every leg target writes the way flying (a fly leg that fails otherwise)
enum class Target : std::uint8_t
{
    None,
    Leg,      // the failed leg's own key: the link of a graph walk, ride, portal or taxi; the walk off the graph; a
              // local piece's place; the hearthstone on a hearth leg
    Walk,     // as Leg, on a walk only (a death)
    Ride,     // as Leg, on a ride only (a timeout of any other leg is the bot's own)
    Goal,     // the place of the goal
    Spot,     // the place where the bot stood
    Start,    // the bot's spot as a route's start (no_start, pathing PA160): no place, no goal
    Takeoff,  // the air link of a fly leg along one, else the spot
    Refusal,  // as Leg; a walk off the graph refused at the bot's spot also refuses starts (PA56); goalFault: as Goal
    Area      // the ground around the goal, which here is the place the bot gave up
};

inline constexpr std::string_view DIVE_DEEP_WORD = "dive_deep";

struct CauseRow
{
    std::string_view word;
    Target target;
    bool stuckBook;        // a report for the global stuck book (on a graph link, of a bot on the mesh)
    bool sameLife{false};  // the entry's life never doubles (Rules::GivenMs)
};

// One row per word of the leg's reasons (TravelLegs::FailWord), the local Stuck causes (WorldTravel::StuckCauseWord),
// a trip's own ends and every word of GoTo::CAUSES. A new cause is a new row
inline constexpr CauseRow CAUSES[] = {
    {"no_path", Target::Leg, true},
    {"no_walk", Target::Refusal, false},
    {"no_progress", Target::Leg, true},
    {"stuck", Target::Leg, true},    // a leg's no_progress
    {"stalled", Target::Leg, true},  // a trip's no_progress
    {"door_or_elevator", Target::Leg, true},
    {"unreachable_poi", Target::Goal, false},
    {"dive_blocked", Target::Goal, false},  // water-movement WM8b: no way through the water to the place
    {DIVE_DEEP_WORD, Target::Goal, false},  // none that one breath allows (OfTheMoment)
    {"no_water", Target::Goal, false},      // the place is in water without boxes
    {"no_route", Target::Goal, false},
    {"off_mesh", Target::Spot, false},
    {"no_start", Target::Start, false},    // a route whose start reached no graph node (PA160): the bot's spot
    {SHUT_IN_WORD, Target::Start, false},  // every way out of the bot's spot is refused (planner-8 PQ14)
    {"death", Target::Walk, false},
    {"timeout", Target::Ride, false},
    {"transport_lost", Target::Leg, false},
    {"no_exit", Target::Leg, false},
    {"no_crossing", Target::Leg, false},
    {"crossing_failed", Target::Leg, false},
    {"portal", Target::Leg, false},
    {"no_arrival", Target::Leg, false},  // a portal leg that did not put the bot at its arrival: its link (PA164)
    // awareness AS18c: no way round a creature: the link or the piece on
    {WAY_BLOCKED_WORD, Target::Leg, false, true},
    {"portal_refused", Target::None, false},  // dungeons-4 WJ16b: the door refused the bot, no link is at fault
    {"taxi", Target::Leg, false},
    {"fare", Target::Leg, false},
    {"landing", Target::Leg, false},
    {"moved", Target::None, false},  // a near teleport moved the bot: nothing failed at a place
    {"takeoff", Target::Takeoff, false},
    {"hearth", Target::Leg, false},
    {"teleport", Target::Leg, false},  // a class teleport leg: every class teleport (Way::ClassTeleport)
    {"not_bound", Target::Goal, false},
    {"trip_deaths", Target::Goal, false},  // the trip's third death (its leg's own death row is separate)
    {"inn_failed", Target::Goal, false},   // the inn trip's event word for not_bound
    {"inn_no_walk", Target::Goal, false},  // an inn trip's no_walk end: the inn's place (its no_walk row keys the walk)
    {"gather_no_walk", Target::Goal, false},  // a gather circuit's walk ended no_walk: the stop's place (WPC9)
    {"on_transport", Target::None, false},
    {"fell_or_swimming", Target::None, false},
    {"stuck_aboard", Target::None, false},
    {"other", Target::None, false},
    {"no_answer", Target::None, false},
    {"no_service", Target::None, false},
    {"wrong_map", Target::None, false},
    {"unsupported", Target::None, false},
    {"deadline", Target::None, false},
    {"held", Target::None, false},
    {"stopped", Target::None, false},
    {"sick", Target::None, false},
    {"danger", Target::None, false},  // awareness AW37b, AW38b: they write the goal themselves (trip_deaths)
    {AREA_CAUSE, Target::Area, false},
    {"order", Target::None, false},
    {"interrupted", Target::None, false},
    {"reset", Target::None, false},
    {"status", Target::None, false},   // a follow trip a status's trip replaced (pathing PA170)
    {"ghost", Target::None, false},    // a trip a ghost's trip replaced (pathing-instances PI8)
    {"revived", Target::None, false},  // a ghost's trip, at the revive (PI8)
    {"near", Target::None, false},     // a follow trip dropped for a near way (pathing PA170)
    {"abandoned", Target::None, false},
    {"arrived", Target::None, false},
    {"finished", Target::None, false},
    {"none", Target::None, false},
};

// A word bare or as a trip's abort source ("abort:no_route"); nullptr for a word without a row (it writes nothing)
constexpr CauseRow const* FindCause(std::string_view word)
{
    if (word.substr(0, ABORT_PREFIX.size()) == ABORT_PREFIX)
        word.remove_prefix(ABORT_PREFIX.size());
    for (CauseRow const& row : CAUSES)
        if (row.word == word)
            return &row;
    return nullptr;
}

// A dive refused to a bot short of breath says nothing of the place: with a full one the way can be short enough
constexpr bool OfTheMoment(std::string_view word, bool shortOfBreath)
{
    CauseRow const* const row = FindCause(word);
    return shortOfBreath && row && row->word == DIVE_DEEP_WORD;
}

enum class Phase : std::uint8_t
{
    Live,    // refused
    Repeat,  // expired, but a failure now is a repeat
    Gone     // a failure now starts afresh; the slot is free
};

enum class Noted : std::uint8_t
{
    Added,
    Repeated,
    AlreadyLive
};

// What a start refused at its spot gets (Rules::RescueOf)
enum class Rescue : std::uint8_t
{
    None,
    Snap,  // the short move onto joined floor alone
    Full   // the off-mesh recovery, its hearthstone first
};

inline Key LinkKey(Failure const& failure)
{
    Key key;
    key.kind = Kind::Link;
    key.fromNode = failure.fromNode;
    key.toNode = failure.toNode;
    return key;
}

struct Rules
{
    // StuckAvoidSeconds << repeats, at most STUCK_REPEAT_MAX repeats (10, 20, 40, 80 min at 600 s)
    static std::uint32_t LiveMs(std::uint32_t baseMs, std::uint32_t repeats)
    {
        return WorldTravel::StuckAvoidMs(baseMs, repeats);
    }

    // Wrap-safe: the age is the difference to now
    static Phase PhaseOf(Entry const& entry, std::uint32_t nowMs)
    {
        std::uint32_t const age = nowMs - entry.lastMs;
        if (age < entry.liveMs)
            return Phase::Live;
        if (!entry.given && static_cast<std::uint64_t>(age) < 2ull * entry.liveMs)
            return Phase::Repeat;
        return Phase::Gone;
    }

    // A live entry is never tried: a failure of it is the same failure told twice, and it stays as it was
    static bool TakesFailure(Phase phase) { return phase != Phase::Live; }

    static std::uint32_t NextRepeats(Phase phase, std::uint32_t repeats)
    {
        return phase == Phase::Repeat ? std::min(repeats + 1, WorldTravel::STUCK_REPEAT_MAX) : 0;
    }

    // The life of an entry that counts no repeat: a creature that shut a way says nothing of the link, and the next
    // give-up there holds as long as the first (planner-8 PQ14b, PQ.10)
    static std::optional<std::uint32_t> GivenMs(CauseRow const& row, std::uint32_t baseMs)
    {
        return row.sameLife ? std::optional(baseMs) : std::nullopt;
    }

    // The life of a shut_in entry whose first way out opens at opensMs (planner-8 PQ14); wrap-safe
    static std::uint32_t ShutInMs(std::uint32_t opensMs, std::uint32_t nowMs)
    {
        std::int32_t const leftMs = static_cast<std::int32_t>(opensMs - nowMs);
        return leftMs <= 0 ? SHUT_IN_MIN_MS
                           : std::clamp(static_cast<std::uint32_t>(leftMs), SHUT_IN_MIN_MS, SHUT_IN_MAX_MS);
    }

    static bool Near(SightPoint const& a, SightPoint const& b) { return WorldTravel::WithinSight(a, b, PLACE_YARDS); }

    static bool InArea(Key const& key, SightPoint const& place)
    {
        return key.kind == Kind::Area && WorldTravel::WithinSight(key.from, place, AREA_YARDS);
    }

    static bool SameKey(Key const& stored, Key const& asked)
    {
        if (stored.kind != asked.kind)
            return false;
        switch (stored.kind)
        {
            case Kind::Place:
                // A goal and a spot no trip starts at are two entries: only the spot refuses a start (RefusesStart)
                return stored.spot == asked.spot && Near(stored.from, asked.from);
            case Kind::Start:
                return Near(stored.from, asked.from);
            case Kind::Link:
                return (stored.fromNode == asked.fromNode && stored.toNode == asked.toNode) ||
                       (stored.fromNode == asked.toNode && stored.toNode == asked.fromNode);
            case Kind::Walk:
                return Near(stored.from, asked.from) && Near(stored.to, asked.to);
            case Kind::Way:
                return stored.way == asked.way;
            case Kind::Area:
                return InArea(stored, asked.from);
        }
        return false;
    }

    // The slot a new key takes: a free one, a gone entry's, else the oldest last failure's
    static std::size_t SlotFor(Record const& record, std::uint32_t nowMs)
    {
        if (record.count < MAX_ENTRIES)
            return record.count;
        std::size_t oldest = 0;
        for (std::size_t i = 0; i < record.count; ++i)
        {
            if (PhaseOf(record.entries[i], nowMs) == Phase::Gone)
                return i;
            if (nowMs - record.entries[i].lastMs > nowMs - record.entries[oldest].lastMs)
                oldest = i;
        }
        return oldest;
    }

    static std::optional<Key> KeyFor(Target target, Failure const& failure)
    {
        Key key;
        switch (target)
        {
            case Target::None:
                return std::nullopt;
            case Target::Goal:
                key.from = failure.goal;
                return key;
            case Target::Area:
                key.kind = Kind::Area;
                key.from = failure.goal;
                return key;
            case Target::Spot:
                key.from = failure.spot;
                key.spot = true;
                return key;
            case Target::Start:
                key.kind = Kind::Start;
                key.from = failure.spot;
                key.spot = true;
                return key;
            case Target::Takeoff:
                if (failure.leg == Leg::Fly && failure.airLink)
                    return LinkKey(failure);
                key.from = failure.spot;
                key.spot = true;
                return key;
            case Target::Leg:
            case Target::Walk:
            case Target::Ride:
            case Target::Refusal:
                break;
        }
        if (target == Target::Refusal && failure.goalFault)
        {
            key.from = failure.goal;
            return key;
        }
        if (failure.leg == Leg::Fly)
        {
            key.kind = Kind::Way;
            key.way = Way::Flying;
            return key;
        }
        if (target == Target::Walk && failure.leg != Leg::GraphWalk && failure.leg != Leg::OffGraphWalk)
            return std::nullopt;
        if (target == Target::Ride && failure.leg != Leg::Ride)
            return std::nullopt;
        switch (failure.leg)
        {
            case Leg::GraphWalk:
            case Leg::Ride:
            case Leg::Portal:
            case Leg::Taxi:
                return LinkKey(failure);
            case Leg::OffGraphWalk:
                key.kind = Kind::Walk;
                key.from = failure.walkFrom;
                key.to = failure.walkTo;
                key.spot = target == Target::Refusal && failure.startSide;
                return key;
            case Leg::LocalPiece:
                key.from = failure.goal;
                return key;
            case Leg::Hearth:
                key.kind = Kind::Way;
                key.way = Way::Hearthstone;
                return key;
            case Leg::Teleport:
                key.kind = Kind::Way;
                key.way = Way::ClassTeleport;
                return key;
            case Leg::TalkFlight:
                key.kind = Kind::Way;
                key.way = Way::TalkFlight;
                return key;
            default:
                return std::nullopt;
        }
    }

    static bool ReachesStuckBook(CauseRow const& row, Failure const& failure)
    {
        return row.stuckBook && failure.leg == Leg::GraphWalk && failure.onMesh;
    }

    // Only a spot the bot stood at refuses a start (a place entry's point, a refused walk's first point); every place
    // entry refuses a goal near it. A no_start entry (Kind::Start, pathing PA160) says only that no route starts at its
    // spot: it refuses there a start that asks a route (a trip, a pick) and nothing the local mesh carries without a
    // graph node (an approach, a visit in reach), and no goal. The other spot entries (off_mesh, takeoff, a walk
    // refused at its start) refuse every start
    static bool RefusesStart(Key const& key, bool asksRoute)
    {
        return key.spot && (asksRoute || key.kind != Kind::Start);
    }

    // A route refused at its start (no_start, pathing PA160) is the bot's spot's entry. On a floor the mesh joined to
    // none of the start's scanned nodes, and not aboard a vessel or a lift, the bot is helped: at the first refusal by
    // the short move onto joined floor, only where it stands still on solid ground (pathing-2 PB.10: a deck, a lift's
    // car or a fall is no spot that lasts); refused there again once the entry expired (its repeat), by the off-mesh
    // recovery with its hearthstone first
    static Rescue RescueOf(Noted noted, bool joinsNone, bool rider, bool standsSolid)
    {
        if (noted == Noted::AlreadyLive || !joinsNone || rider)
            return Rescue::None;
        if (noted == Noted::Repeated)
            return Rescue::Full;
        return standsSolid ? Rescue::Snap : Rescue::None;
    }

    // A pick (PA32) offers a place unless the record refuses it (PickRefusedBy) or refuses every start
    // where the bot stands (a live spot entry: off_mesh, takeoff; a walk refused at its start, PA56), as GoTo's step 2
    // would refuse the walk at once
    static bool Offers(bool placeRefused, bool startRefused) { return !placeRefused && !startRefused; }

    static void Reset(Record& record) { record.count = 0; }
};

// A failure of key at nowMs. The matching entry with the latest failure decides: live, it stays as it was; in its
// repeat window, the repeat count rises; else, and for a new key, the entry starts afresh. `givenMs`: the entry's life,
// where the writer knows it: it counts no repeat
template <typename R = Rules>
Noted Note(Record& record, Key const& key, std::string_view cause, std::uint32_t nowMs, std::uint32_t baseMs,
           std::optional<std::uint32_t> givenMs = std::nullopt)
{
    Entry* match = nullptr;
    for (std::size_t i = 0; i < record.count; ++i)
    {
        Entry& entry = record.entries[i];
        if (R::SameKey(entry.key, key) && (!match || nowMs - entry.lastMs < nowMs - match->lastMs))
            match = &entry;
    }
    Phase const phase = match ? R::PhaseOf(*match, nowMs) : Phase::Gone;
    if (!R::TakesFailure(phase))
        return Noted::AlreadyLive;
    if (!match)
    {
        std::size_t const slot = R::SlotFor(record, nowMs);
        if (slot == record.count)
            ++record.count;
        match = &record.entries[slot];
    }
    if (givenMs)
    {
        *match = Entry{key, cause, nowMs, *givenMs, 0, true};
        return Noted::Added;
    }
    std::uint32_t const repeats = R::NextRepeats(phase, match->repeats);
    *match = Entry{key, cause, nowMs, R::LiveMs(baseMs, repeats), repeats};
    return phase == Phase::Repeat ? Noted::Repeated : Noted::Added;
}

// The writer's one call at a typed end: the cause's row picks the entry (none for an unknown word)
template <typename R = Rules>
std::optional<Noted> NoteFailure(Record& record, std::string_view word, Failure const& failure, std::uint32_t nowMs,
                                 std::uint32_t baseMs)
{
    CauseRow const* row = FindCause(word);
    if (!row)
        return std::nullopt;
    std::optional<Key> const key = R::KeyFor(row->target, failure);
    if (!key)
        return std::nullopt;
    return Note<R>(record, *key, row->word, nowMs, baseMs, R::GivenMs(*row, baseMs));
}

// Planner-8 PQ14: the bot's spot is shut in until opensMs (TravelRoute::Result::linkOpensMs): one entry however many
// goals are asked from there, and none at a goal
template <typename R = Rules>
Noted NoteShutIn(Record& record, SightPoint const& spot, std::uint32_t opensMs, std::uint32_t nowMs)
{
    Key key;
    key.kind = Kind::Start;
    key.from = spot;
    key.spot = true;
    std::uint32_t const liveMs = R::ShutInMs(opensMs, nowMs);
    return Note<R>(record, key, SHUT_IN_WORD, nowMs, liveMs, liveMs);
}

// The start entries at a spot go when a rescue moved the bot from it onto joined floor (pathing-2 PB13b): the floor it
// stands on now is often within PLACE_YARDS of the spot, and the entry would refuse the trip it was moved for
template <typename R = Rules>
void ForgetStart(Record& record, SightPoint const& spot)
{
    std::size_t kept = 0;
    for (std::size_t i = 0; i < record.count; ++i)
        if (record.entries[i].key.kind != Kind::Start || !R::Near(record.entries[i].key.from, spot))
            record.entries[kept++] = record.entries[i];
    record.count = kept;
}

template <typename R = Rules>
bool ReachesStuckBook(std::string_view word, Failure const& failure)
{
    CauseRow const* row = FindCause(word);
    return row && R::ReachesStuckBook(*row, failure);
}

template <typename R = Rules>
bool IsRefused(Record const& record, Key const& key, std::uint32_t nowMs)
{
    for (std::size_t i = 0; i < record.count; ++i)
        if (R::SameKey(record.entries[i].key, key) && R::PhaseOf(record.entries[i], nowMs) == Phase::Live)
            return true;
    return false;
}

// The cause of a live place entry within PLACE_YARDS of a goal; empty when none refuses it
template <typename R = Rules>
std::string_view IsPlaceRefused(Record const& record, SightPoint const& place, std::uint32_t nowMs)
{
    for (std::size_t i = 0; i < record.count; ++i)
    {
        Entry const& entry = record.entries[i];
        // Spots too: no goal beside a spot where no trip starts
        if (entry.key.kind == Kind::Place && R::Near(entry.key.from, place) && R::PhaseOf(entry, nowMs) == Phase::Live)
            return entry.cause;
    }
    return {};
}

// How long the live place entries within PLACE_YARDS of a goal still refuse it; none: no such entry
template <typename R = Rules>
std::optional<std::uint32_t> PlaceRefusedMs(Record const& record, SightPoint const& place, std::uint32_t nowMs)
{
    std::optional<std::uint32_t> leftMs;
    for (std::size_t i = 0; i < record.count; ++i)
    {
        Entry const& entry = record.entries[i];
        if (entry.key.kind == Kind::Place && R::Near(entry.key.from, place) && R::PhaseOf(entry, nowMs) == Phase::Live)
            leftMs = std::max(leftMs.value_or(0), entry.lastMs + entry.liveMs - nowMs);
    }
    return leftMs;
}

// How long the way last given up at a creature (way_blocked: its link, or its walk off the graph) is still refused: the
// newest live entry whose failure is at most withinMs old; none: no such entry (planner-8 PQ14b)
template <typename R = Rules>
std::optional<std::uint32_t> WayBlockedMs(Record const& record, std::uint32_t nowMs, std::uint32_t withinMs)
{
    Entry const* newest = nullptr;
    for (std::size_t i = 0; i < record.count; ++i)
    {
        Entry const& entry = record.entries[i];
        if (entry.cause == WAY_BLOCKED_WORD && R::PhaseOf(entry, nowMs) == Phase::Live &&
            nowMs - entry.lastMs <= withinMs && (!newest || nowMs - entry.lastMs < nowMs - newest->lastMs))
            newest = &entry;
    }
    return newest ? std::optional(newest->lastMs + newest->liveMs - nowMs) : std::nullopt;
}

// The cause of a live entry that keeps a pick from a place: one that refuses the place itself, or ground the bot gave
// up around it (Kind::Area). A walk or a route the bot is on asks IsPlaceRefused: it may cross that ground
template <typename R = Rules>
std::string_view PickRefusedBy(Record const& record, SightPoint const& place, std::uint32_t nowMs)
{
    for (std::size_t i = 0; i < record.count; ++i)
        if (R::InArea(record.entries[i].key, place) && R::PhaseOf(record.entries[i], nowMs) == Phase::Live)
            return record.entries[i].cause;
    return IsPlaceRefused<R>(record, place, nowMs);
}

// The middles of the grounds the bot gave up: a plain copy for the planner's snapshot
template <typename R = Rules>
std::vector<SightPoint> LiveAreas(Record const& record, std::uint32_t nowMs)
{
    std::vector<SightPoint> areas;
    for (std::size_t i = 0; i < record.count; ++i)
        if (record.entries[i].key.kind == Kind::Area && R::PhaseOf(record.entries[i], nowMs) == Phase::Live)
            areas.push_back(record.entries[i].key.from);
    return areas;
}

inline bool InAnyArea(std::vector<SightPoint> const& areas, SightPoint const& place)
{
    return std::any_of(areas.begin(), areas.end(),
                       [&place](SightPoint const& area) { return WorldTravel::WithinSight(area, place, AREA_YARDS); });
}

// The cause of a live entry that refuses a start within PLACE_YARDS of spot: a spot the bot stood at (off_mesh,
// takeoff) or a walk refused where it began at the bot's spot (no_walk, PA56), and for a start that asks a route a
// spot where none starts (no_start, PA160; shut_in; Rules::RefusesStart); empty when none does. No trip starts there,
// so the bot's next act is one that leaves the spot without a trip, or the entry's expiry
template <typename R = Rules>
std::string_view StartRefusedBy(Record const& record, SightPoint const& spot, std::uint32_t nowMs,
                                bool asksRoute = true)
{
    for (std::size_t i = 0; i < record.count; ++i)
    {
        Entry const& entry = record.entries[i];
        if (R::RefusesStart(entry.key, asksRoute) && R::Near(entry.key.from, spot) &&
            R::PhaseOf(entry, nowMs) == Phase::Live)
            return entry.cause;
    }
    return {};
}

// The abort source of a trip that a live entry refusing a start (StartRefusedBy) ends before its first ask (pathing
// G547): the entry's word, of the five words whose entry refuses a start
inline char const* RefusedBeginSource(std::string_view cause)
{
    if (cause == NO_START_WORD)
        return "abort:no_start";
    if (cause == SHUT_IN_WORD)
        return "abort:shut_in";
    if (cause == "off_mesh")
        return "abort:off_mesh";
    return cause == "takeoff" ? "abort:takeoff" : "abort:no_walk";
}

template <typename R = Rules>
bool RefusesStartAt(Record const& record, SightPoint const& spot, std::uint32_t nowMs, bool asksRoute = true)
{
    return !StartRefusedBy<R>(record, spot, nowMs, asksRoute).empty();
}

// The read before a path or region search (GoTo's step 2 and an approach's, pathing PA199c): the cause of a live entry
// that refuses the place, else of one that refuses a start where the bot stands; empty when neither
template <typename R = Rules>
std::string_view Refusal(Record const& record, SightPoint const& place, SightPoint const& here, std::uint32_t nowMs)
{
    std::string_view const refused = IsPlaceRefused<R>(record, place, nowMs);
    return !refused.empty() ? refused : StartRefusedBy<R>(record, here, nowMs, false);
}

// The pickers' one question (PA32): may a pick offer this place, the bot standing at here? The record is all it
// reads, no second memory beside it: a goal whose route was none, a refused approach's place and a refused start are
// all entries of it (one writer, BotTravel::NoteFailure). A pick always asks a route, so from a spot where no route
// starts (no_start, PA160) no pick is offered
template <typename R = Rules>
bool Offered(Record const& record, SightPoint const& place, SightPoint const& here, std::uint32_t nowMs)
{
    return R::Offers(!PickRefusedBy<R>(record, place, nowMs).empty(), RefusesStartAt<R>(record, here, nowMs));
}

// A picker's candidates without those the record refuses, in their order; O(MAX_ENTRIES) per candidate and nothing to
// do on an empty record. placeOf gives a candidate's place, std::nullopt where it is not known (kept, unless no start
// is offered at all: the caller's own checks pass it over). Empty afterwards is the picker's "none available", never
// a refused place
template <typename R = Rules, typename T, typename PlaceOf>
void KeepOffered(Record const& record, std::vector<T>& candidates, SightPoint const& here, std::uint32_t nowMs,
                 PlaceOf const& placeOf)
{
    if (record.count == 0)
        return;
    bool const startRefused = RefusesStartAt<R>(record, here, nowMs);
    auto const refused = [&](T const& candidate)
    {
        std::optional<SightPoint> const place = placeOf(candidate);
        return !R::Offers(place && !PickRefusedBy<R>(record, *place, nowMs).empty(), startRefused);
    };
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(), refused), candidates.end());
}

// A pick among objects the bot saw (QS31): one gone since its list was taken is no candidate, the rest as
// KeepOffered. placeOf gives std::nullopt for a gone one
template <typename R = Rules, typename T, typename PlaceOf>
void KeepPresentOffered(Record const& record, std::vector<T>& candidates, SightPoint const& here, std::uint32_t nowMs,
                        PlaceOf const& placeOf)
{
    auto const gone = [&](T const& candidate) { return !placeOf(candidate); };
    candidates.erase(std::remove_if(candidates.begin(), candidates.end(), gone), candidates.end());
    KeepOffered<R>(record, candidates, here, nowMs, placeOf);
}

constexpr std::size_t NPC_WALK_SEEN = 3;  // with fewer NPCs in view there is no walk to one

// Wander npc's pick (QS31): enough NPCs in view, and something its start walks to. targets and giver give the start's
// own candidates (KeepPresentOffered); the giver search is asked only when no NPC in view is left
template <typename Targets, typename Giver>
bool NpcWalkCanStart(std::size_t seen, Targets const& targets, Giver const& giver)
{
    return seen >= NPC_WALK_SEEN && (!targets().empty() || !giver().empty());
}

// The plain copy a worker thread reads (the route request, the planner's snapshot)
template <typename R = Rules>
std::vector<Entry> LiveEntries(Record const& record, std::uint32_t nowMs)
{
    std::vector<Entry> live;
    for (std::size_t i = 0; i < record.count; ++i)
        if (R::PhaseOf(record.entries[i], nowMs) == Phase::Live)
            live.push_back(record.entries[i]);
    return live;
}

template <typename R = Rules>
void Reset(Record& record)
{
    R::Reset(record);
}
}  // namespace FailedAttempts

#endif
