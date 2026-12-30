/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TESTS_VESSELCROSSINGOWNERS_H
#define _PLAYERBOT_TESTS_VESSELCROSSINGOWNERS_H

// The three owners of a vessel's edge as they are once they ask StepCrossing (consolidation 5, CN29d1 and CN29d2): what
// StepTransport, StepOffFirst and FollowStep decide themselves, with none of their crossing fields (Trip: row,
// leaveSpent, backSpent, posedMs, crossMs, crossAmount, cancelled; OffFirst: stop, spent; FollowCrossing: all but the
// owed ride and aheadRefused). vessel-crossing-selftest.cpp runs each beside the rules in use

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "TravelLegRules.h"

namespace CrossingOwners
{
using TravelCrossing::Direction;
using TravelCrossing::NO_STOP;
using TravelLegs::Act;
using TravelLegs::Boarding;
using TravelLegs::CrossAnswer;
using TravelLegs::CrossFor;
using TravelLegs::Crossing;
using TravelLegs::CrossView;
using TravelLegs::CrossWord;
using TravelLegs::Decision;
using TravelLegs::FailReason;
using TravelLegs::NO_DEADLINE;
using TravelLegs::Observation;
using TravelLegs::OffStep;
using TravelLegs::TransportEvent;
using TravelLegs::TransportNote;
using TravelLegs::Trip;
using TravelLifecycle::Outcome;
using TravelRoute::Point;

constexpr std::int64_t LEAD_MS = TravelLegs::DECK_LEAD_MS;

inline bool MovedSince(TravelLegs::TransportSight const& last, TravelLegs::TransportSight const& sight)
{
    return !last.found || last.guid != sight.guid || last.at.mapId != sight.at.mapId ||
           !TravelLifecycle::SameDock(TravelLegs::PoseOf(last), TravelLegs::PoseOf(sight));
}

// What the trip and the get-off see: the trip keeps the last scan
inline CrossView ViewOf(Trip const& trip, Observation const& seen, bool moved)
{
    CrossView view;
    view.nowMs = seen.nowMs;
    view.lookMs = trip.sightMs;
    view.looked = seen.transport.scanned;
    view.moved = moved;
    view.found = trip.sight.found;
    view.progressMs = trip.sight.progressMs;
    view.bot = seen.bot;
    view.offset = seen.offset;
    return view;
}

struct TripOwner
{
    Trip trip;
    Crossing crossing;
    std::uint32_t from{NO_STOP};  // the leg's two stop records
    std::uint32_t to{NO_STOP};
    bool farSpent{false};  // no way off at the far stop: the ride goes back

    void SpendFar(Observation const& seen)
    {
        farSpent = true;
        trip.transportNotes.push_back({TransportEvent::NoExit, seen.leaveAt->entry, 0});
    }

    // The glue's: the dock point given up, or a deck path refused
    void Refused(Observation const& seen)
    {
        if (trip.boarding == Boarding::Ride)
        {
            if (!crossing.begunMs && !crossing.ended)
                trip.aheadRefused = true;
            return;
        }
        bool const off = trip.boarding == Boarding::Leave;
        TravelCrossing::Stop const* const stop = off ? seen.leaveAt : seen.boardAt;
        if (!stop || !CrossRowRefused(crossing, *stop, trip.transportNotes))
            return;
        if (off && crossing.row >= stop->leaveCount)
            SpendFar(seen);
        else if (!trip.passengerGuid)
        {
            trip.boarding = Boarding::Approach;
            trip.stateMs = seen.nowMs;
        }
    }

    void Begun(Observation const& seen)
    {
        CrossBegun(crossing, crossing.stop == to ? *seen.leaveAt : *seen.boardAt, seen.nowMs, trip.transportNotes);
    }

