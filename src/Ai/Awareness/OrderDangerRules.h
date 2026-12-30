/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ORDERDANGERRULES_H
#define _PLAYERBOT_ORDERDANGERRULES_H

#include <cstdint>

#include "DeadRules.h"
#include "EscapeRules.h"
#include "PictureRules.h"
#include "RecoverRules.h"

// The care after a death or a flight and an order's danger; part of AwarenessRules.h
namespace AwarenessRules
{
// AW53 (INTERFACE.md §3.9 part 5): the careful stretch after a death, where and when a next death would count in the
// row: risen since the login, within ROW_SECONDS of that rise, on the death's map and within ROW_YARDS of the death's
// place. No number of its own; it ends by time or by yards. AW55 wires it to `target`'s careful mode. AS13: a flight
// the bot survives starts it too (FlightStretch: the flight's end and its take's place)
struct CareFacts
{
    bool rose = false;
    std::uint32_t sinceRiseSeconds = 0;
    bool sameMap = false;
    float deathYards = 0.0f;  // planar, from the last death's place
};

constexpr bool InCareStretch(CareFacts const& facts)
{
    return facts.rose && facts.sinceRiseSeconds < ROW_SECONDS && facts.sameMap && facts.deathYards <= ROW_YARDS;
}

// AS13 (AS.29, AS.37, INTERFACE.md §19.4): danger, one event with a cause, raised by awareness: `fled_twice` once per
// careful stretch (AfterFlight), `no_target` and `wait_out` at every such failure of an order, one event per order
// (RaiseForOrder). The id of the `Retreat danger` row is the cause's value. AS18c adds the walk's cause: way_blocked at
// every walk that finds no way round a creature (Steering::WalkBlocked; once per order through RaiseForOrder)
enum class DangerCause : std::uint8_t
{
    None,
    NoTarget,    // the careful bot finds no target at the place that it would take
    WaitOut,     // the wait for the place to clear runs out
    FledTwice,   // the bot flees a second time within the careful stretch of the first
    WayBlocked,  // the walk finds no way round a creature it cannot take that stays put, or its wait runs out
    Count
};

constexpr char const* Word(DangerCause cause)
{
    switch (cause)
    {
        case DangerCause::None:
            return "none";
        case DangerCause::NoTarget:
            return "no_target";
        case DangerCause::WaitOut:
            return "wait_out";
        case DangerCause::FledTwice:
            return "fled_twice";
        case DangerCause::WayBlocked:
            return "way_blocked";
        default:
            return "?";
    }
}

// AS13: when and where a stretch is asked (getMSTime stamps: they wrap, compared as differences)
struct StretchAt
{
    std::uint32_t nowMs = 0;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
};

// AS13 (AS.29): the careful stretch a flight opened, and the one danger raised in it. `open`: the newest start is a
// flight's end the bot survived (a rise closes it: its own stretch is the rise's). The clock counts from the flight's
// end (`startMs`; AS15's recovery end moves it), the place is the flight's take. The danger is kept with its time and
// the bot's place at the end of the flight that raised it. AS33 (AS32 fault 3): `dangerSpent`, an order ended on it
// (SpendOrderDanger): it ends no other order
struct FlightStretch
{
    bool open = false;
    std::uint32_t startMs = 0;
    std::uint32_t mapId = 0;
    float x = 0.0f;
    float y = 0.0f;
    DangerCause danger = DangerCause::None;
    std::uint32_t dangerMs = 0;
    std::uint32_t dangerMapId = 0;
    float dangerX = 0.0f;
    float dangerY = 0.0f;
    bool dangerSpent = false;
};

// The rise's stretch rule (InCareStretch) at `at`, from `startMs` and the place (mapId, x, y)
inline bool InStretchOf(std::uint32_t startMs, std::uint32_t mapId, float x, float y, StretchAt const& at)
{
    CareFacts facts;
    facts.rose = true;
    facts.sinceRiseSeconds = (at.nowMs - startMs) / 1000;
    facts.sameMap = mapId == at.mapId;
    facts.deathYards = PlanarDistance(x, y, at.x, at.y);
    return InCareStretch(facts);
}

inline bool InFlightStretch(FlightStretch const& stretch, StretchAt const& at)
{
    return stretch.open && InStretchOf(stretch.startMs, stretch.mapId, stretch.x, stretch.y, at);
}

// AS13 (AS.38, ASL1): after a survived flight, wherever the bot stands: its stretch open, on its map, within
// ROW_SECONDS of the flight's end. The quest executor's look again asks this, not the stretch's place: a flight ends
// as far as ROW_YARDS and more from its take, and a pass-over on the way back fell outside the place's rule
inline bool AfterSurvivedFlight(FlightStretch const& stretch, StretchAt const& at)
{
    return stretch.open && stretch.mapId == at.mapId && (at.nowMs - stretch.startMs) / 1000 < ROW_SECONDS;
}

// AS13 (AS.29, AS.37): the danger a failed try raises, by its cause. `fled_twice`: in a flight's stretch and none
// raised in it yet; never outside one (a first flight), never twice in one. `no_target` and `wait_out` are an order's
// failures: raised at every one, in a stretch or not (once per order is RaiseForOrder's)
inline DangerCause RaisesDanger(bool inStretch, DangerCause raised, DangerCause tried)
{
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::DangerFirstFlight)
        return raised == DangerCause::None ? tried : DangerCause::None;
    if (flightMutant == FlightMutant::DangerEveryFlight)
        return tried;
    if (flightMutant == FlightMutant::DangerStretchOnly)
        return inStretch && raised == DangerCause::None ? tried : DangerCause::None;
#endif
    if (tried == DangerCause::NoTarget || tried == DangerCause::WaitOut || tried == DangerCause::WayBlocked)
        return tried;
    return inStretch && raised == DangerCause::None ? tried : DangerCause::None;
}

