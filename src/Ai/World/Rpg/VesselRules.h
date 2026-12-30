/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_VESSELRULES_H
#define PLAYERBOTS_VESSELRULES_H

// The vessel rules of RPG_TRAVEL's transport legs (ships, zeppelins, elevators, the Deeprun Tram), Player-free: the
// trip's crossing, the follower's and the get-off. Included by TravelLegRules.h

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "TravelLegBase.h"

namespace TravelLegs
{
// Transport legs (WT19; stored crossings WT70c): ships, zeppelins, elevators and the Deeprun Tram
// The follower looks for the leg's transport this often, and a bot on a transport leg ticks at this pace
// (BotTravel::PaceMs). A lift stands 1.3-5 s: at 1000 ms the first sight's latency and the deck walk used up a stand
// before the row's time plus CROSS_SLACK_MS (WT70d-b, H6 refuted at 1000 ms)
constexpr std::uint32_t TRANSPORT_SCAN_MS = 250;
// ... but only around a docking (ScanPaceMs, WT70e, PLAN 3.21 (13)); away from one at this pace, the one before WT70d
constexpr std::uint32_t TRANSPORT_SLOW_SCAN_MS = 1000;
// PlayerbotAI adds a passenger once a second: a departure without the bot counts as a miss after this
constexpr std::uint32_t MISS_GRACE_MS = 2500;
constexpr std::uint32_t WAIT_PERIODS = 5;  // periods waited off the transport at most
constexpr std::uint32_t RIDE_PERIODS = 2;  // periods aboard at most (a missed exit rides round)
// A transport leg's seconds are half a period's wait plus the ride: about a period
constexpr float PERIOD_FACTOR = 2.0f;
constexpr std::uint32_t MIN_PERIOD_MS = 30 * 1000;  // the period assumed before a scan read it is at least this
// Stored crossings (WT70c, WT.53): plain tuning values (WT.40)
constexpr float DOCK_REACH_YARDS = 1.0f;  // the bot stands on a row's dock point within this
// PA170 (design case 3): a follower poses at its bot master's boarding stop from this near (straight yards from the
// stop's first boarding row's dock point; further away it follows or travels), and the bot leader counts a follower
// at the dock within FOLLOWER_DOCK_YARDS of one of the stop's boarding rows' dock points
constexpr float FOLLOWER_NEAR_YARDS = 100.0f;
constexpr float FOLLOWER_DOCK_YARDS = 4.0f;
// A player master's reach of a stop (PA170 design §5): within this of one of its dock points it is read as boarding
// there (step 1), or, off its vessel at another stop, as having stepped off there (step 2)
constexpr float PLAYER_STOP_YARDS = 15.0f;
constexpr float DECK_REACH_YARDS = 0.5f;    // and, aboard, on its deck point (by its own offset on the vessel)
constexpr float PLACE_RADIUS_YARDS = 6.0f;  // the place aboard is drawn this near the exit's deck point
constexpr float OFF_DECK_YARDS = TravelLifecycle::DECK_MESH_YARDS;  // a deck move ended further off the mesh: off_deck
// A crossing starts only with its own time plus this left at the stop: its spline starts on a map update, and the
// passenger check samples a completed crossing on the first update after it (TravelLifecycle::Maintain, before the AI
// check's delay), not after its 1-s interval; this holds two updates of a loaded map. At 1000 ms (the interval) a car's
// 1.3-s stand held a rider's 0.2-s leave only for a first scan in its first 130 ms, which the tick misses (G331, PA36)
constexpr std::uint32_t CROSS_SLACK_MS = 500;
constexpr std::uint32_t CROSS_MAX_MS = 5000;  // a crossing without an outcome after this is cancelled
// Aboard, the rider walks to its leaving row's deck point from this long before the vessel docks at that stop (by the
// stop's window), so the stand holds only the crossing (WT70d-b: a lift that stands 1.3 s)
constexpr std::uint32_t DECK_LEAD_MS = 5000;

// A deck move's path is taken only when it is normal and ends within the reach of the point asked for: the vessel's
// path finder answers normal for the nearest point it reaches, which may lie short (WT.55). Any other path is refused
inline bool DeckPathTaken(bool normal, float endYards) { return normal && endYards <= DECK_REACH_YARDS; }

// The rider's contact (WT70e-a): where the ray under its feet finds no deck, the vessel's mesh decides (mesh first,
// WT.51). A rider within OFF_DECK_YARDS of the mesh stands on the deck. meshYards < 0: no mesh or no answer
constexpr TravelLifecycle::Contact DeckContact(TravelLifecycle::Contact ray, float meshYards)
{
    return ray == TravelLifecycle::Contact::OffSurface && meshYards >= 0.0f && meshYards <= OFF_DECK_YARDS
               ? TravelLifecycle::Contact::OnMesh
               : ray;
}

// An elevator's period, which the graph does not know (a vessel's comes with the leg, from the core): twice the leg's
// seconds, MIN_PERIOD_MS at least
inline std::uint32_t LiftPeriodMs(Leg const& leg)
{
    return std::max(static_cast<std::uint32_t>(leg.seconds * PERIOD_FACTOR * 1000.0f), MIN_PERIOD_MS);
}

// The vessel the bot means to board (WT62, WT.48): its transport leg's sighted vessel, past the approach and before
// the ride; 0 none. The passenger check probes a bot on no transport for this vessel only (BotTravel::PreGate)
inline std::uint64_t BoardingIntent(Trip const& trip)
{
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Transport || trip.passengerGuid ||
        trip.boarding == Boarding::Approach)
        return 0;
    return trip.sight.guid;
}

// The vessel of the bot's boarding intent docked under it at the wait point and the passenger check attached it: that
// is the boarding, no crossing was needed
inline bool BoardedByIntent(Trip const& trip, std::uint64_t aboardGuid)
{
    return aboardGuid && aboardGuid == BoardingIntent(trip);
}

inline std::uint32_t TransportPeriodMs(Trip const& trip, Leg const& leg)
{
    if (trip.periodMs)
        return trip.periodMs;
    return leg.periodMs ? leg.periodMs : LiftPeriodMs(leg);
}

// Off the transport (approach, wait, board) the leg fails WAIT_PERIODS periods after its start
inline std::uint32_t TransportWaitMs(Trip const& trip, Leg const& leg)
{
    return LEG_SLACK_MS + WAIT_PERIODS * TransportPeriodMs(trip, leg);
}

// Aboard, RIDE_PERIODS periods after the boarding
inline std::uint32_t TransportRideMs(Trip const& trip, Leg const& leg)
{
    return LEG_SLACK_MS + RIDE_PERIODS * TransportPeriodMs(trip, leg);
}

// The stand test (WT70c, PLAN 3.21 (4)). A vessel stands at a stop when the scan saw it at the stop's stored pose
// (place and heading by the passenger check's own test, TravelLifecycle::SameDock: 0.2 yd, cos 0.99995; no tolerance of
// the leg's own), and
// - a ship or zeppelin is inside the stop's window of its period: the time left there decides whether a crossing may
//   still start;
// - a car without a window (one that waits for a state change) was at that pose on the scan before as well
//   (Trip::posedMs); a looping car has its window from the load, as a ship has.
inline TravelLifecycle::DockPose PoseOf(TravelCrossing::Stop const& stop) { return {{stop.x, stop.y, stop.z}, stop.o}; }

inline TravelLifecycle::DockPose PoseOf(TransportSight const& sight)
{
    return {{sight.at.x, sight.at.y, sight.at.z}, sight.o};
}

inline bool PosedAt(TransportSight const& sight, TravelCrossing::Stop const& stop)
{
    return sight.found && sight.at.mapId == stop.mapId && TravelLifecycle::SameDock(PoseOf(stop), PoseOf(sight));
}

// A scan (once a TRANSPORT_SCAN_MS; between scans the trip keeps the last one): the vessel's pose and period, when it
// was taken, and since which scan the vessel has kept the pose of one of the observation's stops (posedMs; 0: it is at
// neither)
inline void NoteScan(Trip& trip, Observation const& seen)
{
    TransportSight const& sight = seen.transport;
    bool const posed =
        (seen.boardAt && PosedAt(sight, *seen.boardAt)) || (seen.leaveAt && PosedAt(sight, *seen.leaveAt));
    bool const unmoved = trip.sight.found && trip.sight.guid == sight.guid && trip.sight.at.mapId == sight.at.mapId &&
                         TravelLifecycle::SameDock(PoseOf(trip.sight), PoseOf(sight));
    std::uint32_t const scanMs = std::max<std::uint32_t>(seen.nowMs, 1);
    if (!posed)
        trip.posedMs = 0;
    else if (!trip.posedMs || !unmoved)
        trip.posedMs = scanMs;
    if (sight.periodMs)
        trip.periodMs = sight.periodMs;
    trip.sight = sight;
    trip.sightMs = scanMs;
}

// The ms the vessel still stands at the stop, by the last scan and the time since: negative when it does not stand
// there (not at the pose; a ship at the pose outside the stop's window is under way; a car seen there by one scan
// only), NO_DEADLINE for a car that stands (it has no window). A window may wrap its period's end
// The ms of a stop's window left at progressMs of the vessel's period; negative outside the window
inline std::int64_t WindowLeftMs(TravelCrossing::Stop const& stop, std::uint32_t progressMs)
{
    std::uint32_t const period = stop.periodMs;
    std::uint32_t const arrive = stop.arriveMs % period;
    std::uint32_t const length = (stop.departMs % period + period - arrive) % period;
    std::uint32_t const in = (progressMs % period + period - arrive) % period;
    return in > length ? -1 : static_cast<std::int64_t>(length - in);
}

inline std::int64_t StandLeftMs(Trip const& trip, TravelCrossing::Stop const& stop, std::uint32_t nowMs)
{
    if (!PosedAt(trip.sight, stop))
        return -1;
    if (!stop.hasWindow || !stop.periodMs)
        return trip.posedMs && trip.sightMs != trip.posedMs ? NO_DEADLINE : -1;
    std::int64_t const left = WindowLeftMs(stop, trip.sight.progressMs);
    return left < 0 ? -1 : left - static_cast<std::int64_t>(nowMs - trip.sightMs);
}

// The last scan saw the vessel standing at the stop (whatever time has passed since)
inline bool Stood(Trip const& trip, TravelCrossing::Stop const& stop)
{
    return StandLeftMs(trip, stop, trip.sightMs) >= 0;
}

// Milliseconds until the vessel docks at the stop, by the stop's window and the vessel's place in its period now: 0
// while it stands there by its window, NO_DEADLINE when the docking cannot be foreseen (no window)
inline std::int64_t DocksInMs(TravelCrossing::Stop const& stop, std::uint32_t progressMs)
{
    if (!stop.hasWindow || !stop.periodMs)
        return NO_DEADLINE;
    std::uint32_t const period = stop.periodMs;
    std::uint32_t const progress = progressMs % period;
    if (WindowLeftMs(stop, progress) >= 0)
        return 0;
    return static_cast<std::int64_t>((stop.arriveMs % period + period - progress) % period);
}