    Decision Step(Observation const& seen)
    {
        TravelRoute::Leg const& leg = trip.legs[trip.legIdx];
        std::uint32_t const nowMs = seen.nowMs;
        auto const enter = [this, nowMs](Boarding state)
        {
            trip.boarding = state;
            trip.stateMs = nowMs;
        };
        auto const note = [this, &leg](TransportEvent event, std::uint32_t amount)
        { trip.transportNotes.push_back({event, leg.object, amount}); };
        auto const seconds = [nowMs](std::uint32_t sinceMs) { return (nowMs - sinceMs) / 1000; };
        auto const end = [this, &leg, nowMs](Act act, FailReason reason)
        {
            crossing = {};
            NoteFight(trip, leg.object, nowMs);
            return Decision{act, act == Act::Done ? leg.to : Point{}, reason};
        };
        auto const fail = [&end](FailReason reason) { return end(Act::Fail, reason); };
        auto const dockOf = [](TravelCrossing::Stop const& stop, TravelCrossing::Row const& row)
        { return Point{stop.mapId, row.dock.x, row.dock.y, row.dock.z}; };

        if (!seen.membershipAvailable)
            return {Act::Wait, leg.to, FailReason::None};
        bool moved = false;
        if (seen.transport.scanned)
        {
            moved = MovedSince(trip.sight, seen.transport);
            if (seen.transport.periodMs)
                trip.periodMs = seen.transport.periodMs;
            trip.sight = seen.transport;
            trip.sightMs = std::max<std::uint32_t>(nowMs, 1);
        }
        CrossView view = ViewOf(trip, seen, moved);
        view.at = seen.boardAt && PosedAt(trip.sight, *seen.boardAt)   ? from
                  : seen.leaveAt && PosedAt(trip.sight, *seen.leaveAt) ? to
                                                                       : NO_STOP;
        auto const turn = [&view, &seen, this](bool board, bool far)
        {
            view.stop = far ? seen.leaveAt : seen.boardAt;
            view.stopIndex = far ? to : from;
            view.direction = board ? Direction::Board : Direction::Leave;
        };
        if (!trip.passengerGuid)
            turn(true, false);
        else
            turn(false, trip.boarding == Boarding::Back ? false : trip.boarding == Boarding::Leave || !farSpent);
        SeeVessel(crossing, view);

        bool const crossed = trip.boarding == Boarding::Board && seen.passengerOutcome == Outcome::Boarded;
        if (!trip.passengerGuid && seen.aboardGuid &&
            ((crossed && seen.aboard == leg.object) || (!seen.boardMotion && BoardedByIntent(trip, seen.aboardGuid))))
        {
            view.outcome = seen.passengerOutcome;
            if (crossed)
                StepCrossing(crossing, view, trip.transportNotes);  // across
            view.outcome.reset();
            crossing = {};
            note(TransportEvent::Boarded, seconds(trip.waitSinceMs));
            trip.passengerGuid = seen.aboardGuid;
            trip.boardedMs = nowMs;
            trip.placed = false;
            trip.aheadRefused = false;
            trip.boardCombatMs = CombatMs(trip, nowMs);
            enter(Boarding::Ride);
            turn(false, !farSpent);
        }
        if (seen.passengerOutcome != Outcome::Boarded)
            view.outcome = seen.passengerOutcome;
        if (trip.passengerGuid)
        {
            bool const back = trip.boarding == Boarding::Back;
            bool const leaving = trip.boarding == Boarding::Leave || back;
            if (seen.aboardGuid != trip.passengerGuid)
            {
                if (!seen.aboardGuid && leaving && seen.passengerOutcome == Outcome::Exited)
                {
                    StepCrossing(crossing, view, trip.transportNotes);  // across
                    note(back ? TransportEvent::Back : TransportEvent::Arrived, seconds(trip.boardedMs));
                    return back ? fail(FailReason::NoExit) : end(Act::Done, FailReason::None);
                }
                note(TransportEvent::Lost, seconds(trip.boardedMs));
                return fail(FailReason::TransportLost);
            }
            if (NextDeadlineMs(trip, nowMs, seen.legMs) < 0)
                return fail(FailReason::Timeout);
            if (seen.bot.mapId != leg.from.mapId && seen.bot.mapId != leg.to.mapId)
                return fail(FailReason::WrongMap);
            CrossAnswer answer = StepCrossing(crossing, view, trip.transportNotes);
            if (answer.word == CrossWord::UnderWay)
                return {Act::Disembark, leg.to, FailReason::None};
            if (crossing.ended)
                return {Act::Wait, leg.to, FailReason::None};
            view.outcome.reset();
            if (answer.word == CrossWord::CutOff)
                answer = StepCrossing(crossing, view, trip.transportNotes);
            bool const stoodThere = answer.stands;  // at the stop it leaves at, before it turns to another
            if (answer.word == CrossWord::NoRow && !back)
            {
                if (!farSpent)
                    SpendFar(seen);
                turn(false, false);
                answer = StepCrossing(crossing, view, trip.transportNotes);
            }
            if (answer.stands && answer.row)
            {
                Boarding const state = farSpent ? Boarding::Back : Boarding::Leave;
                if (trip.boarding != state)
                {
                    if (state == Boarding::Leave)
                        note(TransportEvent::Leave, seconds(trip.boardedMs));
                    enter(state);
                }
                return {answer.word == CrossWord::Deck    ? Act::Deck
                        : answer.word == CrossWord::Cross ? Act::Disembark
                                                          : Act::Wait,
                        dockOf(*view.stop, *answer.row), FailReason::None};
            }
            if (leaving)
            {
                if (!stoodThere)
                    note(TransportEvent::StuckAboard, seconds(trip.stateMs));
                enter(Boarding::Ride);
            }
            std::int64_t const docksInMs = answer.row ? DocksInMs(trip, *view.stop, nowMs) : NO_DEADLINE;
            if (!trip.placed && docksInMs <= LEAD_MS)
                NotePlace(trip, false);
            if (trip.placed && !trip.aheadRefused && answer.row)
            {
                view.leadMs = LEAD_MS;
                answer = StepCrossing(crossing, view, trip.transportNotes);
                if (answer.word == CrossWord::Deck)
                    return {Act::Deck, dockOf(*view.stop, *answer.row), FailReason::None};
            }
            return {trip.placed ? Act::Wait : Act::Stand, leg.to, FailReason::None};
        }

        if (NextDeadlineMs(trip, nowMs, seen.legMs) < 0)
            return fail(FailReason::Timeout);
        if (seen.aboardGuid)
            return {Act::Wait, leg.to, FailReason::None};
        std::uint8_t const row = crossing.row;
        CrossAnswer answer = StepCrossing(crossing, view, trip.transportNotes);
        bool const cut = answer.word == CrossWord::CutOff;
        view.outcome.reset();
        if (cut)
            answer = StepCrossing(crossing, view, trip.transportNotes);
        if (crossing.row != row)
            enter(Boarding::Approach);
        if (answer.word == CrossWord::NoRow && seen.boardAt->boardCount)
            return fail(FailReason::CrossingFailed);
        TravelCrossing::Row const* const use = seen.boardAt ? CrossRow(crossing, *seen.boardAt) : nullptr;
        if (!use || !seen.leaveAt || !seen.leaveAt->leaveCount || (trip.sight.found && !trip.sight.mesh))
        {
            std::uint32_t const amount =
                seen.boardAt ? TravelCrossing::EventAmount(seen.boardAt->stop, Direction::Board, use ? use->seq : 0)
                             : 0;
            note(TransportEvent::NoCrossing, amount);
            return fail(FailReason::NoCrossing);
        }
        if (seen.bot.mapId != leg.from.mapId)
            return fail(FailReason::WrongMap);
        Point const dock = dockOf(*seen.boardAt, *use);
        if (answer.word == CrossWord::UnderWay)
            return {Act::Board, dock, FailReason::None};
        if (crossing.ended)
            return {Act::Wait, dock, FailReason::None};
        if (cut)
        {
            trip.departed = true;
            trip.departedMs = nowMs;
        }
        bool const atDock = answer.word != CrossWord::Walk;
        bool const ready = answer.word == CrossWord::Cross;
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
        if (trip.boarding == Boarding::Wait)
        {
            if (!atDock)
            {
                enter(Boarding::Approach);
                return {Act::Walk, dock, FailReason::None};
            }
            if (!ready)
            {
                if (trip.carHeld)
                {
                    trip.carHeld = false;
                    trip.carLetGo = true;
                }
                return {Act::Wait, dock, FailReason::None};
            }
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
        // Boarding::Board: the bot stands still for the grace after a departure, off the dock point too
        if (answer.stands)
        {
            trip.departed = false;
            return {ready ? Act::Board : Act::Wait, dock, FailReason::None};
        }
        if (!trip.departed)
        {
            trip.departed = true;
            trip.departedMs = nowMs;
        }
        if (nowMs - trip.departedMs < TravelLegs::MISS_GRACE_MS)
            return {Act::Wait, dock, FailReason::None};
        trip.misses = static_cast<std::uint8_t>(std::min(trip.misses + 1, 255));
        note(TransportEvent::Missed, trip.misses);
        enter(Boarding::Wait);
        return {Act::Wait, dock, FailReason::None};
    }
};

struct GetOffOwner
{
    Trip trip;
    Crossing crossing;