// A flight seen at its end: its take and its end (time, map, place), how it ended, and whether the layer found no
// ground at its last step (AS11b-2: a flight that cannot step leaves no place to be careful at)
struct FlightSeen
{
    StretchAt take;
    StretchAt end;
    FlightOutcome outcome = FlightOutcome::Reset;
    bool noGround = false;
    bool passing = false;  // a run past (awareness-supervised INTERFACE.md §4)
};

// AS13 (AS.29): a flight's end. A take outside the stretch begins a new one's count (its danger forgotten); a take
// inside raises `fled_twice` once (RaisesDanger), kept at the bot's place at the end. Every end the bot survives
// (reset, ground, bound) where the layer found ground opens the stretch at the take's place from now; a death opens
// none. A turned flight (AS29b, AS.46) is no failed flight: it opens none, and the danger its take raised stays as
// built. A run past that shook its creature off did what the bot meant to do (AV.43): it changes nothing. Returns the
// danger raised now, else none
inline DangerCause AfterFlight(FlightStretch& stretch, FlightSeen const& flight)
{
    bool shaken = flight.passing && flight.outcome == FlightOutcome::Reset;
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::PassOpensStretch)
        shaken = false;
#endif
    if (shaken)
        return DangerCause::None;
    bool const inStretch = InFlightStretch(stretch, flight.take);
    if (!inStretch)
        stretch.danger = DangerCause::None;
    DangerCause const raised = RaisesDanger(inStretch, stretch.danger, DangerCause::FledTwice);
    if (raised != DangerCause::None)
    {
        stretch.danger = raised;
        stretch.dangerSpent = false;
        stretch.dangerMs = flight.end.nowMs;
        stretch.dangerMapId = flight.end.mapId;
        stretch.dangerX = flight.end.x;
        stretch.dangerY = flight.end.y;
    }
    bool const survived = flight.outcome == FlightOutcome::Reset || flight.outcome == FlightOutcome::Ground ||
                          flight.outcome == FlightOutcome::Bound || flight.outcome == FlightOutcome::Spot;
    if (survived && !flight.noGround)
    {
        stretch.open = true;
        stretch.startMs = flight.end.nowMs;
        stretch.mapId = flight.take.mapId;
        stretch.x = flight.take.x;
        stretch.y = flight.take.y;
    }
    return raised;
}

// AS13: a rise is the stretch's newest start: the flight's stretch and its danger end
inline void StretchAtRise(FlightStretch& stretch) { stretch = FlightStretch{}; }

// AS15 (AS.29, INTERFACE.md §19.4): the stretch a flight opened counts from that flight's recovery's end, whatever
// ended it; a recovery whose flight opened none (turned, no ground, a rise) moves nothing
inline void StretchAtRecoveryEnd(FlightStretch& stretch, RecoverStepOut const& out, std::uint32_t nowMs)
{
    if (out.end != RecoverEnd::None && out.stretch && stretch.open)
        stretch.startMs = nowMs;
}

