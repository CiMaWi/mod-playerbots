/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_TESTS_VESSELCROSSINGOWNERS_H
#define _PLAYERBOT_TESTS_VESSELCROSSINGOWNERS_H

// The follower at a vessel's edge as it is once it asks StepCrossing (consolidation 5, CN29d2): what FollowStep decides
// itself, with none of its crossing fields (FollowCrossing: all but the owed ride and aheadRefused).
// vessel-crossing-selftest.cpp runs it beside the rules in use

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
using TravelLegs::CrossAnswer;
using TravelLegs::CrossFor;
using TravelLegs::Crossing;
using TravelLegs::CrossView;
using TravelLegs::CrossWord;
using TravelLegs::NO_DEADLINE;
using TravelLegs::TransportEvent;
using TravelLegs::TransportNote;
using TravelLifecycle::Outcome;
using TravelRoute::Point;

constexpr std::int64_t LEAD_MS = TravelLegs::DECK_LEAD_MS;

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
