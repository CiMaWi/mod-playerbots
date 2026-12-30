/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The crossing in hand (TravelLegs::StepCrossing, src/Ai/World/Rpg/VesselRules.h): its answers one by one. Then the
// wrong rules (CrossMutant), one at a time: the answers find each. Its owners (StepTransport, StepOffFirst, FollowStep)
// are driven by travel-legs-selftest.cpp

#define CROSSING_MUTANTS

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

#include "TravelLegRules.h"

namespace
{
using namespace TravelLegs;
using TravelCrossing::Direction;
using TravelCrossing::NO_STOP;
using TravelCrossing::Row;
using TravelCrossing::Stop;
using TravelLifecycle::Outcome;

int passed = 0;
int failed = 0;

bool quiet = false;

void Check(bool condition, std::string const& name)
{
    ++(condition ? passed : failed);
    if (!condition && !quiet)
        std::printf("FAIL: %s\n", name.c_str());
}

// A stop of a vessel that stands 20 s of its period of 100 s, over the period's end; two rows each way
Stop MakeStop()
{
    Stop stop;
    stop.entry = 5000;
    stop.stop = 1;
    stop.x = 1000.0f;
    stop.hasWindow = true;
    stop.periodMs = 100000;
    stop.arriveMs = 90000;
    stop.departMs = 10000;
    stop.boardCount = stop.leaveCount = 2;
    for (std::uint8_t r = 0; r < 2; ++r)
    {
        auto const make = [&](float side)
        {
            Row row;
            row.seq = r;
            row.kind = TravelCrossing::Kind::Walk;
            row.gap = 2.0f;
            row.rise = 0.5f;
            row.deck = {-10.0f, side + 4.0f * r, 1.0f};
            row.dock = {stop.x - 12.0f, side + 4.0f * r, 0.5f};
            return row;
        };
        stop.board[r] = make(3.0f);
        stop.leave[r] = make(-12.0f);
    }
    return stop;
}

// The answers one by one
void Direct()
{
    Stop stop = MakeStop();
    std::vector<TransportNote> notes;
    Crossing crossing;
    CrossView view;
    view.stop = &stop;
    view.stopIndex = 4;
    view.nowMs = view.lookMs = 1000;
    view.looked = view.found = true;
    view.at = 4;
    view.progressMs = 95000;
    auto const dockAt = [&stop](std::uint8_t row, float off)
    { return Point{stop.mapId, stop.board[row].dock.x - off, stop.board[row].dock.y, stop.board[row].dock.z}; };
    auto const step = [&] { return StepCrossing(crossing, view, notes); };
    view.bot = dockAt(0, 5.0f);
    Check(step().word == CrossWord::Walk, "off the dock point: walk");
    view.bot = dockAt(0, 1.5f);
    Check(step().word == CrossWord::Walk, "1.5 yards off it: still walk");
    view.bot = dockAt(0, 0.0f);
    CrossAnswer answer = step();
    Check(answer.word == CrossWord::Cross && answer.stands && answer.row == &stop.board[0],
          "on it, in the window: cross");
    // The move and the slack end with the window, and 1 ms after it
    std::uint32_t const needMs = static_cast<std::uint32_t>(std::ceil(answer.move.seconds * 1000.0f)) + CROSS_SLACK_MS;
    view.progressMs = stop.departMs - needMs;
    Check(step().word == CrossWord::Cross, "just time for the move and its slack: cross");
    ++view.progressMs;
    Check(step().word == CrossWord::Wait, "a millisecond of the slack missing: wait");
    view.progressMs = 95000;
    view.nowMs = 15900;
    Check(step().word == CrossWord::Wait, "a look 14.9 s old with 15 s left then: too late");
    view.nowMs = 1000;
    view.at = NO_STOP;
    Check(step().word == CrossWord::Wait && !step().stands, "the vessel elsewhere: wait");
    view.at = 4;
    CrossBegun(crossing, stop, 1000, notes);
    Check(notes.back().event == TransportEvent::Cross && step().word == CrossWord::UnderWay, "begun: under way");
    view.stop = nullptr;
    view.nowMs = view.lookMs = 1300;
    Check(step().word == CrossWord::UnderWay, "a step is seen to its end when its owner asks no edge");
    view.stop = &stop;
    view.stopIndex = 5;
    Check(step().word == CrossWord::UnderWay && crossing.stop == 4, "nor does another edge take it over");
    view.stopIndex = 4;
    view.outcome = Outcome::Cancelled;
    view.looked = false;
    Check(step().word == CrossWord::Wait && crossing.ended, "failed: an older look does not judge it");
    view.outcome.reset();
    view.looked = true;
    answer = step();
    Check(notes.back().event == TransportEvent::CrossFailed && crossing.row == 1 && answer.word == CrossWord::Walk &&
              answer.row == &stop.board[1],
          "the vessel stands: the row is spent, to the next one");
    view.bot = dockAt(1, 0.0f);
    CrossBegun(crossing, stop, 2000, notes);
    view.nowMs = view.lookMs = 7000;
    view.at = NO_STOP;
    Check(step().word == CrossWord::CutOff && notes.back().event == TransportEvent::CrossCut && crossing.row == 1,
          "no outcome after 5 s and the vessel gone: cut off, the row stays");
    CrossWalkBegun(crossing, 10.0f, 3);
    Check(CrossWalkEnded(crossing, stop, 8.0f, notes) && !crossing.walkLaunch, "a walk that came nearer: again");
    CrossWalkBegun(crossing, 8.0f, 4);
    Check(!CrossWalkEnded(crossing, stop, 7.5f, notes) && step().word == CrossWord::NoRow, "no nearer: no row left");
    Check(!CrossRowRefused(crossing, stop, notes), "nothing more to spend");
    view.direction = Direction::Leave;
    view.offset = {0.0f, 0.0f, 1.0f};
    view.progressMs = 84000;
    Check(step().word == CrossWord::Wait && crossing.row == 0, "aboard, 6 s before the docking: wait; every row anew");
    view.leadMs = TravelLegs::DECK_LEAD_MS;
    Check(step().word == CrossWord::Wait, "also with the lead of 5 s");
    view.progressMs = 85500;
    Check(step().word == CrossWord::Deck && !step().stands, "4.5 s before: to the deck point");
    view.at = 4;
    view.progressMs = 95000;
    view.offset = {stop.leave[0].deck.x, stop.leave[0].deck.y, stop.leave[0].deck.z};
    CrossBegun(crossing, stop, 7000, notes);
    view.outcome = Outcome::Exited;
    Check(step().word == CrossWord::Across && notes.back().event == TransportEvent::Crossed && crossing.stop == NO_STOP,
          "ashore: across, nothing in hand");
    view.outcome.reset();

    // A car without a window
    stop.hasWindow = false;
    stop.periodMs = 0;
    view.nowMs = view.lookMs = 10000;
    Check(step().word == CrossWord::Wait, "a car seen once: wait");
    view.nowMs = view.lookMs = 10249;
    Check(step().word == CrossWord::Wait, "again within a scan's time: wait");
    view.nowMs = view.lookMs = 10250;
    Check(step().word == CrossWord::Cross, "after it: cross");
    view.moved = true;
    view.nowMs = view.lookMs = 10600;
    Check(step().word == CrossWord::Wait, "it moved: anew");
    crossing = {};
    view.stop = nullptr;
    Check(step().word == CrossWord::None, "no edge, no step: nothing");
}

// The checks of Direct() that fail under the wrong rule set now
int WrongAnswers()
{
    int const passedBefore = passed;
    int const failedBefore = failed;
    quiet = true;
    Direct();
    quiet = false;
    int const wrong = failed - failedBefore;
    passed = passedBefore;
    failed = failedBefore;
    return wrong;
}

constexpr char const* MUTANTS[] = {"no slack for the step",
                                   "the stop's pose is enough",
                                   "a car stands at the first look",
                                   "a creeping car stands",
                                   "the look's age ignored",
                                   "an older look judges a failed step",
                                   "a cut spends the row",
                                   "a cut gives every row back",
                                   "a step may last for ever",
                                   "a spent row is taken again",
                                   "spent rows follow to the next stop",
                                   "to the deck point at any time",
                                   "to the deck point only at the stop",
                                   "the dock point reached from 2 yards",
                                   "a walk that ends no nearer is walked again"};
static_assert(std::size(MUTANTS) + 1 == static_cast<std::size_t>(CrossMutant::Count), "a name for each wrong rule");
}  // namespace

int main()
{
    Direct();
    int missed = 0;
    for (std::size_t m = 0; m < std::size(MUTANTS); ++m)
    {
        crossMutant = static_cast<CrossMutant>(m + 1);
        int const answers = WrongAnswers();
        std::printf("mutant \"%s\": %d answers\n", MUTANTS[m], answers);
        missed += !answers;
    }
    crossMutant = CrossMutant::None;
    std::printf("mutants missed: %d\n", missed);
    Check(missed == 0, "every wrong rule is found");
    std::printf("vessel-crossing: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