// AS13 (AS.29): the danger a caller reads at `at`: the cause raised, until the bot is ROW_YARDS from where it stood at
// the raise or ROW_SECONDS have passed (InCareStretch's rule); any reader, any order, nothing cleared by the read
inline DangerCause DangerAt(FlightStretch const& stretch, StretchAt const& at)
{
    if (stretch.danger == DangerCause::None ||
        !InStretchOf(stretch.dangerMs, stretch.dangerMapId, stretch.dangerX, stretch.dangerY, at))
        return DangerCause::None;
    return stretch.danger;
}

// AS13 (AS.29, ASL1): whether the danger read (DangerAt) ends a running order, asked at every step of the order out
// of combat (its walk, wait and engage alike). Only a danger raised while the order ran ends it (`sinceDangerMs` not
// above `sinceOrderMs`, both getMSTime differences to now); one raised before it, kept at its place, does not end a
// later order there (QU.20, no loop); in combat the fight goes first
inline bool DangerEndsOrder(DangerCause danger, std::uint32_t sinceDangerMs, std::uint32_t sinceOrderMs, bool inCombat)
{
    return !inCombat && danger != DangerCause::None && sinceDangerMs <= sinceOrderMs;
}

// AS33 (AS32 fault 3): the stretch's danger an order may end on: DangerAt's, unless an order already ended on it (one
// event ends at most one order; an order begun in the millisecond of the raise is no longer taken for the order it
// ended)
inline DangerCause OrderDangerAt(FlightStretch const& stretch, StretchAt const& at)
{
    return stretch.dangerSpent ? DangerCause::None : DangerAt(stretch, at);
}

// AW54d review: who answered the store's wait last, its owner (the store's waitOwner): the grind's pick, or an order's
// hold named by the order's start stamp (HoldOwner; never GRIND_WAIT). One clock serves both (AW.42 (b)): an order
// that begins within WAIT_AWAY_YARDS of a running wait goes on with its clock; a clock that ran out stays its last
// owner's (AU2, ClockForOwner)
constexpr std::uint32_t GRIND_WAIT = 0;

constexpr std::uint32_t HoldOwner(std::uint32_t orderStart) { return orderStart != GRIND_WAIT ? orderStart : 1; }

// AS13 (AS.37): an order's danger, one event per order keyed by its start stamp (HoldOwner). The store keeps the last
// order's event; GRIND_WAIT: none yet. AS33 (AS32 fault 3): `spent`, the order ended `danger` on it (SpendOrderDanger):
// a later ask under the same stamp is another order's (two orders begun in one millisecond)
struct OrderDanger
{
    std::uint32_t owner = GRIND_WAIT;
    DangerCause cause = DangerCause::None;
    bool spent = false;
};

struct OrderRaise
{
    DangerCause cause = DangerCause::None;  // the order's event: the caller ends its order `danger` on it
    bool due = false;                       // raised now: its `Retreat danger` row is due
};

// An order's failure `tried` (wait_out or no_target), asked in a careful stretch or not (`inStretch`), with the
// `fled_twice` raised while the order ran, if any (`fledInOrder`). The order's first ask is its event: the flight's
// danger when one was raised in it (already rowed: not due), else the cause RaisesDanger gives (due). Every later ask
// of the same order answers that event again, not due: one event and one row per order
inline OrderRaise RaiseForOrder(OrderDanger& kept, std::uint32_t orderStart, DangerCause tried, bool inStretch,
                                DangerCause fledInOrder)
{
    std::uint32_t const owner = HoldOwner(orderStart);
#ifdef AWARENESS_FLIGHT_MUTANTS
    if (flightMutant == FlightMutant::DangerTwicePerOrder)
        kept.owner = GRIND_WAIT;
#endif
    if (kept.owner == owner && !kept.spent)
        return {kept.cause, false};
    if (fledInOrder != DangerCause::None)
    {
        kept = {owner, fledInOrder};
        return {fledInOrder, false};
    }
    DangerCause const raised = RaisesDanger(inStretch, DangerCause::None, tried);
    if (raised == DangerCause::None)
        return {};
    kept = {owner, raised};
    return {raised, true};
}

// AS33 (AS32 fault 3): one danger event ends at most one order. An order that ends `danger` spends the order's event
// and the stretch's danger: the next order needs its own raise and row (RaiseForOrder), and does not end on the
// stretch's danger the earlier order ended on (OrderDangerAt)
inline void SpendOrderDanger(OrderDanger& kept, FlightStretch& stretch)
{
    kept.spent = true;
    stretch.dangerSpent = stretch.danger != DangerCause::None;
}
}  // namespace AwarenessRules

#endif