// The same by the last scan's progress (NO_DEADLINE also when no scan saw the vessel)
inline std::int64_t DocksInMs(Trip const& trip, TravelCrossing::Stop const& stop, std::uint32_t nowMs)
{
    if (!stop.hasWindow || !stop.periodMs || !trip.sight.found)
        return NO_DEADLINE;
    std::uint32_t const period = stop.periodMs;
    return DocksInMs(stop, (trip.sight.progressMs % period + (nowMs - trip.sightMs) % period) % period);
}

// The bot's offset on the vessel (Observation::offset) from a row's deck point, yards
inline float OffsetYards(TravelLifecycle::Point const& offset, TravelCrossing::Spot const& deck)
{
    return std::sqrt(TravelLifecycle::DistanceSquared(offset, {deck.x, deck.y, deck.z}));
}

// The deck walk ahead of the docking (WT70d-b): from DECK_LEAD_MS before the vessel docks at the stop the rider leaves
// at (DocksInMs; 0 while it stands there) the rider walks to its leaving row's deck point (Walk) and then stays on it
// (OnPoint), so a short stand holds only the crossing; before that it rides (Ride). The leg's ride (StepTransport)
// and a follower riding with its master (FollowStep) share it
enum class DeckLead : std::uint8_t
{
    Ride,
    Walk,
    OnPoint
};

inline DeckLead DeckLeadOf(std::int64_t docksInMs, TravelLifecycle::Point const& offset, TravelCrossing::Row const& row)
{
    if (docksInMs > static_cast<std::int64_t>(DECK_LEAD_MS))
        return DeckLead::Ride;
    return OffsetYards(offset, row.deck) > DECK_REACH_YARDS ? DeckLead::Walk : DeckLead::OnPoint;
}

// A crossing starts only if the stop has the crossing's own time plus CROSS_SLACK_MS left
inline bool HasTimeFor(Trip const& trip, TravelCrossing::Stop const& stop, TravelCrossing::Move const& move,
                       std::uint32_t nowMs)
{
    std::int64_t const needMs = static_cast<std::int64_t>(std::ceil(move.seconds * 1000.0f)) + CROSS_SLACK_MS;
    return StandLeftMs(trip, stop, nowMs) >= needMs;
}

// A follower at its master's vessel (WT70d, PLAN 3.21 (8)): the master stands on a vessel and the bot does not (Board),
// or the other way (Leave). What the glue read this tick: the record of the stop the vessel stands at (StopStoodAt;
// null under way or at a place without a record) and its index, the vessel's progress in its period, the bot's world
// point and, aboard, its offset, and the passenger check's verdict on the issued crossing
// A point near a stop (PA170): on its map, within FOLLOWER_NEAR_YARDS of its first boarding row's dock point
inline bool NearStop(TravelCrossing::Stop const& stop, TravelRoute::Point const& at)
{
    if (!stop.boardCount || at.mapId != stop.mapId)
        return false;
    TravelCrossing::Spot const& dock = stop.board[0].dock;
    return TravelRoute::Distance(at, TravelRoute::Point{stop.mapId, dock.x, dock.y, dock.z}) <= FOLLOWER_NEAR_YARDS;
}

// A point within `yards` of one of a stop's dock points of one direction's rows (PA170)
inline bool NearStopRows(TravelCrossing::Stop const& stop, TravelRoute::Point const& at,
                         TravelCrossing::Direction direction, float yards)
{
    if (at.mapId != stop.mapId)
        return false;
    for (TravelCrossing::Row const& row : stop.Rows(direction))
    {
        TravelRoute::Point const dock{stop.mapId, row.dock.x, row.dock.y, row.dock.z};
        if (TravelRoute::Distance(at, dock) <= yards)
            return true;
    }
    return false;
}

// A point at a stop's dock (PA170): within FOLLOWER_DOCK_YARDS of one of its boarding rows' dock points
inline bool AtStopDock(TravelCrossing::Stop const& stop, TravelRoute::Point const& at)
{
    return NearStopRows(stop, at, TravelCrossing::Direction::Board, FOLLOWER_DOCK_YARDS);
}

struct FollowView
{
    std::uint32_t nowMs{0};
    TravelCrossing::Stop const* stop{nullptr};
    std::uint32_t stopIndex{TravelCrossing::NO_STOP};
    TravelCrossing::Direction direction{TravelCrossing::Direction::Board};
    std::uint32_t progressMs{0};
    TravelRoute::Point bot;
    TravelLifecycle::Point offset;
    std::optional<TravelLifecycle::Outcome> outcome;
    // The bot and its master ride the same vessel (no stop then, Board): the stop the master leaves it at (a bot
    // master's transport leg: its far stop record; null for a master without one), with progressMs the vessel's
    TravelCrossing::Stop const* ahead{nullptr};
    // The ride owed (WT70e, PLAN 3.21 (8)): the vessel the view is of (guid, entry; 0: none) and its period, whether
    // the bot and its master stand on it, a bot master's transport leg's stops (NO_STOP: none), whether the master is
    // off the vessel and nearer the bot's stop than its far stop, and the records of the owed ride's stops (the glue
    // resolves FollowCrossing::owed's indexes; null: none)
    std::uint64_t vessel{0};
    std::uint32_t entry{0};
    std::uint32_t periodMs{0};
    bool aboard{false};
    bool masterAboard{false};
    bool masterBack{false};
    std::uint32_t masterFrom{TravelCrossing::NO_STOP};
    std::uint32_t masterTo{TravelCrossing::NO_STOP};
    TravelCrossing::Stop const* owedStop{nullptr};
    TravelCrossing::Stop const* owedLeave{nullptr};
    // PA170 (design case 3 rule 1): the bot and its bot master ashore, the stop is the one the master's transport leg
    // boards at. posed: the vessel does not stand there (vessel 0), or the master has not started its crossing (it may
    // let the car go): the bot walks to its row's dock point and waits there, crossing nothing. hold: the bot aboard
    // and its master crossing onto the same vessel at the stop it stands at: the bot stays aboard
    bool posed{false};
    bool hold{false};
    // Rule (b) step 2 (PA170): an owed ride with no exit named, the stop the vessel stands at while its master, off
    // it, stands at that stop's leaving docks (the stop it stepped off at); NO_STOP: none seen
    std::uint32_t masterOffAt{TravelCrossing::NO_STOP};
};

struct FollowDecision
{
    FollowAct act{FollowAct::None};
    TravelCrossing::Row const* row{nullptr};  // Walk, Deck, Wait, Cross: the row in use
    TravelCrossing::Move move;                // Cross: the move as the stand test timed it
};

// The follower's issued crossing ended without success, or its row was refused: the row is spent for this docking
inline void FollowSpend(FollowCrossing& follow, std::uint32_t entry, std::uint32_t amount,
                        std::vector<TransportNote>& notes)
{
    notes.push_back({TransportEvent::CrossFailed, entry, amount});
    ++follow.spent;
    follow.walkYards = 0.0f;
    follow.walkMark = 0;
}

// The row the follower uses at the stop now (null: all spent)
inline TravelCrossing::Row const* FollowRow(FollowCrossing const& follow, TravelCrossing::Stop const& stop,
                                            TravelCrossing::Direction direction)
{
    std::span<TravelCrossing::Row const> const rows = stop.Rows(direction);
    return follow.spent < rows.size() ? &rows[follow.spent] : nullptr;
}

// A follower riding with its master, who leaves at a stop with a window (FollowView::ahead): ahead of that docking it
// walks to the stop's first leaving row's deck point and stays on it, as the leg's rider does (DeckLeadOf), unless the
// walk was refused on this ride. Once the master is off, FollowStep crosses by that row at the stop (WT70d-b)
inline FollowDecision FollowAhead(FollowCrossing const& follow, FollowView const& view)
{
    FollowDecision decision;
    std::span<TravelCrossing::Row const> const rows =
        view.ahead ? view.ahead->Rows(TravelCrossing::Direction::Leave) : std::span<TravelCrossing::Row const>{};
    if (follow.aheadRefused || rows.empty())
        return decision;
    DeckLead const lead = DeckLeadOf(DocksInMs(*view.ahead, view.progressMs), view.offset, rows[0]);
    if (lead == DeckLead::Ride)
        return decision;
    decision.row = &rows[0];
    decision.act = lead == DeckLead::Walk ? FollowAct::Deck : FollowAct::Wait;
    return decision;
}

// The stop a follower owes a ride from (WT70e, PLAN 3.21 (8)): its master stands on a vessel with stop records that
// the bot is not on and that is under way, and the bot saw it stand at a stop to board it there (FollowStep's stop)
// or a bot master's leg names the stop it boarded at. NO_STOP: no debt
inline std::uint32_t OwedFrom(FollowCrossing const& follow, FollowView const& view)
{
    if (follow.owed.vessel || view.stop || view.aboard || !view.masterAboard || !view.vessel)
        return TravelCrossing::NO_STOP;
    if (follow.stop != TravelCrossing::NO_STOP && follow.direction == TravelCrossing::Direction::Board)
        return follow.stop;
    return view.masterFrom;
}

// Forget the docking's state, keep the owed ride
inline void FollowForget(FollowCrossing& follow)
{
    FollowCrossing::OwedRide const owed = follow.owed;
    follow = {};
    follow.owed = owed;
}

// The follower goes to its master by a trip of its own (a far follow's trip): the ride it owed and the docking it
// waited at end, or it would walk back to the old stop from beside its master. An issued crossing still ends by its
// outcome
inline void FollowOwnWay(FollowCrossing& follow)
{
    if (follow.crossMs)
        follow.owed = {};
    else
        follow = {};
}