    void Refused(Observation const& seen)
    {
        TravelLegs::OffFirst& off = trip.offFirst;
        if (seen.leaveAt && CrossRowRefused(crossing, *seen.leaveAt, trip.transportNotes) &&
            ++off.refused >= seen.leaveAt->leaveCount)
            ++off.boxed;
    }

    void Begun(Observation const& seen) { CrossBegun(crossing, *seen.leaveAt, seen.nowMs, trip.transportNotes); }

    // stopIndex: the record of seen.leaveAt
    OffStep Step(Observation const& seen, std::uint32_t stopIndex)
    {
        TravelLegs::OffFirst& off = trip.offFirst;
        bool moved = false;
        if (seen.transport.scanned)
        {
            moved = MovedSince(trip.sight, seen.transport);
            trip.sight = seen.transport;
            trip.sightMs = std::max<std::uint32_t>(seen.nowMs, 1);
        }
        CrossView view = ViewOf(trip, seen, moved);
        view.who = CrossFor::GetOff;
        view.stop = seen.leaveAt;
        view.stopIndex = stopIndex;
        view.direction = Direction::Leave;
        view.at = seen.leaveAt && PosedAt(trip.sight, *seen.leaveAt) ? stopIndex : NO_STOP;
        std::uint32_t const stopBefore = crossing.stop;
        SeeVessel(crossing, view);
        if (crossing.stop != stopBefore)
            off.refused = 0;
        if (!seen.membershipAvailable)
            return OffStep::Wait;
        auto const close = [this, &off]
        {
            off.sinceMs = 0;
            crossing = {};
        };
        view.outcome = seen.passengerOutcome;
        if (seen.aboardGuid != off.guid)
        {
            bool const exited = !seen.aboardGuid && seen.passengerOutcome == Outcome::Exited;
            if (exited)
                StepCrossing(crossing, view, trip.transportNotes);  // across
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
        CrossAnswer const answer = StepCrossing(crossing, view, trip.transportNotes);
        switch (answer.word)
        {
            case CrossWord::UnderWay:
                return OffStep::Disembark;
            case CrossWord::Deck:
                return OffStep::Deck;
            case CrossWord::Cross:
                off.crossed = true;
                return OffStep::Disembark;
            default:
                return OffStep::Wait;
        }
    }
};

struct FollowOwner
{
    using View = TravelLegs::FollowView;
    using Answer = TravelLegs::FollowDecision;
    using Word = TravelLegs::FollowAct;