// A follower that owes a ride (FollowCrossing::owed). The debt ends with its master back at its stop or aboard with
// it, or at the wait clock's end (follow_timeout). Off the vessel the bot walks to the owed stop's boarding row's dock
// point and waits there; when the vessel stands at that stop, the stop's rows as ever (nullopt: FollowStep goes on),
// and the rows a docking spent stay spent for the debt (none left: it ends). Aboard it rides on until the stop its
// master left at (or, unnamed, the first other stop) and leaves there by its rows (nullopt). Wait: no follow move
inline std::optional<FollowDecision> FollowOwed(FollowCrossing& follow, FollowView const& view,
                                                std::vector<TransportNote>& notes)
{
    using TravelCrossing::Direction;
    FollowCrossing::OwedRide& owed = follow.owed;
    FollowDecision decision;
    if (view.masterAboard && view.aboard)
    {
        owed = {};
        return std::nullopt;
    }
    // Its master ashore at its stop, or the bot ashore on another map: no ride to take, also with the vessel standing
    if (!view.aboard && (view.masterBack || (view.owedStop && view.bot.mapId != view.owedStop->mapId)))
    {
        follow = {};
        return decision;
    }
    if (owed.to == TravelCrossing::NO_STOP && view.masterOffAt != TravelCrossing::NO_STOP)
        owed.to = view.masterOffAt;
    if (view.nowMs - owed.sinceMs >= owed.boundMs)
    {
        notes.push_back({TransportEvent::FollowTimeout, owed.entry, (view.nowMs - owed.sinceMs) / 1000});
        owed = {};
        FollowForget(follow);
        return decision;
    }
    decision.act = FollowAct::Wait;
    if (view.aboard)
    {
        bool const leavesHere = view.stop && view.direction == Direction::Leave && view.stopIndex != owed.from &&
                                (owed.to == TravelCrossing::NO_STOP || view.stopIndex == owed.to);
        if (leavesHere)
            return std::nullopt;
        FollowForget(follow);
        return decision;
    }
    if (view.stop && view.stopIndex == owed.from && view.direction == Direction::Board)
        return std::nullopt;
    follow.stop = owed.from;
    follow.direction = Direction::Board;
    follow.posedMs = 0;
    if (!view.owedStop)
        return decision;
    TravelCrossing::Row const* const row = FollowRow(follow, *view.owedStop, Direction::Board);
    if (!row)
    {
        owed = {};
        decision.act = FollowAct::None;
        return decision;
    }
    decision.row = row;
    TravelRoute::Point const dock{view.owedStop->mapId, row->dock.x, row->dock.y, row->dock.z};
    if (view.bot.mapId != dock.mapId || TravelRoute::Distance(view.bot, dock) > DOCK_REACH_YARDS)
        decision.act = FollowAct::Walk;
    return decision;
}

// One step of a follower. The issued crossing first: its outcome (crossed; cancelled or no outcome after CROSS_MAX_MS:
// cross_failed and the row spent while the vessel still stands at that stop, else cross_cut). An owed ride next
// (FollowOwed); a vessel its master rides that left without the bot starts one (OwedFrom). Then it acts only while
// the vessel stands at a stop with an unspent row of the direction: walk to the row's first point (the dock point
// ashore, the deck point aboard; DOCK_REACH_YARDS, DECK_REACH_YARDS), wait there until the vessel stands for the row as
// the leg's stand test says (the window's time left, or a car without one seen at the pose a scan's time), cross. The
// vessel gone or the rows spent with no ride owed, it does nothing and forgets the stop (a new docking has every row
// again). Riding with its master, the walk ahead of the master's docking (FollowAhead)
inline FollowDecision FollowStep(FollowCrossing& follow, FollowView const& view, std::vector<TransportNote>& notes)
{
    using TravelCrossing::Direction;
    using TravelLifecycle::Outcome;
    FollowDecision decision;
    if (follow.crossMs)
    {
        if (view.outcome == Outcome::Boarded || view.outcome == Outcome::Exited)
        {
            notes.push_back({TransportEvent::Crossed, follow.crossEntry, follow.crossAmount});
            bool const owedBoard = follow.owed.vessel && view.outcome == Outcome::Boarded;
            FollowForget(follow);
            if (owedBoard)
            {
                // Aboard the owed ride: the wait clock bounds the ride from here
                follow.owed.aboard = true;
                follow.owed.sinceMs = std::max<std::uint32_t>(view.nowMs, 1);
                decision.act = FollowAct::Wait;
            }
            else
                follow.owed = {};
            return decision;
        }
        bool const ended = view.outcome.has_value() || view.nowMs - follow.crossMs >= CROSS_MAX_MS;
        if (!ended)
        {
            decision.act = FollowAct::UnderWay;
            return decision;
        }
        follow.crossMs = 0;
        if (view.stop && view.stopIndex == follow.stop)
            FollowSpend(follow, follow.crossEntry, follow.crossAmount, notes);
        else
            notes.push_back({TransportEvent::CrossCut, follow.crossEntry, follow.crossAmount});
    }
    if (follow.owed.vessel)
    {
        if (std::optional<FollowDecision> const owing = FollowOwed(follow, view, notes))
            return *owing;
    }
    else if (std::uint32_t const from = OwedFrom(follow, view); from != TravelCrossing::NO_STOP)
    {
        std::uint32_t const periodMs = view.periodMs ? view.periodMs : MIN_PERIOD_MS;
        follow = {};
        follow.owed = {view.vessel,
                       view.entry,
                       from,
                       view.masterTo,
                       std::max<std::uint32_t>(view.nowMs, 1),
                       LEG_SLACK_MS + WAIT_PERIODS * periodMs,
                       false};
        follow.stop = from;
        follow.direction = Direction::Board;
        decision.act = FollowAct::Wait;
        return decision;
    }
    if (view.hold)
    {
        decision.act = FollowAct::Wait;
        return decision;
    }
    if (!view.stop)
    {
        bool const aheadRefused = follow.aheadRefused && view.ahead;
        FollowForget(follow);
        follow.aheadRefused = aheadRefused;
        return FollowAhead(follow, view);
    }
    if (view.stopIndex != follow.stop || view.direction != follow.direction)
    {
        FollowForget(follow);
        follow.stop = view.stopIndex;
        follow.direction = view.direction;
    }
    if (!follow.posedMs)
        follow.posedMs = std::max<std::uint32_t>(view.nowMs, 1);
    TravelCrossing::Stop const& stop = *view.stop;
    TravelCrossing::Row const* const row = FollowRow(follow, stop, view.direction);
    if (!row)
    {
        // An owed ride: no usable row left at the stop it boards at ends it; aboard, it rides on
        if (follow.owed.vessel && !follow.owed.aboard)
            follow.owed = {};
        else if (follow.owed.vessel)
            decision.act = FollowAct::Wait;
        return decision;
    }
    decision.row = row;
    float startYards = 0.0f;
    if (view.direction == Direction::Board)
    {
        TravelRoute::Point const dock{stop.mapId, row->dock.x, row->dock.y, row->dock.z};
        startYards = view.bot.mapId == dock.mapId ? TravelRoute::Distance(view.bot, dock) : DOCK_REACH_YARDS + 1.0f;
        if (startYards > DOCK_REACH_YARDS)
        {
            decision.act = FollowAct::Walk;
            return decision;
        }
        if (view.posed)
        {
            // Posed at the master's boarding stop: a car without a window is timed from its arrival
            if (!view.vessel)
                follow.posedMs = 0;
            decision.act = FollowAct::Wait;
            return decision;
        }
    }
    else
    {
        startYards = OffsetYards(view.offset, row->deck);
        if (startYards > DECK_REACH_YARDS)
        {
            decision.act = FollowAct::Deck;
            return decision;
        }
    }
    decision.move = TravelCrossing::MoveOf(*row, view.direction, startYards);
    std::int64_t const needMs = static_cast<std::int64_t>(std::ceil(decision.move.seconds * 1000.0f)) + CROSS_SLACK_MS;
    bool const stands = stop.hasWindow && stop.periodMs ? WindowLeftMs(stop, view.progressMs) >= needMs
                                                        : view.nowMs - follow.posedMs >= TRANSPORT_SCAN_MS;
    decision.act = stands ? FollowAct::Cross : FollowAct::Wait;
    return decision;
}

// Whether the follower's step has work now, asked by the follow action while the follower stands near its master (no
// follow move due): a crossing under way, or the vessel at a stop with an unspent row of the direction (a new docking
// or direction has every row again), or riding with its master the walk ahead of its docking (FollowAhead). Reads
// only; FollowStep acts
inline bool FollowDue(FollowCrossing const& follow, FollowView const& view)
{
    // A ride owed, or one that starts now: the step runs, the follow move is not issued
    if (follow.crossMs || follow.owed.vessel || view.hold || OwedFrom(follow, view) != TravelCrossing::NO_STOP)
        return true;
    if (!view.stop)
        return FollowAhead(follow, view).act != FollowAct::None;
    if (view.stopIndex != follow.stop || view.direction != follow.direction)
        return !view.stop->Rows(view.direction).empty();
    return FollowRow(follow, *view.stop, view.direction) != nullptr;
}

// A docking the bot needs is near (WT70e, PLAN 3.21 (13)): from DECK_LEAD_MS before the vessel stands at the stop
// until it left, and always at a stop without a window (the leg cannot tell)
inline bool NearDocking(TravelCrossing::Stop const& stop, std::uint32_t progressMs)
{
    return !stop.hasWindow || !stop.periodMs || DocksInMs(stop, progressMs) <= static_cast<std::int64_t>(DECK_LEAD_MS);
}

// The follower's own step is around a docking: a crossing under way, the vessel standing at a stop it works at, an
// owed ride's docking near (its boarding stop off the vessel, the stop it leaves at aboard), or riding with its master
// the walk ahead of the master's docking (FollowAhead)
inline bool FollowFast(FollowCrossing const& follow, FollowView const& view)
{
    if (follow.crossMs || view.stop)
        return true;
    if (follow.owed.vessel)
    {
        TravelCrossing::Stop const* const needs = view.aboard ? view.owedLeave : view.owedStop;
        return view.vessel && (needs ? NearDocking(*needs, view.progressMs) : view.aboard);
    }
    return FollowAhead(follow, view).act != FollowAct::None;
}

// The pace of a follower's checks (BotTravel::PaceMs; WT70e, PLAN 3.21 (13)): the scan's (TRANSPORT_SCAN_MS) while
// its own step is around a docking (FollowFast), else its master's transport leg's pace (ScanPaceMs; masterPaceMs,
// none for a master off one), else, owing a ride, TRANSPORT_SLOW_SCAN_MS; none: the follow code's own pace
inline std::optional<std::uint32_t> FollowPaceMs(FollowCrossing const& follow, FollowView const& view,
                                                 std::optional<std::uint32_t> masterPaceMs)
{
    if (FollowFast(follow, view))
        return TRANSPORT_SCAN_MS;
    if (masterPaceMs)
        return masterPaceMs;
    if (follow.owed.vessel)
        return TRANSPORT_SLOW_SCAN_MS;
    return std::nullopt;
}

// A bot on a transport leg, its walk to the dock included: its followers check at the scan's pace, so the short stand
// at the dock is read as often by them as by it (WT70d-b replay 6: a follower slept through a 2.4 s stand aboard)
inline bool PacesFollowers(Trip const& trip)
{
    return trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == LegType::Transport;
}

// The stop a transport leg's pace waits for (ScanPaceMs, CheckPaceMs, ScanDue): the boarding stop while the bot waits
// or boards, the far stop while it rides (the from-stop once the far stop's rows are spent); none in the other states
inline TravelCrossing::Stop const* PacedStop(Trip const& trip, TravelCrossing::Stop const* boardAt,
                                             TravelCrossing::Stop const* leaveAt)
{
    switch (trip.boarding)
    {
        case Boarding::Wait:
        case Boarding::Board:
            return boardAt;
        case Boarding::Ride:
            return !leaveAt || trip.leaveSpent >= leaveAt->leaveCount ? boardAt : leaveAt;
        default:
            return nullptr;
    }
}