    Crossing crossing;
    TravelLegs::FollowCrossing::OwedRide owed;
    bool aheadRefused{false};

    void Forget()
    {
        crossing = {};
        aheadRefused = false;
    }

    // The master's boarding stop is asked while no vessel stands there (posed): no look saw one
    static CrossView Seen(View const& view)
    {
        CrossView seen;
        seen.nowMs = view.nowMs;
        seen.lookMs = view.nowMs;
        seen.looked = true;
        seen.who = CrossFor::Follower;
        seen.at = view.stop && !(view.posed && !view.vessel) ? view.stopIndex : NO_STOP;
        seen.found = true;
        seen.progressMs = view.progressMs;
        seen.bot = view.bot;
        seen.offset = view.offset;
        seen.leadMs = NO_DEADLINE;
        return seen;
    }

    static Answer Say(CrossAnswer const& answer)
    {
        Answer decision;
        decision.row = answer.row;
        decision.move = answer.move;
        decision.act = answer.word == CrossWord::Walk    ? Word::Walk
                       : answer.word == CrossWord::Deck  ? Word::Deck
                       : answer.word == CrossWord::Cross ? Word::Cross
                                                         : Word::Wait;
        return decision;
    }

    std::uint32_t OwedFrom(View const& view) const
    {
        if (owed.vessel || view.stop || view.aboard || !view.masterAboard || !view.vessel)
            return NO_STOP;
        return crossing.stop != NO_STOP && crossing.direction == Direction::Board ? crossing.stop : view.masterFrom;
    }