// The scan's pace of a bot on a transport leg (WT70e, PLAN 3.21 (13)), the leg's scan and its checks alike:
// TRANSPORT_SCAN_MS from DECK_LEAD_MS before its vessel stands at the stop it needs (its boarding stop while it waits,
// the far stop while it rides; the from-stop once the far stop's rows are spent) until it crossed or the vessel left,
// and while that stop has no window and the vessel is on the bot's map; a crossing tracked, a leave and the get-off
// too. Else TRANSPORT_SLOW_SCAN_MS: the walk to the dock, a wait or a ride with no docking near, a vessel on another
// map or not seen yet. O(1): the last scan's progress against the stop's window
inline std::uint32_t ScanPaceMs(Trip const& trip, TravelCrossing::Stop const* boardAt,
                                TravelCrossing::Stop const* leaveAt, std::uint32_t mapId, std::uint32_t nowMs)
{
    if (trip.offFirst.sinceMs || trip.crossMs || trip.cancelled)
        return TRANSPORT_SCAN_MS;
    if (!PacesFollowers(trip))
        return TRANSPORT_SLOW_SCAN_MS;
    if (trip.boarding == Boarding::Leave || trip.boarding == Boarding::Back)
        return TRANSPORT_SCAN_MS;
    TravelCrossing::Stop const* const needs = PacedStop(trip, boardAt, leaveAt);
    if (!needs || !trip.sight.found || trip.sight.at.mapId != mapId)
        return TRANSPORT_SLOW_SCAN_MS;
    if (!needs->hasWindow || !needs->periodMs)
        return TRANSPORT_SCAN_MS;
    return DocksInMs(trip, *needs, nowMs) <= static_cast<std::int64_t>(DECK_LEAD_MS) ? TRANSPORT_SCAN_MS
                                                                                     : TRANSPORT_SLOW_SCAN_MS;
}

// The check aimed at the docking (WT70e-d): the engine starts a bot's next check its stagger (CheckStaggerMs: the
// guid's 0-200 ms) after the delay asked for, so at the scan's pace the first check in a stand came up to the pace plus
// the stagger (and the map's tick) into it, and a lift's 1.3-s stand was spent before the crossing's time plus
// CROSS_SLACK_MS (152614, WT70e-d3). So, from a check with the docking docksInMs ahead, the time to it is cut into
// equal steps of at most the pace plus the stagger, and the delay asked is a step minus the stagger: the last check
// lands on the docking's first ms. Equal steps, because a regular step can leave the docking nearer than the stagger,
// which no delay reaches; each check recomputes from its own time, so a late tick is made up by the next step. The
// docking inside the stagger already: the shortest delay. Standing, or no docking foreseen: the pace. O(1)
inline std::uint32_t AimedPaceMs(std::uint32_t paceMs, std::int64_t docksInMs, std::uint32_t staggerMs)
{
    if (docksInMs <= 0 || docksInMs == NO_DEADLINE)
        return paceMs;
    std::int64_t const stepMs = static_cast<std::int64_t>(paceMs) + staggerMs;
    std::int64_t const steps = (docksInMs + stepMs - 1) / stepMs;
    return static_cast<std::uint32_t>(std::max<std::int64_t>(1, docksInMs / steps - staggerMs));
}

// The pace of a transport-leg bot's checks (BotTravel::PaceMs through TransportLegPaceMs): the scan's pace
// (ScanPaceMs), aimed at the docking (AimedPaceMs) while it is fast for the docking of the stop it needs
inline std::uint32_t CheckPaceMs(Trip const& trip, TravelCrossing::Stop const* boardAt,
                                 TravelCrossing::Stop const* leaveAt, std::uint32_t mapId, std::uint32_t nowMs,
                                 std::uint32_t staggerMs)
{
    std::uint32_t const paceMs = ScanPaceMs(trip, boardAt, leaveAt, mapId, nowMs);
    TravelCrossing::Stop const* const needs = PacedStop(trip, boardAt, leaveAt);
    if (paceMs != TRANSPORT_SCAN_MS || !needs || trip.offFirst.sinceMs || trip.crossMs || trip.cancelled)
        return paceMs;
    return AimedPaceMs(paceMs, DocksInMs(trip, *needs, nowMs), staggerMs);
}

// The leg's scan is due at the scan's pace (ScanPaceMs since the last scan, sinceScanMs) and also at the first check
// at or after the docking of the stop it needs when the last sight saw the vessel still on its way there: the aimed
// check (AimedPaceMs) comes sooner than the pace after a scan, and the stand test reads a sight at the stop. O(1)
inline bool ScanDue(Trip const& trip, TravelCrossing::Stop const* boardAt, TravelCrossing::Stop const* leaveAt,
                    std::uint32_t mapId, std::uint32_t sinceScanMs, std::uint32_t nowMs)
{
    if (sinceScanMs >= ScanPaceMs(trip, boardAt, leaveAt, mapId, nowMs))
        return true;
    TravelCrossing::Stop const* const needs = PacedStop(trip, boardAt, leaveAt);
    if (!needs || !trip.sight.found)
        return false;
    std::int64_t const docksInMs = DocksInMs(trip, *needs, trip.sightMs);
    return docksInMs > 0 && docksInMs != NO_DEADLINE && static_cast<std::int64_t>(nowMs - trip.sightMs) >= docksInMs;
}

// A crossing in flight owns the bot (WT70e-b3): while the spline of its own crossing runs (the leg's or a follower's;
// crossingLeftMs its time left), the bot's next check comes after the move's end plus the pace it has (none:
// TRANSPORT_SCAN_MS), at most CROSS_MAX_MS out. A check between replaced the boats' jumps mid-air (an action's stop or
// facing is a new spline at the bot's place), and the passenger check judges a crossing by its own spline. None
// running: the pace as it is
inline std::optional<std::uint32_t> CrossingPaceMs(std::optional<std::uint32_t> paceMs, std::int32_t crossingLeftMs)
{
    if (crossingLeftMs <= 0)
        return paceMs;
    std::uint32_t const leftMs = std::min<std::uint32_t>(static_cast<std::uint32_t>(crossingLeftMs), CROSS_MAX_MS);
    return leftMs + paceMs.value_or(TRANSPORT_SCAN_MS);
}

// Once per transport leg, as it starts: the bot wakes its followers (their next check at the scan's pace), so the
// switch to the scan's pace does not wait for a follower's slow check
inline bool WakeFollowers(Trip& trip)
{
    if (!PacesFollowers(trip) || trip.followersWoken)
        return false;
    trip.followersWoken = true;
    return true;
}

// The follower's walk to the current boarding row's dock point was issued from `yards` away (mark: the glue's)
inline void FollowWalkIssued(FollowCrossing& follow, float yards, std::uint32_t mark)
{
    follow.walkYards = std::max(yards, 0.01f);
    follow.walkMark = mark;
}

// The follower's walk to the dock point ended short of it, the bot `yards` away, or was refused for lack of a path
// (refused). A walk that brought the bot at least DOCK_REACH_YARDS nearer is walked again (true); one that did not,
// or a refused one, gives the dock point up: the row is spent and the next row is walked to, as the leg's rider
// spends a row whose dock point its mover gave up (DockPointGivenUp, RowRefused). No walk issued on this row: walk
inline bool FollowWalkEnded(FollowCrossing& follow, TravelCrossing::Stop const& stop, float yards, bool refused,
                            std::vector<TransportNote>& notes)
{
    bool const issued = follow.walkYards > 0.0f;
    if (!refused && (!issued || follow.walkYards - yards >= DOCK_REACH_YARDS))
    {
        follow.walkYards = 0.0f;
        follow.walkMark = 0;
        return true;
    }
    if (TravelCrossing::Row const* const row = FollowRow(follow, stop, follow.direction))
        FollowSpend(follow, stop.entry, TravelCrossing::EventAmount(stop.stop, follow.direction, row->seq), notes);
    return false;
}

// The glue launched the follower's crossing by the current row: `cross`, tracked until its outcome
inline void FollowCrossIssued(FollowCrossing& follow, TravelCrossing::Stop const& stop,
                              TravelCrossing::Direction direction, std::uint32_t nowMs,
                              std::vector<TransportNote>& notes)
{
    TravelCrossing::Row const* const row = FollowRow(follow, stop, direction);
    if (!row)
        return;
    follow.crossMs = std::max<std::uint32_t>(nowMs, 1);
    follow.crossEntry = stop.entry;
    follow.crossAmount = TravelCrossing::EventAmount(stop.stop, direction, row->seq);
    notes.push_back({TransportEvent::Cross, follow.crossEntry, follow.crossAmount});
}

// Riding with its master: the vessel's path finder refused the deck walk ahead of the docking. No row is spent (at
// the stop the row is tried as ever) and the walk ahead is not asked again on this ride
inline void FollowAheadRefused(FollowCrossing& follow) { follow.aheadRefused = true; }

// The vessel's path finder refused the deck path to the current leaving row's deck point: the row is spent
inline void FollowRowRefused(FollowCrossing& follow, TravelCrossing::Stop const& stop,
                             TravelCrossing::Direction direction, std::vector<TransportNote>& notes)
{
    if (TravelCrossing::Row const* const row = FollowRow(follow, stop, direction))
        FollowSpend(follow, stop.entry, TravelCrossing::EventAmount(stop.stop, direction, row->seq), notes);
}

// The stored row a transport leg (or the get-off) works with now: the from-stop's boarding row in use before the ride
// (the rows before it are spent), the far stop's first unspent leaving row in Leave, the from-stop's in Back, and for
// the get-off the first unspent leaving row of the stop the vessel stands at (Observation::leaveAt). The follower reads
// its crossing's points from it; the rules name none
struct RowRef
{
    TravelCrossing::Stop const* stop{nullptr};
    TravelCrossing::Direction direction{TravelCrossing::Direction::Board};
    std::uint8_t index{0};

    // Null: no stop record, or its rows of this direction are spent
    TravelCrossing::Row const* Get() const
    {
        if (!stop)
            return nullptr;
        std::span<TravelCrossing::Row const> const rows = stop->Rows(direction);
        return index < rows.size() ? &rows[index] : nullptr;
    }

    // The row's Transport event amount (TravelCrossing::EventAmount; 0 without a stop record)
    std::uint32_t Amount() const
    {
        if (!stop)
            return 0;
        TravelCrossing::Row const* const row = Get();
        return TravelCrossing::EventAmount(stop->stop, direction, row ? row->seq : index);
    }
};

// Riding: the row the bot leaves by next, the far stop's while a leaving row is left there, else the from-stop's (the
// way back); its Get() is null when none is left
inline RowRef RideExitRow(Trip const& trip, Observation const& seen)
{
    using TravelCrossing::Direction;
    if (seen.leaveAt && trip.leaveSpent < seen.leaveAt->leaveCount)
        return {seen.leaveAt, Direction::Leave, trip.leaveSpent};
    return {seen.boardAt, Direction::Leave, trip.backSpent};
}

inline RowRef RowNow(Trip const& trip, Observation const& seen)
{
    using TravelCrossing::Direction;
    if (trip.offFirst.sinceMs)
        return {seen.leaveAt, Direction::Leave, trip.offFirst.spent};
    switch (trip.boarding)
    {
        case Boarding::Ride:
            return RideExitRow(trip, seen);
        case Boarding::Leave:
            return {seen.leaveAt, Direction::Leave, trip.leaveSpent};
        case Boarding::Back:
            return {seen.boardAt, Direction::Leave, trip.backSpent};
        default:
            return {seen.boardAt, Direction::Board, trip.row};
    }
}

// The follower issued the crossing by the current row (its one crossing function launched the spline): `cross`. The
// move is tracked from here until its outcome, at most CROSS_MAX_MS
inline void CrossIssued(Trip& trip, Observation const& seen)
{
    RowRef const ref = RowNow(trip, seen);
    if (!ref.Get())
        return;
    trip.crossMs = std::max<std::uint32_t>(seen.nowMs, 1);
    trip.crossAmount = ref.Amount();
    trip.cancelled = false;
    trip.transportNotes.push_back({TransportEvent::Cross, ref.stop->entry, trip.crossAmount});
}

// A crossing is tracked. The follower issues none meanwhile, and discards a move of its own that the rules no longer
// track (CROSS_MAX_MS passed, the get-off began, the leg ended)
inline bool CrossUnderWay(Trip const& trip) { return trip.crossMs != 0; }

// The current row is spent (WT.53: a row that failed is not tried again on the leg): cross_failed with its amount. A
// boarding row: back to the approach, for the next row. The far stop's last leaving row: no_exit (the leg rides back,
// Boarding::Back)
inline void SpendRow(Trip& trip, Observation const& seen)
{
    RowRef const ref = RowNow(trip, seen);
    bool const getOff = trip.offFirst.sinceMs != 0;
    if (!ref.Get() || (!getOff && trip.boarding == Boarding::Ride))
        return;
    trip.transportNotes.push_back({TransportEvent::CrossFailed, ref.stop->entry, ref.Amount()});
    if (getOff)
    {
        ++trip.offFirst.spent;
        return;
    }
    switch (trip.boarding)
    {
        case Boarding::Leave:
            if (++trip.leaveSpent >= ref.stop->leaveCount)
                trip.transportNotes.push_back({TransportEvent::NoExit, ref.stop->entry, 0});
            break;
        case Boarding::Back:
            ++trip.backSpent;
            break;
        default:
            ++trip.row;
            trip.boarding = Boarding::Approach;
            trip.stateMs = seen.nowMs;
            break;
    }
}

// The follower could not use the current row: the mover gave its dock point up (the approach), or the vessel's path
// finder refused the deck path to its deck point (Leave, Back, the get-off). The row is spent; the next step takes the
// next one or ends as the state table says. Not while a crossing is tracked (its outcome decides)
inline void RowRefused(Trip& trip, Observation const& seen)
{
    if (trip.crossMs || trip.cancelled)
        return;
    RowRef const ref = RowNow(trip, seen);
    // The walk ahead of the docking (riding): not asked again on this ride; at the stop the row is tried as ever
    if (trip.boarding == Boarding::Ride && !trip.offFirst.sinceMs)
        trip.aheadRefused = true;
    else
        SpendRow(trip, seen);
    // PA76: a get-off's stop whose rows were all refused so (OffFirst::boxed)
    OffFirst& off = trip.offFirst;
    if (off.sinceMs && ref.Get() && ++off.refused >= ref.stop->leaveCount)
        ++off.boxed;
}

// The follower's one try for a place aboard (Act::Stand): taken (a complete deck path to the drawn deck point), or the
// bot stays where it is. Once per boarding either way: no second draw, no straight line
inline void NotePlace(Trip& trip, bool taken)
{
    if (trip.placed || !trip.passengerGuid || trip.legIdx >= trip.legs.size())
        return;
    trip.placed = true;
    trip.transportNotes.push_back({TransportEvent::Place, trip.legs[trip.legIdx].object, taken ? 1u : 0u});
}

enum class CrossState : std::uint8_t
{
    None,      // no crossing is tracked
    UnderWay,  // issued, no outcome yet
    Pending,   // it ended without success; the next scan says whether the vessel still stands
    Failed,    // the vessel stood: cross_failed, the row is spent (SpendRow)
    Cut        // the vessel had left: cross_cut, the row stays
};

// A tracked crossing that did not succeed: the passenger check cancelled it, or it has no outcome CROSS_MAX_MS after
// its issue. Whether the row failed or the vessel left under it is read from a scan taken at or after that moment,
// never from an older one (a departure between two scans would spend a good row)
inline CrossState SettleCrossing(Trip& trip, Observation const& seen, TravelCrossing::Stop const* stop,
                                 std::uint32_t entry)
{
    using TravelLifecycle::Outcome;
    bool const cancelled = seen.passengerOutcome == Outcome::Cancelled || seen.passengerOutcome == Outcome::Lost;
    if (trip.crossMs && (cancelled || seen.nowMs - trip.crossMs >= CROSS_MAX_MS))
    {
        trip.crossMs = 0;
        trip.cancelled = true;
    }
    if (trip.crossMs)
        return CrossState::UnderWay;
    if (!trip.cancelled)
        return CrossState::None;
    if (!seen.transport.scanned)
        return CrossState::Pending;
    trip.cancelled = false;
    if (stop && PosedAt(trip.sight, *stop))
    {
        SpendRow(trip, seen);
        return CrossState::Failed;
    }
    trip.transportNotes.push_back({TransportEvent::CrossCut, entry, trip.crossAmount});
    return CrossState::Cut;
}

// The leg's combat time so far (ended stretches and the running one)
inline std::uint32_t CombatMs(Trip const& trip, std::uint32_t nowMs)
{
    LegRecord const& record = trip.record;
    return record.combatMs + (record.combatSinceMs ? nowMs - record.combatSinceMs : 0);
}

// The leg's end aboard: `fight` with the seconds the bot fought since it boarded. Fights aboard are not the leg's (the
// follower does not run in combat); the ride clock ends a long one
inline void NoteFight(Trip& trip, std::uint32_t entry, std::uint32_t nowMs)
{
    if (!trip.passengerGuid)
        return;
    std::uint32_t const totalMs = CombatMs(trip, nowMs);
    std::uint32_t const aboardMs = totalMs > trip.boardCombatMs ? totalMs - trip.boardCombatMs : 0;
    if (aboardMs >= 1000)
        trip.transportNotes.push_back({TransportEvent::Fight, entry, aboardMs / 1000});
}