    // nullopt: the stop's rows as ever
    std::optional<Answer> Owing(View const& view, CrossView seen, std::vector<TransportNote>& notes)
    {
        Answer decision;
        if (view.masterAboard && view.aboard)
        {
            owed = {};
            return std::nullopt;
        }
        if (!view.aboard && (view.masterBack || (view.owedStop && view.bot.mapId != view.owedStop->mapId)))
        {
            owed = {};
            Forget();
            return decision;
        }
        if (owed.to == NO_STOP && view.masterOffAt != NO_STOP)
            owed.to = view.masterOffAt;
        if (view.nowMs - owed.sinceMs >= owed.boundMs)
        {
            notes.push_back({TransportEvent::FollowTimeout, owed.entry, (view.nowMs - owed.sinceMs) / 1000});
            owed = {};
            Forget();
            return decision;
        }
        decision.act = Word::Wait;
        if (view.aboard)
        {
            if (view.stop && view.direction == Direction::Leave && view.stopIndex != owed.from &&
                (owed.to == NO_STOP || view.stopIndex == owed.to))
                return std::nullopt;
            Forget();
            return decision;
        }
        if (view.stop && view.stopIndex == owed.from && view.direction == Direction::Board)
            return std::nullopt;
        if (!view.owedStop)
            return decision;
        seen.stop = view.owedStop;
        seen.stopIndex = owed.from;
        seen.direction = Direction::Board;
        CrossAnswer const answer = StepCrossing(crossing, seen, notes);
        if (answer.word != CrossWord::NoRow)
            return Say(answer);
        owed = {};
        decision.act = Word::None;
        return decision;
    }

    // ahead: the index of view.ahead
    Answer Step(View const& view, std::uint32_t ahead, std::vector<TransportNote>& notes)
    {
        Answer decision;
        CrossView seen = Seen(view);
        if (crossing.begunMs)
        {
            seen.outcome = view.outcome;
            CrossWord const word = StepCrossing(crossing, seen, notes).word;
            seen.outcome.reset();
            if (word == CrossWord::UnderWay)
            {
                decision.act = Word::UnderWay;
                return decision;
            }
            if (word == CrossWord::Across)
            {
                Forget();
                if (owed.vessel && view.outcome == Outcome::Boarded)
                {
                    owed.aboard = true;
                    owed.sinceMs = std::max<std::uint32_t>(view.nowMs, 1);
                    decision.act = Word::Wait;
                }
                else
                    owed = {};
                return decision;
            }
        }
        if (owed.vessel)
        {
            if (std::optional<Answer> const owing = Owing(view, seen, notes))
                return *owing;
        }
        else if (std::uint32_t const from = OwedFrom(view); from != NO_STOP)
        {
            std::uint32_t const periodMs = view.periodMs ? view.periodMs : TravelLegs::MIN_PERIOD_MS;
            Forget();
            TurnTo(crossing, CrossFor::Follower, from, Direction::Board);
            owed = {view.vessel,
                    view.entry,
                    from,
                    view.masterTo,
                    std::max<std::uint32_t>(view.nowMs, 1),
                    TravelLegs::LEG_SLACK_MS + TravelLegs::WAIT_PERIODS * periodMs,
                    false};
            decision.act = Word::Wait;
            return decision;
        }
        if (view.hold)
        {
            decision.act = Word::Wait;
            return decision;
        }
        if (!view.stop)
        {
            aheadRefused = aheadRefused && view.ahead;
            crossing = {};
            if (!view.ahead || aheadRefused || !view.ahead->leaveCount ||
                TravelLegs::DocksInMs(*view.ahead, view.progressMs) > LEAD_MS)
                return decision;
            seen.stop = view.ahead;
            seen.stopIndex = ahead;
            seen.direction = Direction::Leave;
            return Say(StepCrossing(crossing, seen, notes));
        }
        aheadRefused = false;
        seen.stop = view.stop;
        seen.stopIndex = view.stopIndex;
        seen.direction = view.direction;
        CrossAnswer const answer = StepCrossing(crossing, seen, notes);
        if (answer.word == CrossWord::NoRow)
        {
            if (owed.vessel && !owed.aboard)
                owed = {};
            else if (owed.vessel)
                decision.act = Word::Wait;
            return decision;
        }
        decision = Say(answer);
        if (view.posed && decision.act == Word::Cross)
            decision.act = Word::Wait;
        return decision;
    }
};
}  // namespace CrossingOwners

#endif