// A transport leg by stored crossings (WT70c, WT.53; PLAN 3.21 (3)): no search, no ray cast, no hop, no teleport.
// - Approach: walk on the world mesh to the current boarding row's dock point; within DOCK_REACH_YARDS `attempt` (once
//   per leg) and Wait. No boarding row, no leaving row at the far stop, or a seen vessel without a mesh: `no_crossing`
//   at once, before any walk.
// - Wait: stand on the dock point; off it, back to Approach. The vessel stands at the stop's pose with time for the
//   row: Board.
// - Board: the follower crosses by the row (one tracked move, CrossIssued). Boarded: `crossed`, `boarded`, Ride. The
//   move cancelled and the vessel gone: `cross_cut`, after MISS_GRACE_MS `missed`, Wait, the same row at the next
//   docking. Cancelled while the vessel stands: `cross_failed`, the row is spent, Approach with the next; none left:
//   the leg fails crossing_failed.
// - Ride: take a place once (Act::Stand, NotePlace), then stay; from DECK_LEAD_MS before the docking at the stop it
//   leaves by (by that stop's window) on the leaving row's deck point (Act::Deck). The vessel stands at the far stop:
//   `leave`, Leave. The
//   far stop's leaving rows spent and it stands at the from-stop: Back.
// - Leave: walk the deck to the leaving row's deck point (Act::Deck), then cross by the row (Act::Disembark). Exited:
//   `crossed`, `arrived`, done. The vessel leaves first: `stuck_aboard`, Ride (the round trip brings it back). The deck
//   path refused (RowRefused) or the crossing cancelled while it stands: the row is spent, the next; none: `no_exit`,
//   Ride.
// - Back: as Leave, at the from-stop by that stop's leaving rows. Exited: `back`, the leg fails no_exit. No row works:
//   Ride.
// Every state ends: off the vessel by the wait clock (WAIT_PERIODS periods from the leg's start), aboard by the ride
// clock (RIDE_PERIODS from the boarding), a crossing by CROSS_MAX_MS (NextDeadlineMs is the clocks' one reader). A
// vessel that docks under the waiting bot boards it by intent (BoardedByIntent), without a crossing
inline Decision StepTransport(Trip& trip, Observation const& seen)
{
    using TravelCrossing::Direction;
    using TravelLifecycle::Outcome;
    Leg const& leg = trip.legs[trip.legIdx];
    std::uint32_t const nowMs = seen.nowMs;
    TravelCrossing::Stop const* const boardAt = seen.boardAt;
    TravelCrossing::Stop const* const leaveAt = seen.leaveAt;
    auto const enter = [&trip, nowMs](Boarding state)
    {
        trip.boarding = state;
        trip.stateMs = nowMs;
    };
    auto const note = [&trip, &leg](TransportEvent event, std::uint32_t amount)
    { trip.transportNotes.push_back({event, leg.object, amount}); };
    auto const seconds = [nowMs](std::uint32_t sinceMs) { return (nowMs - sinceMs) / 1000; };
    // The leg's end: no crossing is tracked any more, and a fight aboard is reported
    auto const end = [&trip, &leg, nowMs](Act act, FailReason reason)
    {
        trip.crossMs = 0;
        trip.cancelled = false;
        NoteFight(trip, leg.object, nowMs);
        return Decision{act, act == Act::Done ? leg.to : Point{}, reason};
    };
    auto const fail = [&end](FailReason reason) { return end(Act::Fail, reason); };
    auto const dockOf = [](TravelCrossing::Stop const& stop, TravelCrossing::Row const& row)
    { return Point{stop.mapId, row.dock.x, row.dock.y, row.dock.z}; };

    if (!seen.membershipAvailable)
        return {Act::Wait, leg.to, FailReason::None};
    if (seen.transport.scanned)
        NoteScan(trip, seen);
    // Boarded: by the crossing's outcome, or the leg's vessel docked under the bot and the passenger check attached it
    bool const crossed = trip.boarding == Boarding::Board && seen.passengerOutcome == Outcome::Boarded;
    if (!trip.passengerGuid && seen.aboardGuid &&
        ((crossed && seen.aboard == leg.object) || (!seen.boardMotion && BoardedByIntent(trip, seen.aboardGuid))))
    {
        if (crossed)
            note(TransportEvent::Crossed, trip.crossAmount);
        note(TransportEvent::Boarded, seconds(trip.waitSinceMs));
        trip.passengerGuid = seen.aboardGuid;
        trip.boardedMs = nowMs;
        trip.crossMs = 0;
        trip.cancelled = false;
        trip.placed = false;
        trip.aheadRefused = false;
        trip.boardCombatMs = CombatMs(trip, nowMs);
        enter(Boarding::Ride);
    }
    if (trip.passengerGuid)
    {
        bool const back = trip.boarding == Boarding::Back;
        bool const leaving = trip.boarding == Boarding::Leave || back;
        if (seen.aboardGuid != trip.passengerGuid)
        {
            if (!seen.aboardGuid && leaving && seen.passengerOutcome == Outcome::Exited)
            {
                note(TransportEvent::Crossed, trip.crossAmount);
                note(back ? TransportEvent::Back : TransportEvent::Arrived, seconds(trip.boardedMs));
                // Back ashore where it boarded: the leg failed, the replan leaves this link out (FailureOf)
                return back ? fail(FailReason::NoExit) : end(Act::Done, FailReason::None);
            }
            note(TransportEvent::Lost, seconds(trip.boardedMs));
            return fail(FailReason::TransportLost);
        }
        if (NextDeadlineMs(trip, nowMs, seen.legMs) < 0)
            return fail(FailReason::Timeout);
        if (seen.bot.mapId != leg.from.mapId && seen.bot.mapId != leg.to.mapId)
            return fail(FailReason::WrongMap);
        TravelCrossing::Stop const* const exitAt = back ? boardAt : leaveAt;
        if (leaving)
        {
            CrossState const crossing = SettleCrossing(trip, seen, exitAt, leg.object);
            if (crossing == CrossState::UnderWay)
                return {Act::Disembark, leg.to, FailReason::None};
            if (crossing == CrossState::Pending)
                return {Act::Wait, leg.to, FailReason::None};
        }
        // Where it leaves now: the far stop while a leaving row is left there; with those spent, the from-stop
        bool const exitless = !leaveAt || trip.leaveSpent >= leaveAt->leaveCount;
        TravelCrossing::Stop const* by = nullptr;
        if (!exitless && Stood(trip, *leaveAt))
            by = leaveAt;
        else if (exitless && boardAt && trip.backSpent < boardAt->leaveCount && Stood(trip, *boardAt))
            by = boardAt;
        if (by)
        {
            Boarding const state = by == leaveAt ? Boarding::Leave : Boarding::Back;
            if (trip.boarding != state)
            {
                if (state == Boarding::Leave)
                    note(TransportEvent::Leave, seconds(trip.boardedMs));
                enter(state);
            }
            TravelCrossing::Row const& row = by->leave[state == Boarding::Leave ? trip.leaveSpent : trip.backSpent];
            Point const dock = dockOf(*by, row);
            float const away = OffsetYards(seen.offset, row.deck);
            if (away > DECK_REACH_YARDS)
                return {Act::Deck, dock, FailReason::None};
            // Too late for the row at this docking: it leaves with the bot (stuck_aboard) and comes round again
            if (!HasTimeFor(trip, *by, TravelCrossing::MoveOf(row, Direction::Leave, away), nowMs))
                return {Act::Wait, dock, FailReason::None};
            return {Act::Disembark, dock, FailReason::None};
        }
        if (leaving)
        {
            // It left with the bot (stuck_aboard), or the stop's rows are spent while it stands: the ride goes on
            if (!exitAt || !Stood(trip, *exitAt))
                note(TransportEvent::StuckAboard, seconds(trip.stateMs));
            enter(Boarding::Ride);
        }
        // Ahead of the docking (WT70d-b): placed, the rider walks to the row it leaves by once the vessel docks at that
        // stop within DECK_LEAD_MS by its window, so a short stand holds only the crossing. A docking that cannot be
        // foreseen (no window) is walked at the stop, as above
        RowRef const ahead = RideExitRow(trip, seen);
        std::int64_t const docksInMs = ahead.Get() ? DocksInMs(trip, *ahead.stop, nowMs) : NO_DEADLINE;
        // No place within the lead (WT70e, PLAN 3.21 (6)): a rider whose far docking is that near at its boarding takes
        // none (place:0) and walks to the leaving row at once: no two walks in a ride of a few seconds
        if (!trip.placed && docksInMs <= static_cast<std::int64_t>(DECK_LEAD_MS))
            NotePlace(trip, false);
        if (trip.placed && !trip.aheadRefused && ahead.Get() &&
            DeckLeadOf(docksInMs, seen.offset, *ahead.Get()) == DeckLead::Walk)
            return {Act::Deck, dockOf(*ahead.stop, *ahead.Get()), FailReason::None};
        return {trip.placed ? Act::Wait : Act::Stand, leg.to, FailReason::None};
    }

    if (NextDeadlineMs(trip, nowMs, seen.legMs) < 0)
        return fail(FailReason::Timeout);
    // Aboard a vessel that is not this leg's ride (yet): the passenger check settles it, the wait clock bounds it
    if (seen.aboardGuid)
        return {Act::Wait, leg.to, FailReason::None};
    CrossState const crossing = SettleCrossing(trip, seen, boardAt, leg.object);
    // No crossing, no ride (WT.53): every boarding row failed while the vessel stood; or the stop has no boarding row,
    // the far stop no leaving row, or the vessel seen holds no mesh. Before any walk, and never a fallback
    if (boardAt && boardAt->boardCount && trip.row >= boardAt->boardCount)
        return fail(FailReason::CrossingFailed);
    RowRef const board{boardAt, Direction::Board, trip.row};
    if (!board.Get() || !leaveAt || !leaveAt->leaveCount || (trip.sight.found && !trip.sight.mesh))
    {
        note(TransportEvent::NoCrossing, board.Amount());
        return fail(FailReason::NoCrossing);
    }
    if (seen.bot.mapId != leg.from.mapId)
        return fail(FailReason::WrongMap);
    TravelCrossing::Row const& row = *board.Get();
    Point const dock = dockOf(*boardAt, row);
    if (crossing == CrossState::UnderWay)
        return {Act::Board, dock, FailReason::None};
    if (crossing == CrossState::Pending)
        return {Act::Wait, dock, FailReason::None};
    if (crossing == CrossState::Cut)
    {
        trip.departed = true;
        trip.departedMs = nowMs;
    }
    bool const atDock = seen.bot.mapId == dock.mapId && Distance(seen.bot, dock) <= DOCK_REACH_YARDS;
    if (trip.boarding == Boarding::Approach)
    {
        if (!atDock)
            return {Act::Walk, dock, FailReason::None};
        if (!trip.attempted)
        {
            trip.attempted = true;
            note(TransportEvent::Attempt, seconds(trip.legStartMs));
            trip.waitSinceMs = nowMs;
        }
        enter(Boarding::Wait);
    }
    bool const ready =
        atDock &&
        HasTimeFor(trip, *boardAt, TravelCrossing::MoveOf(row, Direction::Board, Distance(seen.bot, dock)), nowMs);
    if (trip.boarding == Boarding::Wait)
    {
        if (!atDock)
        {
            enter(Boarding::Approach);
            return {Act::Walk, dock, FailReason::None};
        }
        if (!ready)
        {
            // The car held for the followers has gone (its stand ran out): the next one is boarded whatever happens
            if (trip.carHeld)
            {
                trip.carHeld = false;
                trip.carLetGo = true;
            }
            return {Act::Wait, dock, FailReason::None};
        }
        // PA170 (design case 3 rule 2): a near follower not at the dock yet: the bot lets this one car go
        if (!seen.followersAtDock && !trip.carLetGo)
        {
            if (!trip.carHeld)
                note(TransportEvent::LetGo, seconds(trip.waitSinceMs));
            trip.carHeld = true;
            return {Act::Wait, dock, FailReason::None};
        }
        trip.departed = false;
        enter(Boarding::Board);
    }
    // Board: the follower issues the crossing by the row once the bot is ready for it (its readiness gate)
    if (Stood(trip, *boardAt))
    {
        trip.departed = false;
        return {ready ? Act::Board : Act::Wait, dock, FailReason::None};
    }
    if (!trip.departed)
    {
        trip.departed = true;
        trip.departedMs = nowMs;
    }
    if (nowMs - trip.departedMs < MISS_GRACE_MS)
        return {Act::Wait, dock, FailReason::None};
    trip.misses = static_cast<std::uint8_t>(std::min(trip.misses + 1, 255));
    note(TransportEvent::Missed, trip.misses);
    enter(Boarding::Wait);
    return {Act::Wait, dock, FailReason::None};
}

// The gate before a trip's end, a route request or a walk (WT19-d): aboard a ship or zeppelin (its entry, 0 = none) the
// bot gets off first, bounded by the ship's period (LEG_SLACK_MS while unknown). True: the end, request or walk waits
// for StepOffFirst. Not while one is under way, and not again on a trip after a period passed aboard
inline bool BeginOffFirst(Trip& trip, std::uint32_t shipEntry, std::uint64_t guid, std::uint32_t periodMs,
                          std::uint32_t nowMs, OffFirstEnd end = OffFirstEnd::None, char const* why = nullptr,
                          char const* source = nullptr, StatusEnd::Outcome outcome = StatusEnd::Outcome::Abandoned)
{
    OffFirst& off = trip.offFirst;
    if (!guid || off.sinceMs || off.gaveUp)
        return false;
    off.sinceMs = std::max<std::uint32_t>(nowMs, 1);
    off.entry = shipEntry;
    off.guid = guid;
    off.boundMs = periodMs ? periodMs : LEG_SLACK_MS;
    off.end = end;
    off.why = why;
    off.source = source;
    off.outcome = outcome;
    off.stop = TravelCrossing::NO_STOP;
    off.spent = 0;
    off.refused = 0;
    off.boxed = 0;
    off.crossed = false;
    // The scans start anew, and a crossing of the leg is tracked no more (the follower discards its move)
    trip.sight = {};
    trip.sightMs = 0;
    trip.posedMs = 0;
    trip.crossMs = 0;
    trip.cancelled = false;
    trip.transportNotes.push_back({TransportEvent::OffFirst, shipEntry, off.boundMs / 1000});
    return true;
}

// PA39b (G340): a bot aboard a vessel with no trip of its own (its status runs on the deck) gets off at the vessel's
// next stop, by the get-off of a trip (BeginOffFirst, StepOffFirst) on a trip of its own without legs, bounded by one
// period. Nobody else owns its passage: not a held trip (its own get-off gate), a follower whose master rides the same
// vessel or a player's bot (the follow strategy), a test placement still pending, or a battleground. A get-off that
// gave up (stuck_aboard, a period aboard) begins again on the next check: the bot tries at every stop of the next
// period too, so it is never left riding back and forth, and the rows stay bounded at one stuck_aboard per period
enum class VesselLeave : std::uint8_t
{
    None,   // nothing to do; a get-off under way is dropped
    Begin,  // off_first
    Step    // StepOffFirst
};

struct VesselLeaveFacts
{
    std::uint64_t aboardGuid{0};  // the vessel the bot rides (its membership), 0: none
    bool tripHeld{false};
    bool owned{false};      // a follower at its master's vessel, a player's bot, a test placement, a battleground
    bool underWay{false};   // the trip-less get-off has begun (OffFirst::sinceMs)
    bool car{false};        // the vessel is a lift's or the tram's car
    bool carLeaves{false};  // that car has stop records with leaving rows
};

// A lift's or the tram's car is a ship to this rule where its stop records have leaving rows (G412: a rider with no
// trip stood on its car for good); a car without them is not, it would give a stuck_aboard every period
constexpr VesselLeave DecideVesselLeave(VesselLeaveFacts const& facts)
{
    if (facts.tripHeld || facts.owned)
        return VesselLeave::None;
    if (facts.underWay)
        return VesselLeave::Step;
    return facts.aboardGuid && (!facts.car || facts.carLeaves) ? VesselLeave::Begin : VesselLeave::None;
}

// The travel's reasons to keep the bot on foot (the mount policy's onFoot; TravelKeepsOnFoot), one rule for every
// status (G411: an errand's rider was asked only about its tame or stable stop and mounted aboard): an errand's tame
// (Tame Beast is not cast mounted; WU21b-2) or stable visit (a mounted hunter's pet is away, WU21c), a get-off, the
// trip-less one too (PA39b: a mount cast on every check held its deck walk and crossing, the bot rode on to
// stuck_aboard), and a transport leg from its dock on (WT54-7: also while it waits there)
struct OnFootFacts
{
    bool errandVisit{false};    // an errand arrived at its tame or stable stop
    bool vesselOff{false};      // the trip-less get-off is under way (VesselLeave)
    Trip const* trip{nullptr};  // the held trip, null: none
};

inline bool KeepsOnFoot(OnFootFacts const& facts)
{
    if (facts.errandVisit || facts.vesselOff)
        return true;
    if (!facts.trip)
        return false;
    Trip const& trip = *facts.trip;
    if (trip.offFirst.sinceMs)
        return true;
    return trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == TravelRoute::LegType::Transport;
}

// Upkeep that holds the bot's checks starts on a transport leg only with the docking it needs at least this far ahead:
// a drink holds them up to 27 s (UseItemAction's drink, the food cheat's 20 s), plus a margin
constexpr std::int64_t UPKEEP_LEAD_MS = 30000;

// What a transport leg lets start beside it (PA91: a mage conjured and drank after its crossing at a lift began,
// the drink held its checks 17 s, it boarded late and rode on to stuck_aboard): upkeep that holds the bot's checks
// (eat, drink) waits from the leg's start at its dock to its end, the trip's get-off first too, unless the bot
// waits or rides with the docking it needs foreseen more than UPKEEP_LEAD_MS ahead (DocksInMs, docksInMs), so a
// wait or a ride far from its docking still eats and drinks. A crossing tracked or cut, the boarding, the leave
// and the way back hold it; a docking not foreseen (no window, the vessel not seen on the bot's map) holds it
// too: a car's period is short, and the leg's own deadline ends every wait. Fights, death and healing are not
// upkeep. O(1)
inline bool HoldsUpkeep(Trip const* trip, std::int64_t docksInMs)
{
    if (!trip)
        return false;
    if (trip->offFirst.sinceMs)
        return true;
    if (trip->legIdx >= trip->legs.size() || trip->legs[trip->legIdx].type != TravelRoute::LegType::Transport)
        return false;
    if (trip->crossMs || trip->cancelled)
        return true;
    if (trip->boarding != Boarding::Wait && trip->boarding != Boarding::Ride)
        return true;
    return docksInMs == NO_DEADLINE || docksInMs <= UPKEEP_LEAD_MS;
}

// The trip-less get-off's end: ashore, `Transport left` with the seconds since its off_first
inline void NoteLeft(Trip& trip, std::uint32_t entry, std::uint32_t sinceMs, std::uint32_t nowMs)
{
    trip.transportNotes.push_back({TransportEvent::Left, entry, (nowMs - sinceMs) / 1000});
}

enum class OffStep : std::uint8_t
{
    Wait,
    Deck,       // walk the deck to the leaving row's deck point (RowNow)
    Disembark,  // cross by that row
    Off,
    Lost,
    GiveUp
};

// One tick of the get-off (seen.aboard; seen.transport: the ridden vessel's scan, once a TRANSPORT_SCAN_MS;
// seen.leaveAt: the stop record the vessel stands at, null at none). It leaves by that stop's leaving rows under the
// leg's stand test; a stop without rows, or with its rows spent, is waited out. Off and GiveUp end it (sinceMs 0;
// off.end and its words stay for the follower)
inline OffStep StepOffFirst(Trip& trip, Observation const& seen)
{
    OffFirst& off = trip.offFirst;
    if (seen.transport.scanned)
        NoteScan(trip, seen);
    if (!seen.membershipAvailable)
        return OffStep::Wait;
    auto const close = [&trip, &off]
    {
        off.sinceMs = 0;
        trip.crossMs = 0;
        trip.cancelled = false;
    };
    if (seen.aboardGuid != off.guid)
    {
        bool const exited = !seen.aboardGuid && seen.passengerOutcome == TravelLifecycle::Outcome::Exited;
        if (exited && trip.crossMs)
            trip.transportNotes.push_back({TransportEvent::Crossed, off.entry, trip.crossAmount});
        close();
        if (exited)
            return OffStep::Off;
        off.gaveUp = true;
        trip.transportNotes.push_back({TransportEvent::Lost, off.entry, 0});
        return OffStep::Lost;
    }
    if (off.sinceMs && NextDeadlineMs(trip, seen.nowMs, seen.legMs) < 0)
    {
        trip.transportNotes.push_back({TransportEvent::StuckAboard, off.entry, (seen.nowMs - off.sinceMs) / 1000});
        close();
        off.gaveUp = true;
        return OffStep::GiveUp;
    }
    TravelCrossing::Stop const* const stop = seen.leaveAt;
    // Another stop: its rows are all unspent
    if (stop && stop->stop != off.stop && !trip.crossMs && !trip.cancelled)
    {
        off.stop = stop->stop;
        off.spent = 0;
        off.refused = 0;
    }
    CrossState const crossing = SettleCrossing(trip, seen, stop, off.entry);
    if (crossing == CrossState::UnderWay)
        return OffStep::Disembark;
    if (crossing == CrossState::Pending)
        return OffStep::Wait;
    if (!stop || off.spent >= stop->leaveCount || !Stood(trip, *stop))
        return OffStep::Wait;
    TravelCrossing::Row const& row = stop->leave[off.spent];
    float const away = OffsetYards(seen.offset, row.deck);
    if (away > DECK_REACH_YARDS)
        return OffStep::Deck;
    TravelCrossing::Move const move = TravelCrossing::MoveOf(row, TravelCrossing::Direction::Leave, away);
    if (!HasTimeFor(trip, *stop, move, seen.nowMs))
        return OffStep::Wait;
    off.crossed = true;
    return OffStep::Disembark;
}

// PA76 (G414): the bound of a rider that cannot get off. A get-off given up after every leaving row of a stop was
// refused by the deck path, with no crossing issued, counts; one from where the last counted (within
// STRANDED_MOVE_YARDS) adds to it, any other end (ashore, lost, a crossing tried, a give-up by time alone) starts anew.
// After STRANDED_GIVE_UPS in a row the bot takes the player's way out, its hearthstone (DP.5; no hop, snap or
// teleport, WT.53), cast at the stop right after its rows there were refused again (off.boxed grew on this tick): a
// cooling stone waits for the next such moment, a missing one gets nothing. The glue calls it on every get-off tick
// after StepOffFirst and the deck walk (boxedBefore: off.boxed before them); O(1)
constexpr std::uint8_t STRANDED_GIVE_UPS = 2;
constexpr float STRANDED_MOVE_YARDS = 2.0f;

inline StrandedExit StrandedStep(Stranded& stranded, OffFirst const& off, OffStep step, std::uint8_t boxedBefore,
                                 TravelLifecycle::Point const& offset, Stone stone)
{
    bool const here = stranded.guid == off.guid && OffsetYards(offset, stranded.offset) <= STRANDED_MOVE_YARDS;
    if (step == OffStep::Off || step == OffStep::Lost || step == OffStep::GiveUp)
    {
        if (step != OffStep::GiveUp || !off.boxed || off.crossed)
            stranded = {};
        else if (!here)
            stranded = {off.guid, {offset.X, offset.Y, offset.Z}, 1, false};
        else if (stranded.giveUps < STRANDED_GIVE_UPS)
            ++stranded.giveUps;
        return StrandedExit::None;
    }
    if (off.boxed == boxedBefore || off.crossed || !here || stranded.giveUps < STRANDED_GIVE_UPS ||
        stone == Stone::Cooling)
        return StrandedExit::None;
    return stone == Stone::Ready ? StrandedExit::Hearth : StrandedExit::Missing;
}

// The exit's row, `Transport stranded_hearth`: 1 the cast began (each one; the stone's cooldown spaces them), 0 it did
// not (no stone, or the core refused it), once
inline void NoteStrandedExit(Trip& trip, Stranded& stranded, bool cast)
{
    if (!cast && stranded.told)
        return;
    stranded.told = stranded.told || !cast;
    trip.transportNotes.push_back({TransportEvent::StrandedHearth, trip.offFirst.entry, cast ? 1u : 0u});
}

// ---- The crossing in hand: one rule for a vessel's edge (consolidation 5, CN.110) ----
// The trip, the get-off and the follower each say which stop, which direction and what comes next. StepCrossing says
// what the bot does at that edge. Until they ask it, only tests/vessel-crossing-selftest.cpp calls it, which compares
// it with StepTransport, StepOffFirst and FollowStep

// One wrong rule at a time, for the selftest; the server builds with none
enum class CrossMutant : std::uint8_t
{
    None,
    NoSlack,
    PoseIsEnough,
    CarAtFirstLook,
    CreepIgnored,
    AgeIgnored,
    OldLookJudges,
    CutSpendsRow,
    CutForgetsRow,
    NoLongestStep,
    SpentRowAgain,
    RowsKeptAtNextStop,
    DeckAtAnyTime,
    DeckOnlyAtStop,
    DockReachWide,
    WalkedAgainForEver,
    Count
};

#ifdef CROSSING_MUTANTS
inline CrossMutant crossMutant = CrossMutant::None;
inline bool Wrong(CrossMutant which) { return crossMutant == which; }
#else
constexpr bool Wrong(CrossMutant) { return false; }
#endif

// What the owner of a crossing asks, and what the bot sees
struct CrossView
{
    std::uint32_t nowMs{0};
    CrossFor who{CrossFor::Trip};
    // The edge: the stop's record and its index. Null: none now, a step that began is only seen to its end
    TravelCrossing::Stop const* stop{nullptr};
    std::uint32_t stopIndex{TravelCrossing::NO_STOP};
    TravelCrossing::Direction direction{TravelCrossing::Direction::Board};
    // The last look at the vessel: when, whether it is new with this view, the stop whose pose the vessel had (NO_STOP:
    // none), whether it had moved since the look before, and its place in its period then
    std::uint32_t lookMs{0};
    bool looked{false};
    std::uint32_t at{TravelCrossing::NO_STOP};
    bool moved{false};
    bool found{false};
    std::uint32_t progressMs{0};
    TravelRoute::Point bot;
    TravelLifecycle::Point offset;  // aboard
    // The passenger check's verdict on the step, where the owner takes it for this vessel
    std::optional<TravelLifecycle::Outcome> outcome;
    // Aboard the bot walks to its row while the vessel stands, and from this long before it docks. -1: not before;
    // NO_DEADLINE: at any time
    std::int64_t leadMs{-1};
};

enum class CrossWord : std::uint8_t
{
    None,      // no edge asked, and no step under way
    Walk,      // to the row's dock point
    Deck,      // on the deck to the row's deck point
    Wait,      // for the vessel, or (Crossing::ended) for the look that judges the step
    Cross,     // now, by the row (CrossBegun once it is issued)
    UnderWay,  // the step runs
    Across,
    CutOff,  // the vessel left during the step; the row stays
    NoRow    // every row of the edge is spent, or it has none
};

struct CrossAnswer
{
    CrossWord word{CrossWord::None};
    TravelCrossing::Row const* row{nullptr};  // Walk, Deck, Wait, Cross
    TravelCrossing::Move move;                // Cross: as the stand test timed it
    bool stands{false};                       // the last look saw the vessel stand at the stop
};

// The bot turns to an edge: another one than before has every row, and nothing was seen there yet
inline void TurnTo(Crossing& crossing, CrossFor who, std::uint32_t stopIndex, TravelCrossing::Direction direction)
{
    if (crossing.who == who && crossing.stop == stopIndex && crossing.direction == direction)
        return;
    std::uint8_t const row = Wrong(CrossMutant::RowsKeptAtNextStop) ? crossing.row : 0;
    crossing = {};
    crossing.who = who;
    crossing.stop = stopIndex;
    crossing.direction = direction;
    crossing.row = row;
}

// A look at the vessel, also on a turn on which the owner asks nothing else
inline void SeeVessel(Crossing& crossing, CrossView const& view)
{
    if (view.stop && !crossing.begunMs && !crossing.ended)
        TurnTo(crossing, view.who, view.stopIndex, view.direction);
    if (!view.looked)
        return;
    if (crossing.stop == TravelCrossing::NO_STOP || view.at != crossing.stop)
        crossing.standsMs = 0;
    else if (!crossing.standsMs || (view.moved && !Wrong(CrossMutant::CreepIgnored)))
        crossing.standsMs = std::max<std::uint32_t>(view.lookMs, 1);
}

// The ms the vessel still stood at the edge's stop at the last look, negative when it did not: a stop's window says it;
// a car without one stands once two looks TRANSPORT_SCAN_MS apart saw it there, and then for NO_DEADLINE
inline std::int64_t StoodMs(Crossing const& crossing, CrossView const& view, TravelCrossing::Stop const& stop)
{
    if (crossing.stop == TravelCrossing::NO_STOP || view.at != crossing.stop)
        return -1;
    if (Wrong(CrossMutant::PoseIsEnough))
        return NO_DEADLINE;
    if (stop.hasWindow && stop.periodMs)
        return WindowLeftMs(stop, view.progressMs);
    bool const twice = crossing.standsMs && view.lookMs - crossing.standsMs >= TRANSPORT_SCAN_MS;
    return twice || (crossing.standsMs && Wrong(CrossMutant::CarAtFirstLook)) ? NO_DEADLINE : -1;
}

// The row in use failed: cross_failed with its amount, and the next one is taken
inline void SpendCrossRow(Crossing& crossing, std::uint32_t entry, std::uint32_t amount,
                          std::vector<TransportNote>& notes)
{
    notes.push_back({TransportEvent::CrossFailed, entry, amount});
    if (!Wrong(CrossMutant::SpentRowAgain))
        ++crossing.row;
    crossing.walkYards = 0.0f;
    crossing.walkLaunch = 0;
}

inline TravelCrossing::Row const* CrossRow(Crossing const& crossing, TravelCrossing::Stop const& stop)
{
    std::span<TravelCrossing::Row const> const rows = stop.Rows(crossing.direction);
    return crossing.row < rows.size() ? &rows[crossing.row] : nullptr;
}

// One turn at a vessel's edge. A step that began is seen to its end first, on the edge it began at: across; or it
// ended without success (cancelled, or CROSS_MAX_MS passed), and a look taken since then says whether the row failed
// (the vessel stands: the row is spent) or the vessel left under it (cut off: the row stays). Then the edge the owner
// asks: to the row's point, and across once the vessel stands long enough for the row's move and CROSS_SLACK_MS
inline CrossAnswer StepCrossing(Crossing& crossing, CrossView const& view, std::vector<TransportNote>& notes)
{
    using TravelCrossing::Direction;
    using TravelLifecycle::Outcome;
    CrossAnswer answer;
    if (crossing.begunMs)
    {
        if (view.outcome == Outcome::Boarded || view.outcome == Outcome::Exited)
        {
            notes.push_back({TransportEvent::Crossed, crossing.entry, crossing.amount});
            crossing = {};
            answer.word = CrossWord::Across;
            return answer;
        }
        bool const failed = view.outcome == Outcome::Cancelled || view.outcome == Outcome::Lost;
        bool const longest = view.nowMs - crossing.begunMs >= CROSS_MAX_MS && !Wrong(CrossMutant::NoLongestStep);
        if (!failed && !longest)
        {
            SeeVessel(crossing, view);
            answer.word = CrossWord::UnderWay;
            return answer;
        }
        crossing.begunMs = 0;
        crossing.ended = true;
    }
    if (crossing.ended)
    {
        if (!view.looked && !Wrong(CrossMutant::OldLookJudges))
        {
            answer.word = CrossWord::Wait;
            return answer;
        }
        crossing.ended = false;
        if (view.at == crossing.stop || Wrong(CrossMutant::CutSpendsRow))
            SpendCrossRow(crossing, crossing.entry, crossing.amount, notes);
        else
        {
            notes.push_back({TransportEvent::CrossCut, crossing.entry, crossing.amount});
            if (Wrong(CrossMutant::CutForgetsRow))
                crossing.row = 0;
            SeeVessel(crossing, view);
            answer.word = CrossWord::CutOff;
            return answer;
        }
    }
    SeeVessel(crossing, view);
    if (!view.stop)
        return answer;
    TravelCrossing::Stop const& stop = *view.stop;
    std::int64_t const stoodMs = StoodMs(crossing, view, stop);
    std::uint32_t const ageMs = Wrong(CrossMutant::AgeIgnored) ? 0 : view.nowMs - view.lookMs;
    answer.stands = stoodMs >= 0;
    answer.row = CrossRow(crossing, stop);
    if (!answer.row)
    {
        answer.word = CrossWord::NoRow;
        return answer;
    }
    float startYards = 0.0f;
    if (view.direction == Direction::Board)
    {
        TravelRoute::Point const dock{stop.mapId, answer.row->dock.x, answer.row->dock.y, answer.row->dock.z};
        float const reach = Wrong(CrossMutant::DockReachWide) ? 2.0f * DOCK_REACH_YARDS : DOCK_REACH_YARDS;
        startYards = view.bot.mapId == dock.mapId ? TravelRoute::Distance(view.bot, dock) : reach + 1.0f;
        if (startYards > reach)
        {
            answer.word = CrossWord::Walk;
            return answer;
        }
    }
    else
    {
        startYards = OffsetYards(view.offset, answer.row->deck);
        if (startYards > DECK_REACH_YARDS)
        {
            std::uint32_t const period = std::max<std::uint32_t>(stop.periodMs, 1);
            std::int64_t const docksInMs =
                view.found ? DocksInMs(stop, view.progressMs % period + ageMs % period) : NO_DEADLINE;
            bool const early = docksInMs <= view.leadMs && !Wrong(CrossMutant::DeckOnlyAtStop);
            answer.word =
                answer.stands || early || Wrong(CrossMutant::DeckAtAnyTime) ? CrossWord::Deck : CrossWord::Wait;
            return answer;
        }
    }
    answer.move = TravelCrossing::MoveOf(*answer.row, view.direction, startYards);
    std::int64_t const needMs = static_cast<std::int64_t>(std::ceil(answer.move.seconds * 1000.0f)) +
                                (Wrong(CrossMutant::NoSlack) ? 0 : CROSS_SLACK_MS);
    answer.word = answer.stands && stoodMs - ageMs >= needMs ? CrossWord::Cross : CrossWord::Wait;
    return answer;
}

// The owner's glue launched the step by the row in use: `cross`, seen to its end from here
inline void CrossBegun(Crossing& crossing, TravelCrossing::Stop const& stop, std::uint32_t nowMs,
                       std::vector<TransportNote>& notes)
{
    TravelCrossing::Row const* const row = CrossRow(crossing, stop);
    if (!row)
        return;
    crossing.begunMs = std::max<std::uint32_t>(nowMs, 1);
    crossing.entry = stop.entry;
    crossing.amount = TravelCrossing::EventAmount(stop.stop, crossing.direction, row->seq);
    notes.push_back({TransportEvent::Cross, crossing.entry, crossing.amount});
}

// No way to the point of the row in use (the walk to its dock point given up, its deck path refused): the row is
// spent. Not while a step is under way or judged. False: nothing was spent
inline bool CrossRowRefused(Crossing& crossing, TravelCrossing::Stop const& stop, std::vector<TransportNote>& notes)
{
    TravelCrossing::Row const* const row = CrossRow(crossing, stop);
    if (crossing.begunMs || crossing.ended || !row)
        return false;
    SpendCrossRow(crossing, stop.entry, TravelCrossing::EventAmount(stop.stop, crossing.direction, row->seq), notes);
    return true;
}

// The walk to the dock point of the row in use was ordered from `yards` away
inline void CrossWalkBegun(Crossing& crossing, float yards, std::uint32_t launch)
{
    crossing.walkYards = std::max(yards, 0.01f);
    crossing.walkLaunch = launch;
}

// That walk ended `yards` short of the point. One that came at least DOCK_REACH_YARDS nearer is ordered again (true);
// one that did not spends the row
inline bool CrossWalkEnded(Crossing& crossing, TravelCrossing::Stop const& stop, float yards,
                           std::vector<TransportNote>& notes)
{
    if (crossing.walkYards <= 0.0f || crossing.walkYards - yards >= DOCK_REACH_YARDS ||
        Wrong(CrossMutant::WalkedAgainForEver))
    {
        crossing.walkYards = 0.0f;
        crossing.walkLaunch = 0;
        return true;
    }
    CrossRowRefused(crossing, stop, notes);
    return false;
}
}  // namespace TravelLegs

#endif
