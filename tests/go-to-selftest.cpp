/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of GoTo's rules (WT64b; PLAN 3.20 (1)-(5), INTERFACE 1): the five steps in their order, an end read
// once, a holder's end ends its trip, a place on another map or beyond a local piece asks for a trip, a near place
// whose path is not carried asks for a trip and orders no move, the path query only on a change, the judge with its
// reach, and the cause table over every word of a trip's abort sources and of the local Stuck words. WT64g: an
// approach (a point not carried takes the path's end within the reach, else no_path, never a trip), a roam sample
// that is not carried is dropped, and the follower's leg order (Carried). WT64i: an approach's stand point is
// picked again when the reach changes (the errand's sight step), and a quiet order's failure writes no Stuck row and
// refuses no place. Pathing PA5: an approach (not a local piece, not on an instance map) asks the wide search, orders
// the furthest point of its path within the lookahead (past a point by the bot), and takes that order only when the
// point move's own path carries it. Each mutant (one rule broken on purpose) must fail the suite.
// Build (Git Bash, module root): clang-cl /std:c++20 /EHsc /W4 /WX /I src/Ai/World/Rpg /I src/Bot /I src/Ai/Item /I
// src/Mgr/Travel
//   tests/go-to-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "FailedAttemptRules.h"
#include "GoToRules.h"
#include "PathStretches.h"
#include "PursuitRules.h"
#include "QuestUseExecRules.h"
#include "StandRules.h"
#include "StatusEndRules.h"
#include "TravelLegRules.h"
#include "WorldTravelRules.h"

namespace
{
using GoTo::Answer;
using GoTo::Decision;
using GoTo::Facts;
using GoTo::Step;
using StatusEnd::Outcome;

constexpr std::uint32_t HOLDER = StatusEnd::STATUS_DO_QUEST;
constexpr std::uint32_t OTHER = StatusEnd::STATUS_GO_GRIND;
constexpr GoTo::Place PLACE{0, 100.0f, 200.0f, 30.0f};
constexpr GoTo::Place SECOND{0, 300.0f, 200.0f, 30.0f};
constexpr float REACH = 5.0f;

static_assert(GoTo::OutcomeOf("abort:no_route") == Outcome::Abandoned, "the table is constexpr");
static_assert(static_cast<int>(Step::There) < static_cast<int>(Step::Refused) &&
                  static_cast<int>(Step::Refused) < static_cast<int>(Step::EndRead) &&
                  static_cast<int>(Step::EndRead) < static_cast<int>(Step::Local) &&
                  static_cast<int>(Step::Local) < static_cast<int>(Step::Trip),
              "the five steps in their order");

struct StubTrip
{
    int id{0};
};

// One bot: its held trip, its GoTo memory, the judge's answer and the calls each rule made
struct Bot
{
    StatusEnd::TripHold<StubTrip> hold;
    GoTo::State state;
    bool carried{true};
    int judgeCalls{0};
    int takeCalls{0};
    bool lastRead{false};  // the mutant "the holder's end is left to read"
};

using DecideFn = Decision (*)(Facts const&, Bot&);
using CarriedFn = bool (*)(std::uint32_t, float, float, float);
using RoamFn = bool (*)(std::uint32_t, float, float, float);

constexpr std::uint32_t NORMAL = TravelWalk::PATH_NORMAL;
constexpr std::uint32_t INCOMPLETE = TravelWalk::PATH_INCOMPLETE;
constexpr std::uint32_t FAR_END = TravelWalk::PATH_FARFROMPOLY_END;

Decision Real(Facts const& facts, Bot& bot)
{
    return GoTo::Decide(
        facts, bot.state,
        [&]
        {
            ++bot.takeCalls;
            return bot.hold.TakeEnd(HOLDER);
        },
        [&]
        {
            ++bot.judgeCalls;
            return bot.carried;
        });
}

struct Counts
{
    int checks{0};
    int failures{0};
    bool loud{true};

    void Check(bool pass, char const* what)
    {
        ++checks;
        if (pass)
            return;
        ++failures;
        if (loud)
            std::printf("FAIL: %s\n", what);
    }
};

Facts Near(float yards, GoTo::Place place = PLACE)
{
    Facts facts;
    facts.place = place;
    facts.sameMap = true;
    facts.yards = yards;
    facts.reach = REACH;
    return facts;
}

Facts OtherMap(float yards)
{
    Facts facts = Near(yards);
    facts.sameMap = false;
    facts.place.map = 1;
    return facts;
}

// A trip to PLACE asked and finished by itself with this end, unread; left: the yards to PLACE it left the bot at
void FinishedTrip(Bot& bot, Outcome outcome, char const* word, std::uint32_t holder = HOLDER, float left = 9.0f)
{
    bot.state.tripAsked = true;
    bot.state.tripPlace = PLACE;
    bot.hold.Begin(holder, StubTrip{1});
    bot.hold.Finish(outcome, word, left);
}

bool Word(Decision const& decision, char const* word)
{
    return decision.word && std::string_view(decision.word) == word;
}

bool NoMove(Decision const& decision) { return !decision.orderLocal && !decision.askTrip; }

// An approach (WT64g): an object's stand point judged at any distance, no trip. The judge asks the path to the
// stand point and measures its end against the object (the place), so the carried path's end within the reach is
// ordered and one beyond it is no_path
void Approaches(DecideFn decide, CarriedFn carried, Counts& c)
{
    auto const approach = [](float yards)
    {
        Facts facts = Near(yards);
        facts.tripAllowed = false;
        facts.localRange = GoTo::APPROACH_RANGE_YARDS;
        return facts;
    };
    {
        Bot bot;
        bot.carried = carried(NORMAL, 0.5f, REACH, 0.0f);
        Decision const d = decide(approach(30.0f), bot);
        c.Check(d.step == Step::Local && d.answer == Answer::Going && d.orderLocal && !d.askTrip,
                "approach: a carried stand point is ordered");
    }
    {
        Bot bot;
        bot.carried = carried(INCOMPLETE, REACH - 1.0f, REACH, 0.0f);
        Decision const d = decide(approach(30.0f), bot);
        c.Check(d.step == Step::Local && d.orderLocal && !d.askTrip,
                "approach: a stand point not carried takes the path's end within the reach of the object");
    }
    {
        Bot bot;
        bot.carried = carried(INCOMPLETE, REACH + 1.0f, REACH, 0.0f);
        Decision const d = decide(approach(30.0f), bot);
        c.Check(d.answer == Answer::Failed && Word(d, "no_path") && d.outcome == Outcome::Abandoned && NoMove(d) &&
                    !bot.state.tripAsked,
                "approach: a path's end beyond the reach fails no_path, no trip, no move");
    }
    {
        Bot bot;
        bot.carried = carried(NORMAL | FAR_END, 1.0f, REACH, 0.0f);
        Decision const d = decide(approach(30.0f), bot);
        c.Check(d.answer == Answer::Failed && Word(d, "no_path") && NoMove(d),
                "approach: an end far from a polygon is not carried, within the reach too");
    }
    {
        Bot bot;
        bot.carried = carried(NORMAL, 0.5f, REACH, 0.0f);
        Decision const d = decide(approach(GoTo::LOCAL_RANGE_YARDS + 200.0f), bot);
        c.Check(d.step == Step::Local && d.pathAsked && d.orderLocal && !d.askTrip,
                "approach: beyond the local range one judged order still, not a trip");
        Decision const again = decide(approach(GoTo::LOCAL_RANGE_YARDS + 199.0f), bot);
        c.Check(!again.pathAsked && !again.orderLocal && again.answer == Answer::Going && bot.judgeCalls == 1,
                "approach: judged once per stand point and move");
    }
    {
        Bot bot;
        bot.carried = carried(NORMAL, 0.5f, REACH, 0.0f);
        Facts noStart = approach(7.0f);
        noStart.routeRefused = "no_start";
        Decision const d = decide(noStart, bot);
        c.Check(d.step == Step::Local && d.answer == Answer::Going && d.orderLocal,
                "approach: where no route starts (no_start, PA160) the stand point is still ordered");
    }
    {
        Bot bot;
        Facts refused = approach(30.0f);
        refused.refused = "no_path";
        Decision const d = decide(refused, bot);
        c.Check(d.step == Step::Refused && d.answer == Answer::Failed && NoMove(d) && bot.judgeCalls == 0,
                "approach: a refused object fails at once, no path query");
    }
}

// A roam sample (WT64g): carried and ending at the sample, else dropped and the next drawn (ROAM_SAMPLES as before)
// Pathing PA188: an approach with no way to its target waits for the status's own trip that leads there, and fails
// once that trip has ended elsewhere (the rows of the two lab13 QuestFails: a trip through a portal, the object 57 yd
// across from its end)
void Awaits(Counts& c)
{
    float const far = GoTo::ARRIVED_YARDS + 80.0f;
    c.Check(GoTo::AwaitsTrip(true, true, far, 57.0f), "await: the status's trip under way to the target: going");
    c.Check(!GoTo::AwaitsTrip(false, true, far, 57.0f), "await: the trip ended short, none held: failed");
    c.Check(!GoTo::AwaitsTrip(true, true, GoTo::ARRIVED_YARDS, 57.0f), "await: the trip at its end: failed");
    c.Check(!GoTo::AwaitsTrip(true, true, far, GoTo::LOCAL_RANGE_YARDS + 1.0f), "await: a trip elsewhere: failed");
    c.Check(!GoTo::AwaitsTrip(true, false, far, 57.0f), "await: a trip to another map: failed");
}

// Pathing PA199c: (a) an approach's stand search with no end leaves a place entry, (b) the record refuses that object
// before a search and no neighbour beyond its reach, (c) the judge takes the region search's bound, (d) a status's trip
// ends at a giver only where the bot is by it
void Refusals(Counts& c)
{
    using FailedAttempts::SightPoint;
    FailedAttempts::Record record;
    SightPoint const object{0, -5842.8f, -2634.6f, 323.1f};
    SightPoint const bot{0, -5850.2f, -2657.4f, 312.5f};
    FailedAttempts::Failure failure;
    failure.leg = FailedAttempts::Leg::LocalPiece;
    failure.goal = object;
    failure.spot = bot;
    c.Check(FailedAttempts::Refusal(record, object, bot, 1000).empty(), "refusal: nothing noted, nothing refused");
    FailedAttempts::NoteFailure(record, "no_path", failure, 1000, 600000);
    c.Check(FailedAttempts::Refusal(record, object, bot, 2000) == "no_path", "refusal: the object with no end");
    SightPoint const near{0, object.X + 5.0f, object.Y, object.Z};
    SightPoint const far{0, object.X + 20.0f, object.Y, object.Z};
    c.Check(FailedAttempts::Refusal(record, near, bot, 2000) == "no_path", "refusal: a neighbour within the reach");
    c.Check(FailedAttempts::Refusal(record, far, bot, 2000).empty(), "refusal: another object is offered");
    c.Check(FailedAttempts::Refusal(record, object, bot, 602000).empty(), "refusal: an expired entry refuses none");
    float const line = 120.0f;
    float const search = GoTo::ApproachBound(line);
    c.Check(GoTo::JudgeBound(search, line, 40.0f) == search, "bound: the judge takes the region search's bound");
    c.Check(GoTo::JudgeBound(search, 3.0f * line, 40.0f) == GoTo::ApproachBound(3.0f * line),
            "bound: a bot farther off than at the search takes its place's bound");
    c.Check(GoTo::JudgeBound(search, 20.0f, 15.0f) == search, "bound: a nearer bot keeps the search's");
    c.Check(GoTo::JudgeBound(0.0f, 300.0f, 40.0f) == GoTo::ApproachBound(40.0f), "bound: without one, the line judged");
    c.Check(GoTo::ArrivedAtGiver(true, GoTo::ARRIVED_YARDS), "giver: the bot by it, the trip arrived");
    c.Check(!GoTo::ArrivedAtGiver(true, 76.0f), "giver: seen from another floor, the trip goes on");
    c.Check(!GoTo::ArrivedAtGiver(false, 2.0f), "giver: the trip leads elsewhere");
    // PD.3: in sight and height reach, but the way there is far round (ApproachBound): the trip does not end here
    float const floorAway = 6.0f;
    bool const farRound = 500.0f > GoTo::ApproachBound(floorAway);
    StatusEnd::GiverWalk const walk = farRound ? StatusEnd::GiverWalk::ByTrip : StatusEnd::GiverWalk::Feet;
    c.Check(farRound && StatusEnd::TripGoalGiver(true, GoTo::ArrivedAtGiver(true, floorAway), walk) ==
                            StatusEnd::GoalGiver::Step,
            "giver: a floor away with a long way round, the trip goes on");
}

// Pathing PA199e: a listed unreached spawn at its spawn point is refused before the search (unreachable_poi, its rows
// and place entry), one moved off its point is searched, an unlisted one is searched; a live record entry answers
// first and writes no list row, so the place entry of the first refusal keeps a second approach from the list's rows
void Listed(Counts& c)
{
    using FailedAttempts::SightPoint;
    float const atPoint = 0.0f;
    float const edge = GoTo::LISTED_SPAWN_YARDS;
    float const off = GoTo::LISTED_SPAWN_YARDS + 1.0f;
    GoTo::BeforeSearch const object = GoTo::RefusedBeforeSearch({}, "water", atPoint);
    c.Check(object.listed && object.word && std::string_view(object.word) == "unreachable_poi" &&
                GoTo::OutcomeOf(object.word) == Outcome::Abandoned,
            "listed: an object at its point is refused before the search, unreachable_poi, abandoned");
    GoTo::BeforeSearch const atEdge = GoTo::RefusedBeforeSearch({}, "island", edge);
    c.Check(atEdge.listed && atEdge.word, "listed: a creature 5 yd from its spawn point is refused");
    GoTo::BeforeSearch const moved = GoTo::RefusedBeforeSearch({}, "island", off);
    c.Check(!moved.listed && !moved.word, "listed: a creature moved off its spawn point is searched");
    GoTo::BeforeSearch const plain = GoTo::RefusedBeforeSearch({}, {}, atPoint);
    c.Check(!plain.listed && !plain.word, "listed: an unlisted spawn is searched");
    // planner PN42: the quest picks ask the list's rule without the record, and leave what it refuses
    c.Check(GoTo::ListedRefusal("island", atPoint) && GoTo::ListedRefusal("no_floor", edge),
            "listed: a pick leaves a listed spawn within 5 yd of its spawn point");
    c.Check(!GoTo::ListedRefusal("water", off) && !GoTo::ListedRefusal({}, atPoint),
            "listed: a pick takes a listed spawn moved off its point, and an unlisted one");

    // the first refusal's place entry (NoteLocalFailure: a local piece's goal) refuses the next approach by the record
    FailedAttempts::Record record;
    SightPoint const spawn{1, 979.0f, -4705.2f, 46.7f};
    SightPoint const bot{1, 990.0f, -4700.0f, 27.0f};
    FailedAttempts::Failure failure;
    failure.leg = FailedAttempts::Leg::LocalPiece;
    failure.goal = spawn;
    failure.spot = bot;
    FailedAttempts::NoteFailure(record, object.word, failure, 1000, 600000);
    GoTo::BeforeSearch const again =
        GoTo::RefusedBeforeSearch(FailedAttempts::Refusal(record, spawn, bot, 2000), "island", atPoint);
    c.Check(!again.listed && again.word && std::string_view(again.word) == "unreachable_poi",
            "listed: a second approach is the record's refusal, no second list row");
    GoTo::BeforeSearch const later =
        GoTo::RefusedBeforeSearch(FailedAttempts::Refusal(record, spawn, bot, 602000), "island", atPoint);
    c.Check(later.listed, "listed: after the entry's expiry the list refuses again");
    SightPoint const wandered{1, spawn.X + 20.0f, spawn.Y, spawn.Z};
    c.Check(FailedAttempts::Refusal(record, wandered, bot, 2000).empty(),
            "listed: the entry refuses no unit that wandered 20 yd off the point");
}

void Roams(RoamFn roam, Counts& c)
{
    constexpr float STEP = GoTo::ROAM_STEP_YARDS;
    c.Check(roam(NORMAL, 0.5f, 20.0f, STEP), "roam: a carried sample is ordered");
    c.Check(!roam(INCOMPLETE, GoTo::ROAM_REACH_YARDS + 7.0f, 20.0f, STEP),
            "roam: an incomplete path that ends short drops it");
    c.Check(!roam(NORMAL | FAR_END, 0.5f, 20.0f, STEP), "roam: an end far from a polygon drops it");
    c.Check(!roam(TravelWalk::PATH_NOPATH, 0.0f, 20.0f, STEP), "roam: no path drops it");
    c.Check(!roam(NORMAL, 0.0f, 0.4f, STEP), "roam: a step that ends beside the bot drops it (PF18)");
    c.Check(roam(NORMAL, 0.0f, 0.4f, 0.0f), "roam: a step to a given spot may be short (the point's hold)");
    // The draw: the first carried sample of eight is ordered; none carried, no order
    struct Sample
    {
        std::uint32_t type;
        float endYards;
    };
    Sample const draws[] = {{NORMAL | FAR_END, 0.5f}, {INCOMPLETE, 20.0f}, {NORMAL, 1.0f}, {NORMAL, 0.2f}};
    int ordered = -1;
    for (int i = 0; i < static_cast<int>(std::size(draws)) && ordered < 0; ++i)
        if (roam(draws[i].type, draws[i].endYards, 20.0f, STEP))
            ordered = i;
    c.Check(ordered == 2, "roam: the samples not carried are dropped, the next carried one is ordered");
}

// The follower's order on its leg (WT64g, site 11): within the local range the end within reach of the place, beyond
// it a carried end that gains on it
void Legs(CarriedFn leg, Counts& c)
{
    constexpr float REACH_LEG = TravelWalk::REACH_YARDS;
    c.Check(leg(NORMAL, 2.0f, REACH_LEG, 60.0f), "leg: a carried local order is taken");
    c.Check(!leg(INCOMPLETE, 25.0f, REACH_LEG, 60.0f),
            "leg: a local order whose path ends short of the reach is refused");
    c.Check(leg(INCOMPLETE, 150.0f, REACH_LEG, 200.0f), "leg: a far order whose carried end gains is taken");
    c.Check(!leg(INCOMPLETE, 197.0f, REACH_LEG, 200.0f), "leg: a far order that gains too little is refused");
    c.Check(!leg(NORMAL | FAR_END, 2.0f, REACH_LEG, 60.0f), "leg: an end far from a polygon is refused");
    c.Check(!leg(NORMAL | MeshMove::PATH_SHORTCUT, 2.0f, REACH_LEG, 60.0f), "leg: a shortcut is refused");
}

void Suite(DecideFn decide, CarriedFn carried, Counts& c)
{
    // Step 1 before everything: within reach is There, whatever else waits
    {
        Bot bot;
        FinishedTrip(bot, Outcome::Abandoned, "abort:no_route");
        Facts facts = Near(3.0f);
        facts.refused = "no_path";
        Decision const d = decide(facts, bot);
        c.Check(d.step == Step::There && d.answer == Answer::There && NoMove(d) && bot.judgeCalls == 0 &&
                    bot.takeCalls == 0,
                "1: within reach is There, before a refusal and an unread end (no query, no move)");
        c.Check(decide(OtherMap(3.0f), bot).answer != Answer::There, "1: a place on another map is never within reach");
    }

    // Step 2 before 3 and 4: a refusal is Failed with its cause, no path query, no request, no move
    {
        Bot bot;
        FinishedTrip(bot, Outcome::Abandoned, "abort:no_route");
        Facts facts = Near(20.0f);
        facts.refused = "no_path";
        Decision const d = decide(facts, bot);
        c.Check(d.step == Step::Refused && d.answer == Answer::Failed && Word(d, "no_path") &&
                    d.outcome == Outcome::Abandoned,
                "2: a live refusal is Failed with its cause word and the table's outcome, before the unread end");
        c.Check(NoMove(d) && !d.pathAsked && bot.judgeCalls == 0 && bot.takeCalls == 0,
                "2: a refusal asks no path, no trip and orders no move");

        // Step 3: the end the refusal left waits; it is read once
        Decision const read = decide(Near(20.0f), bot);
        c.Check(read.step == Step::EndRead && read.answer == Answer::Failed && Word(read, "abort:no_route") &&
                    read.outcome == Outcome::Abandoned && NoMove(read) && bot.judgeCalls == 0,
                "3: an unread failed end is Failed with its word, before the local piece (no query)");
        Decision const again = decide(Near(20.0f), bot);
        c.Check(again.step == Step::Local && again.orderLocal, "3: an end is read once: the next tick walks on");
    }

    // Step 2 for a trip (pathing PA160 fix round): an entry that refuses only a start asking a route (no_start) leaves
    // a place in reach There and a carried local piece walked; the trip's ask, beyond the local range or for a near
    // place the mesh does not carry, is Failed with its word, no request and no move
    {
        auto const noStart = [](float yards)
        {
            Facts facts = Near(yards);
            facts.routeRefused = "no_start";
            return facts;
        };
        Bot inReach;
        c.Check(decide(noStart(3.0f), inReach).step == Step::There,
                "2: where no route starts, a place in reach is There");
        Bot local;
        Decision const walked = decide(noStart(20.0f), local);
        c.Check(walked.step == Step::Local && walked.orderLocal && !walked.askTrip,
                "2: where no route starts, a carried local piece is walked");
        Bot far;
        Decision const trip = decide(noStart(GoTo::LOCAL_RANGE_YARDS + 10.0f), far);
        c.Check(trip.step == Step::Refused && trip.answer == Answer::Failed && Word(trip, "no_start") &&
                    trip.outcome == Outcome::Abandoned && NoMove(trip) && !far.state.tripAsked && far.judgeCalls == 0,
                "2: where no route starts, the trip's ask fails no_start: no request, no move, no query");
        Bot uncarried;
        uncarried.carried = false;
        Decision const near = decide(noStart(20.0f), uncarried);
        c.Check(near.step == Step::Refused && Word(near, "no_start") && NoMove(near) && !uncarried.state.tripAsked,
                "2: where no route starts, a near place the mesh does not carry asks no trip");
    }

    // Step 3: an arrived end is There, once; an end another status held is not this holder's
    {
        Bot bot;
        FinishedTrip(bot, Outcome::Arrived, "arrived");
        Decision const read = decide(Near(10.0f), bot);
        c.Check(read.step == Step::EndRead && read.answer == Answer::There && NoMove(read),
                "3: an arrived end outside the holder's reach is There");
        c.Check(decide(Near(10.0f), bot).step != Step::EndRead, "3: the arrived end is read once");

        Bot other;
        FinishedTrip(other, Outcome::Arrived, "arrived", OTHER);
        c.Check(decide(Near(10.0f), other).step != Step::EndRead, "3: an end another status held is not read");

        Bot moved;
        FinishedTrip(moved, Outcome::Arrived, "arrived");
        Decision const elsewhere = decide(Near(10.0f, SECOND), moved);
        Decision const back = decide(Near(10.0f), moved);
        c.Check(elsewhere.step == Step::Local && back.step != Step::EndRead,
                "3: an end is this place's: another place forgets it");
    }

    // AV5b: a reader of one word takes the holder's end only where it has that word, once
    {
        Bot bot;
        FinishedTrip(bot, Outcome::Abandoned, "no_route");
        bool const left = !bot.hold.TakeEnd(HOLDER, "way_blocked") && bot.hold.TakeEnd(HOLDER).has_value();
        FinishedTrip(bot, Outcome::Abandoned, "way_blocked");
        bool const taken = bot.hold.TakeEnd(HOLDER, "way_blocked").has_value() && !bot.hold.TakeEnd(HOLDER);
        c.Check(left && taken, "AV5b: another word is left unread, way_blocked is taken once");
        FinishedTrip(bot, Outcome::Abandoned, "way_blocked");
        bot.hold.End(Outcome::Abandoned, "no_route");
        c.Check(!bot.hold.TakeEnd(HOLDER, "way_blocked"), "AV5b: a status that ended leaves no end to the next one");
        FinishedTrip(bot, Outcome::Abandoned, "no_route", StatusEnd::STATUS_COUNT);
        bot.hold.End(Outcome::Abandoned, "no_route");
        c.Check(bot.hold.TakeEnd(StatusEnd::STATUS_COUNT).has_value(), "AV5b: the follow code's end outlives a status");
    }

    // An arrival holds only while the bot is where the trip left it (PA78). Arrived and unread, the bot now far off:
    // every tick walks, none answers There or gives the place up
    for (float const yards : {40.0f, 100.0f})
    {
        Bot bot;
        FinishedTrip(bot, Outcome::Arrived, "arrived");
        Decision const first = decide(Near(yards), bot);
        Decision const second = decide(Near(yards), bot);
        bool const walks = yards <= GoTo::LOCAL_RANGE_YARDS ? first.step == Step::Local && first.orderLocal
                                                            : first.step == Step::Trip && first.askTrip;
        c.Check(walks && first.answer == Answer::Going && second.answer == Answer::Going,
                "arrival: an unread arrived end far from the place is dropped: the bot walks there again");
    }

    // The end read at the arrival, the bot then far off: a trip again, whose own arrival counts
    {
        Bot bot;
        bot.carried = false;
        FinishedTrip(bot, Outcome::Arrived, "arrived");
        Decision const read = decide(Near(9.0f), bot);
        Decision const away = decide(Near(100.0f), bot);
        c.Check(read.step == Step::EndRead && away.step == Step::Trip && away.askTrip && away.answer == Answer::Going,
                "arrival: read at the place, then far off: a trip again");
        bot.hold.Begin(HOLDER, StubTrip{5});
        bot.hold.Finish(Outcome::Arrived, "arrived", 9.0f);
        c.Check(decide(Near(9.0f), bot).answer == Answer::There, "arrival: the new trip's end is read");

        // Left and come back near without a trip: the old arrival is gone
        Bot back;
        back.carried = false;
        FinishedTrip(back, Outcome::Arrived, "arrived");
        decide(Near(9.0f), back);
        back.carried = true;
        decide(Near(50.0f), back);
        back.carried = false;
        Facts again = Near(9.0f);
        again.moveStamp = 1;
        c.Check(decide(again, back).askTrip, "arrival: forgotten once the bot has left, also when it comes back");
    }

    // A fresh arrival whose last yards the mesh does not carry: no second trip, at the reached distance, past it by the
    // route's merged end point, and farther (off a vessel)
    for (float const left : {9.0f, GoTo::ARRIVED_YARDS + 0.5f, 40.0f, 100.0f})
    {
        Bot bot;
        bot.carried = false;
        FinishedTrip(bot, Outcome::Arrived, "arrived", HOLDER, left);
        Decision const read = decide(Near(left), bot);
        Decision const next = decide(Near(left), bot);
        c.Check(read.step == Step::EndRead && read.answer == Answer::There && next.step == Step::Trip &&
                    next.answer == Answer::Failed && Word(next, "unreachable_poi") &&
                    next.outcome == Outcome::Abandoned && NoMove(next),
                "arrival: a fresh arrival not carried is unreachable_poi, no second trip");
    }

    // Another place and back: the arrival was the other trip's
    {
        Bot bot;
        bot.carried = false;
        FinishedTrip(bot, Outcome::Arrived, "arrived");
        decide(Near(9.0f), bot);
        decide(Near(20.0f, SECOND), bot);
        c.Check(decide(Near(9.0f), bot).askTrip, "arrival: another place forgets it");
    }

    // A holder's end ends its trip and leaves nothing to read
    {
        Bot bot;
        bot.state.tripAsked = true;
        bot.state.tripPlace = PLACE;
        bot.hold.Begin(HOLDER, StubTrip{2});
        c.Check(bot.hold.End(Outcome::Interrupted, "interrupted") && !bot.hold.Held() &&
                    bot.hold.Holder() == StatusEnd::STATUS_IDLE,
                "end: the holder's end ends its trip");
        c.Check(decide(Near(20.0f), bot).step != Step::EndRead, "end: the holder's own end is not read as its trip's");
        Bot reset;
        reset.hold.Begin(HOLDER, StubTrip{3});
        c.Check(reset.hold.Reset(false) == StatusEnd::ResetEffect::Fresh && !reset.hold.Held(),
                "end: a reset ends the trip with its holder");
    }

    // Step 4: the local piece is carried: ordered on a fresh judgement, the path asked only on a change
    {
        Bot bot;
        Facts facts = Near(20.0f);
        facts.moveStamp = 1;
        Decision const first = decide(facts, bot);
        c.Check(first.step == Step::Local && first.answer == Answer::Going && first.orderLocal && first.pathAsked &&
                    !first.askTrip && bot.judgeCalls == 1,
                "4: a carried local piece is ordered, Going, no trip");
        Decision const second = decide(facts, bot);
        c.Check(second.step == Step::Local && !second.orderLocal && !second.pathAsked && bot.judgeCalls == 1,
                "4: the same place and move: no new path query, the order goes on");
        facts.moveStamp = 2;
        Decision const moved = decide(facts, bot);
        c.Check(moved.orderLocal && bot.judgeCalls == 2, "4: the bot's last move changed: one new query and order");
        decide(Near(20.0f, SECOND), bot);
        c.Check(bot.judgeCalls == 3, "4: another place: one new query");
        Bot edge;
        decide(Near(GoTo::LOCAL_RANGE_YARDS), edge);
        c.Check(edge.judgeCalls == 1, "4: the local range's edge is a local piece");
    }

    // Step 5: a near place whose path is not carried asks for a trip and orders no move; a held trip is the follower's
    {
        Bot bot;
        bot.carried = false;
        Decision const d = decide(Near(20.0f), bot);
        c.Check(d.step == Step::Trip && d.answer == Answer::Going && d.askTrip && !d.orderLocal && bot.judgeCalls == 1,
                "5: a near place not carried asks for a trip and orders no move");
        Facts held = Near(20.0f);
        held.tripHeld = true;
        Decision const going = decide(held, bot);
        c.Check(going.step == Step::Trip && going.answer == Answer::Going && NoMove(going) && bot.judgeCalls == 1,
                "5: a held trip goes on: no new request, no query, no move (one stepper)");
        Bot near;
        Facts nearHeld = Near(20.0f);
        nearHeld.tripHeld = true;
        Decision const ahead = decide(nearHeld, near);
        c.Check(ahead.step == Step::Trip && NoMove(ahead) && near.judgeCalls == 0,
                "5: a held trip near a carried place stays the follower's");
    }

    // Step 5: another map or beyond a local piece asks for a trip without a path query
    {
        Bot bot;
        Decision const other = decide(OtherMap(20.0f), bot);
        c.Check(other.step == Step::Trip && other.askTrip && !other.orderLocal && bot.judgeCalls == 0,
                "5: a place on another map asks for a trip (no query, no move)");
        Decision const far = decide(Near(GoTo::LOCAL_RANGE_YARDS + 1.0f), bot);
        c.Check(far.step == Step::Trip && far.askTrip && !far.orderLocal && bot.judgeCalls == 0,
                "5: a place beyond a local piece asks for a trip (no query, no move)");
    }

    // A whole walk: a trip, its arrival short of the reach, the last yards as a local piece, There
    {
        Bot bot;
        Decision const ask = decide(Near(500.0f), bot);
        bot.hold.Begin(HOLDER, StubTrip{4});
        Facts held = Near(200.0f);
        held.tripHeld = true;
        Decision const going = decide(held, bot);
        bot.hold.Finish(Outcome::Arrived, "arrived");
        Decision const arrived = decide(Near(9.0f), bot);
        Facts last = Near(9.0f);
        last.moveStamp = 1;
        Decision const piece = decide(last, bot);
        Decision const there = decide(Near(4.0f), bot);
        c.Check(ask.askTrip && going.answer == Answer::Going && !going.askTrip && arrived.step == Step::EndRead &&
                    arrived.answer == Answer::There && piece.step == Step::Local && piece.orderLocal &&
                    there.step == Step::There,
                "walk: trip, arrival, the last yards, There");
    }

    // The judge: a carried class and an end within the reach
    {
        using namespace TravelWalk;
        c.Check(carried(PATH_NORMAL, 1.0f, 3.0f, 0.0f), "judge: a normal path ending within reach is carried");
        c.Check(carried(PATH_INCOMPLETE, 2.0f, 3.0f, 0.0f), "judge: an incomplete path ending within reach is carried");
        c.Check(!carried(PATH_INCOMPLETE, 8.0f, 3.0f, 0.0f), "judge: an incomplete path ending short is not carried");
        c.Check(!carried(PATH_NORMAL, 8.0f, 3.0f, 0.0f), "judge: a path ending away from the place is not carried");
        c.Check(!carried(PATH_NOPATH, 0.0f, 3.0f, 0.0f), "judge: no path is not carried");
        c.Check(!carried(PATH_NORMAL | PATH_NOT_USING_PATH, 0.0f, 3.0f, 0.0f),
                "judge: the engine's line is not carried");
        c.Check(!carried(PATH_NORMAL | PATH_SHORT, 0.0f, 3.0f, 0.0f), "judge: a cut path is not carried");
        c.Check(!carried(PATH_NORMAL | MeshMove::PATH_SHORTCUT, 0.0f, 3.0f, 0.0f), "judge: a shortcut is not carried");
        c.Check(!carried(PATH_NORMAL | PATH_FARFROMPOLY_END, 0.0f, 3.0f, 0.0f),
                "judge: an end far from a polygon is not carried");
    }
}

// WT64i: the errand's sight step after its approach. The approach to a vendor at 5.5 yd drew its stand point for that
// reach; the sight step asks 1 yd of the same vendor from where the bot stands, 5 yd off: the point is drawn again
// (else its path ends 5 yd from the vendor and the step fails no_path), and the step's failure, quiet, writes no
// Stuck row and refuses no place (else the vendor's place refuses the stop's quest ender or trainer)
using StandFn = bool (*)(bool sameObject, float pickedReach, float reach, float objectMovedYards);
using MarksFn = bool (*)(bool quiet);

void RepickStep(StandFn stand, MarksFn marks, Counts& c)
{
    c.Check(stand(true, 5.5f, 1.0f, 0.0f), "stand: a changed reach asks the stand point again");
    c.Check(!stand(true, 1.0f, 1.0f, 0.0f), "stand: the same object and reach keep the point");
    c.Check(stand(false, 1.0f, 1.0f, 0.0f), "stand: another object asks a point");
    c.Check(stand(true, 1.0f, 1.0f, 2.0f), "stand: an object moved beyond the reach asks a point");
    // PA47: a bot within the reach keeps its point (the rule is not asked each tick there)
    c.Check(!stand(true, 5.5f, 5.5f, 0.0f), "stand: a bot within the reach keeps the point");
    struct
    {
        int stuckRows{0};
        bool avoided{false};
    } sight, approach;
    // The failed end's marks as NewRpgBaseAction::JudgedWalk writes them
    auto const fail = [&](bool quiet, auto& written)
    {
        if (marks(quiet))
        {
            ++written.stuckRows;
            written.avoided = true;
        }
    };
    fail(true, sight);
    fail(false, approach);
    c.Check(sight.stuckRows == 0 && !sight.avoided, "sight step: a quiet failure writes no Stuck row and no avoid");
    c.Check(approach.stuckRows == 1 && approach.avoided, "approach: a failure writes its Stuck row and the avoid");
}

// WT64i round 5: the local piece's 90 s give-up, as NewRpgBaseAction::JudgedWalk calls it: giveUpWord(quiet, giveUp),
// where giveUp() is the mover's give-up (its Stuck row, the avoid). A quiet order (the sight step) does not call it
template <class GiveUpWordFn>
void GiveUpStep(GiveUpWordFn const& giveUpWord, Counts& c)
{
    int giveUps = 0;
    auto const giveUp = [&]() -> char const*
    {
        ++giveUps;
        return "stuck";
    };
    char const* const quietWord = giveUpWord(true, giveUp);
    c.Check(giveUps == 0 && quietWord == nullptr, "sight step: a quiet give-up writes no Stuck row and no avoid");
    char const* const loudWord = giveUpWord(false, giveUp);
    c.Check(giveUps == 1 && loudWord != nullptr && std::string_view(loudWord) == "stuck",
            "approach: a give-up writes its Stuck row and the avoid, with the mover's word");
}

bool StandWithoutReach(bool sameObject, float, float reach, float objectMovedYards)
{
    return !sameObject || objectMovedYards > reach;
}

bool StandEveryCall(bool, float, float, float) { return true; }

bool MarksAlways(bool) { return true; }

// The mutants: each breaks one rule
Decision EndBeforeRefusal(Facts const& facts, Bot& bot)
{
    if (!(facts.sameMap && facts.yards <= facts.reach) && bot.state.tripAsked && facts.place == bot.state.tripPlace)
        if (std::optional<StatusEnd::TripEnd> const end = bot.hold.TakeEnd(HOLDER))
        {
            bot.state.tripAsked = false;
            Decision decision;
            decision.step = Step::EndRead;
            decision.word = end->word;
            decision.outcome = end->outcome;
            decision.answer = end->outcome == Outcome::Arrived ? Answer::There : Answer::Failed;
            return decision;
        }
    return Real(facts, bot);
}

Decision EndReadTwice(Facts const& facts, Bot& bot)
{
    bool const asked = bot.state.tripAsked;
    Decision const decision = GoTo::Decide(
        facts, bot.state,
        [&]() -> std::optional<StatusEnd::TripEnd>
        {
            if (!bot.hold.Held() && bot.hold.LastEnd().word)
                return bot.hold.LastEnd();
            return std::nullopt;
        },
        [&]
        {
            ++bot.judgeCalls;
            return bot.carried;
        });
    if (decision.step == Step::EndRead)
        bot.state.tripAsked = asked;
    return decision;
}

Decision HolderEndLeftToRead(Facts const& facts, Bot& bot)
{
    return GoTo::Decide(
        facts, bot.state,
        [&]() -> std::optional<StatusEnd::TripEnd>
        {
            if (bot.hold.Held() || !bot.hold.LastEnd().word || bot.lastRead)
                return std::nullopt;
            bot.lastRead = true;
            return bot.hold.LastEnd();
        },
        [&]
        {
            ++bot.judgeCalls;
            return bot.carried;
        });
}

// The arrival rule's two mutants: the distance the trip left the bot at read as another one
Decision LeftReadAs(Facts const& facts, Bot& bot, float yards)
{
    return GoTo::Decide(
        facts, bot.state,
        [&]
        {
            std::optional<StatusEnd::TripEnd> end = bot.hold.TakeEnd(HOLDER);
            if (end)
                end->yards = yards;
            return end;
        },
        [&]
        {
            ++bot.judgeCalls;
            return bot.carried;
        });
}

Decision ArrivalHoldsAnywhere(Facts const& facts, Bot& bot) { return LeftReadAs(facts, bot, 100000.0f); }

Decision ArrivalByPlaceAlone(Facts const& facts, Bot& bot) { return LeftReadAs(facts, bot, 0.0f); }

Decision OtherMapLocal(Facts const& facts, Bot& bot)
{
    Facts local = facts;
    if (!local.sameMap && local.yards <= local.localRange)
        local.sameMap = true;
    return Real(local, bot);
}

Decision RefusalMoves(Facts const& facts, Bot& bot)
{
    Decision decision = Real(facts, bot);
    if (decision.step == Step::Refused)
        decision.orderLocal = true;
    return decision;
}

Decision NotCarriedMoves(Facts const& facts, Bot& bot)
{
    Decision decision = Real(facts, bot);
    if (decision.step == Step::Trip && decision.askTrip && facts.sameMap && facts.yards <= facts.localRange)
        decision.orderLocal = true;
    return decision;
}

Decision QueryEveryTick(Facts const& facts, Bot& bot)
{
    bot.state.judged = false;
    return Real(facts, bot);
}

// The PA160 fix round's two: a refusal of a route's start read as one of every start (an approach in reach ended
// unreached), and none read at all (the trip asked where no route starts)
Decision RouteRefusalFirst(Facts const& facts, Bot& bot)
{
    Facts early = facts;
    if (!early.refused)
        early.refused = early.routeRefused;
    return Real(early, bot);
}

Decision RouteRefusalIgnored(Facts const& facts, Bot& bot)
{
    Facts asked = facts;
    asked.routeRefused = nullptr;
    return Real(asked, bot);
}

// An approach that asks a trip where its stand point is not carried
Decision ApproachAsksTrip(Facts const& facts, Bot& bot)
{
    Facts trip = facts;
    trip.tripAllowed = true;
    return Real(trip, bot);
}

// The old roam mask: NORMAL, INCOMPLETE or FARFROMPOLY, wherever the path ends
bool OldRoamMask(std::uint32_t pathType, float, float, float)
{
    return (pathType & (NORMAL | INCOMPLETE)) && !(pathType & ~(NORMAL | INCOMPLETE | FAR_END | 0x40u));
}

bool RoamWithoutReach(std::uint32_t pathType, float, float, float)
{
    return MeshMove::Classify(pathType) == MeshMove::Class::Carried;
}

bool RoamOnTheSpot(std::uint32_t pathType, float endYards, float, float)
{
    return GoTo::RoamCarried(pathType, endYards, 0.0f, 0.0f);
}

// The old far walk's mask on the follower's order: FARFROMPOLY accepted, a short local end taken
bool OldLegMask(std::uint32_t pathType, float endToPlace, float, float yards)
{
    return (pathType & (NORMAL | INCOMPLETE)) && !(pathType & ~(NORMAL | INCOMPLETE | FAR_END | 0x40u)) &&
           endToPlace + GoTo::LEG_GAIN_YARDS < yards;
}

bool CarriedWithoutReach(std::uint32_t pathType, float, float, float)
{
    return MeshMove::Classify(pathType) == MeshMove::Class::Carried;
}

// The cause table: every word a trip's abort source or a local Stuck row writes has its outcome
void Causes(Counts& c)
{
    using TravelLegs::FailReason;
    for (int r = static_cast<int>(FailReason::Timeout); r <= static_cast<int>(FailReason::NoWater); ++r)
    {
        FailReason const reason = static_cast<FailReason>(r);
        char const* const word = TravelLegs::AbortSource(reason);
        std::optional<Outcome> const known = GoTo::KnownOutcome(word);
        if (!known)
            std::printf("unlisted abort word: %s\n", word);
        c.Check(known && *known == TravelLegs::FailOutcome(reason),
                "causes: every trip abort word has the failed leg's outcome");
    }
    struct Stuck
    {
        WorldTravel::StuckCause cause;
        Outcome outcome;
    };
    constexpr Stuck STUCK[] = {
        {WorldTravel::StuckCause::OnTransport, Outcome::Stuck},
        {WorldTravel::StuckCause::FellOrSwimming, Outcome::Stuck},
        {WorldTravel::StuckCause::DoorOrElevator, Outcome::Stuck},
        {WorldTravel::StuckCause::UnreachablePoi, Outcome::Abandoned},
        {WorldTravel::StuckCause::NoPath, Outcome::Abandoned},
        {WorldTravel::StuckCause::NoProgress, Outcome::Stuck},
        {WorldTravel::StuckCause::OffMesh, Outcome::Stuck},
        {WorldTravel::StuckCause::Other, Outcome::Stuck},
    };
    for (Stuck const& row : STUCK)
    {
        char const* const word = WorldTravel::StuckCauseWord(row.cause);
        std::optional<Outcome> const known = GoTo::KnownOutcome(word);
        if (!known)
            std::printf("unlisted Stuck word: %s\n", word);
        c.Check(known && *known == row.outcome, "causes: every local Stuck word has its outcome");
    }
    for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
    {
        Outcome const outcome = static_cast<Outcome>(o);
        c.Check(GoTo::OutcomeOf(StatusEnd::TripAbortSource(outcome)) == outcome &&
                    GoTo::OutcomeOf(StatusEnd::Word(outcome)) == outcome,
                "causes: an outcome's own word and abort source give the outcome back");
    }
    // INTERFACE 1, row by row
    struct Row
    {
        char const* word;
        Outcome outcome;
    };
    constexpr Row INTERFACE[] = {
        {"deadline", Outcome::TimedOut},
        {"timeout", Outcome::TimedOut},
        {"stalled", Outcome::Stuck},
        {"stuck", Outcome::Stuck},
        {"no_progress", Outcome::Stuck},
        {"door_or_elevator", Outcome::Stuck},
        {"off_mesh", Outcome::Stuck},
        {"stuck_aboard", Outcome::Stuck},
        {"on_transport", Outcome::Stuck},
        {"fell_or_swimming", Outcome::Stuck},
        {"no_path", Outcome::Abandoned},
        {"no_walk", Outcome::Abandoned},
        {"no_route", Outcome::Abandoned},
        {"shut_in", Outcome::Abandoned},
        {"unreachable_poi", Outcome::Abandoned},
        {"dive_blocked", Outcome::Abandoned},
        {"dive_deep", Outcome::Abandoned},
        {"no_water", Outcome::Abandoned},
        {"no_answer", Outcome::Abandoned},
        {"no_service", Outcome::Abandoned},
        {"death", Outcome::Abandoned},
        {"portal", Outcome::Abandoned},
        {"taxi", Outcome::Abandoned},
        {"fare", Outcome::Abandoned},
        {"landing", Outcome::Abandoned},
        {"hearth", Outcome::Abandoned},
        {"teleport", Outcome::Abandoned},
        {"takeoff", Outcome::Abandoned},
        {"transport_lost", Outcome::Abandoned},
        {"no_exit", Outcome::Abandoned},
        {"no_crossing", Outcome::Abandoned},
        {"crossing_failed", Outcome::Abandoned},
        {"wrong_map", Outcome::Abandoned},
        {"not_bound", Outcome::Abandoned},
        {"held", Outcome::Interrupted},
        {"stopped", Outcome::Ordered},
        {"sick", Outcome::Sick},
        {"danger", Outcome::Danger},
    };
    for (Row const& row : INTERFACE)
    {
        std::optional<Outcome> const known = GoTo::KnownOutcome(row.word);
        if (!known || *known != row.outcome)
            std::printf("INTERFACE word off the table: %s\n", row.word);
        c.Check(known && *known == row.outcome, "causes: INTERFACE 1's words, row by row");
    }
    bool unique = true;
    for (std::size_t i = 0; i < std::size(GoTo::CAUSES); ++i)
        for (std::size_t j = i + 1; j < std::size(GoTo::CAUSES); ++j)
            unique = unique && GoTo::CAUSES[i].word != GoTo::CAUSES[j].word;
    c.Check(unique, "causes: each word once");
    c.Check(!GoTo::KnownOutcome("bogus") && GoTo::OutcomeOf("bogus") == Outcome::Abandoned &&
                GoTo::OutcomeOf(nullptr) == Outcome::Abandoned,
            "causes: an unknown word is a failure (Abandoned) and listed as unknown");
    c.Check(GoTo::OutcomeOf("abort:no_route") == GoTo::OutcomeOf("no_route"), "causes: the abort prefix is dropped");
    // Pathing-2 PB18: the record's refusal has a word of its own, and every reader of the outcome sees the cause
    auto const refused = [](std::string_view cause)
    {
        char const* const word = GoTo::RefusedWord(cause);
        return std::string_view(word) == std::string(GoTo::REFUSED_PREFIX) + std::string(cause) &&
               GoTo::CauseOf(word) == cause && GoTo::OutcomeOf(word) == GoTo::OutcomeOf(cause.data());
    };
    bool all = true;
    for (GoTo::CauseRow const& row : GoTo::CAUSES)
        all = all && refused(row.word);
    for (std::string_view const word : GoTo::RECORD_ONLY_WORDS)
        all = all && refused(word);
    c.Check(all, "causes: refused:<cause> keeps the cause and the outcome of every word");
    // A quest status's end is judged by the cause (NewRpgStatusEnd.cpp): the prefix is a refused use's as well, whose
    // word is a give-up with a failure row
    auto const sameFailure = [](std::string_view cause, auto const& judged)
    {
        bool same = true;
        for (std::uint32_t o = 0; o < StatusEnd::OUTCOME_COUNT; ++o)
            same = same && Pursuit::WritesFailure(static_cast<Outcome>(o), judged(GoTo::RefusedWord(cause))) ==
                               Pursuit::WritesFailure(static_cast<Outcome>(o), cause.data());
        return same;
    };
    bool quest = true;
    for (GoTo::CauseRow const& row : GoTo::CAUSES)
        quest = quest && sameFailure(row.word, GoTo::WithoutRefusal);
    c.Check(quest, "causes: a place the record refuses writes a quest's failure row where its bare cause does");
    c.Check(!sameFailure("no_walk", [](char const* word) { return word; }),
            "mutant killed: the refused word itself is judged (an order writes a give-up)");
    bool uses = true;
    for (char const* const word : Planner::QuestExec::REFUSED_WORDS)
        uses = uses && std::string_view(GoTo::WithoutRefusal(word)) == word;
    c.Check(uses && !GoTo::WithoutRefusal(nullptr), "causes: a refused use's word is no refusal of the record");
}

// A trip asked for and not begun (another holder's trip is held) is an end with its word, at once: no wait without a
// bound, no move, and no end left to read; a begun trip and a tick that asked none are left as they are
using AfterBeginFn = GoTo::Decision (*)(GoTo::Decision, GoTo::State&, bool);

GoTo::Decision RefusedBeginGoesOn(GoTo::Decision decision, GoTo::State&, bool) { return decision; }

void BeginRefused(AfterBeginFn afterBegin, Counts& c)
{
    auto const noEnd = [] { return std::optional<StatusEnd::TripEnd>(); };
    auto const notCarried = [] { return false; };
    GoTo::Facts facts;
    facts.place = PLACE;
    facts.sameMap = false;
    facts.reach = REACH;
    GoTo::State state;
    GoTo::Decision const asked = GoTo::Decide(facts, state, noEnd, notCarried);
    c.Check(asked.step == Step::Trip && asked.askTrip && state.tripAsked, "begin: a place on another map asks a trip");
    GoTo::State begunState = state;
    GoTo::Decision const begun = afterBegin(asked, begunState, true);
    c.Check(begun.answer == GoTo::Answer::Going && begun.askTrip && begunState.tripAsked && !begun.word,
            "begin: a begun trip is going and its end is still to be read");
    GoTo::Decision const refused = afterBegin(asked, state, false);
    c.Check(refused.answer == GoTo::Answer::Failed && Word(refused, GoTo::BEGIN_REFUSED) &&
                refused.outcome == Outcome::Interrupted && NoMove(refused),
            "begin: a refused begin is an end with the word held (Interrupted); no trip asked, no move ordered");
    c.Check(!state.tripAsked, "begin: a refused begin leaves no end to read");
    int takes = 0;
    GoTo::Decision const again = GoTo::Decide(
        facts, state,
        [&]
        {
            ++takes;
            return std::optional<StatusEnd::TripEnd>();
        },
        notCarried);
    c.Check(takes == 0 && again.askTrip, "begin: the tick after a refused begin reads no end and asks again");
    GoTo::Decision local;
    local.step = Step::Local;
    local.answer = GoTo::Answer::Going;
    GoTo::State other;
    c.Check(afterBegin(local, other, false).answer == GoTo::Answer::Going, "begin: only an asked trip can be refused");
    c.Check(GoTo::KnownOutcome(GoTo::BEGIN_REFUSED).has_value(), "begin: the refusal's word is in the cause table");
}
// Pathing PA5: the order point on the judged path (the point move's own path went with the pools, pathing PA115b)
using Path = std::vector<TravelWalk::ProbePoint>;
using OrderFn = std::uint32_t (*)(Path const& points, float lookahead);

std::uint32_t RealOrder(Path const& points, float lookahead) { return TravelWalk::OrderPoint(points, lookahead); }

// A straight path along x from the origin, a point each 4 yd (the smooth path's step)
Path Line(int points)
{
    Path path;
    for (int i = 0; i < points; ++i)
        path.push_back({4.0f * static_cast<float>(i), 0.0f, 0.0f});
    return path;
}

void ApproachOrders(OrderFn order, Counts& c)
{
    constexpr float LOOK = TravelWalk::LOOKAHEAD_YARDS;
    c.Check(order(Line(51), LOOK) == 22,
            "PA5: a path over the lookahead orders its furthest point within 90 yd along it (88 yd)");
    c.Check(order(Line(16), LOOK) == 15, "PA5: a path within the lookahead orders its end");
    c.Check(order(Line(1), LOOK) == TravelWalk::NO_POINT && order(Path(), LOOK) == TravelWalk::NO_POINT,
            "PA5: a path of fewer than two points orders nothing");
    {
        // Out 44 yd along x, back along y = 1 to the start (88.1 yd along), then away along -x: the point 90 yd along
        // lies 1 yd from the bot, so the order is the first later point beyond REACH_YARDS, (-12, 1)
        Path path = Line(12);
        for (int k = 1; k <= 11; ++k)
            path.push_back({44.0f - 4.0f * static_cast<float>(k), 1.0f, 0.0f});
        for (int k = 1; k <= 10; ++k)
            path.push_back({-4.0f * static_cast<float>(k), 1.0f, 0.0f});
        c.Check(order(path, LOOK) == 25, "PA5: a path that doubles back by the bot orders the first point past it");
    }

    // Pathing-2 PB46c: out of a lake whose shore is point 40 (160 yd off), the order is the shore, never a point in
    // the lake; a shore within the lookahead is passed as any point
    {
        using Acore::PathStretches::LakeEnd;
        using Acore::PathStretches::StretchKind;
        Path const far = TravelWalk::WayPoints(Line(51), LakeEnd({{0, 40, StretchKind::Lake}}));
        c.Check(far.size() == 12 && far[1].x == 160.0f && order(far, LOOK) == 1,
                "PB46c: a shore beyond the lookahead is the order");
        Path const near = TravelWalk::WayPoints(Line(51), LakeEnd({{0, 5, StretchKind::Lake}}));
        c.Check(near.size() == 47 && near[1].x == 20.0f && near[order(near, LOOK)].x == 88.0f,
                "PB46c: past a near shore the order is the furthest point within the lookahead");
        Path const line = Line(51);
        auto const same = [&line](Path const& way)
        {
            return std::equal(way.begin(), way.end(), line.begin(), line.end(),
                              [](auto const& a, auto const& b) { return a.x == b.x && a.y == b.y && a.z == b.z; });
        };
        c.Check(same(TravelWalk::WayPoints(line, LakeEnd({}))), "PB46c: a way without a stretch keeps its points");
        c.Check(same(TravelWalk::WayPoints(line, LakeEnd({{0, 40, StretchKind::Connection}}))),
                "JM8c: a stretch that is no lake leaves no point out");
    }

    // The judge's own rule on its path
    c.Check(
        GoTo::Carried(NORMAL, 1.0f, REACH) && !GoTo::Carried(INCOMPLETE, REACH + 1.0f, REACH),
        "PA5: the judge's carried rule: a NORMAL end at the place carried, an INCOMPLETE one that ends short refused");
}

std::uint32_t OrderThePlace(Path const& points, float)
{
    return points.size() < 2 ? TravelWalk::NO_POINT : static_cast<std::uint32_t>(points.size() - 1);
}
std::uint32_t OrderWithoutSkip(Path const& points, float lookahead)
{
    std::uint32_t const count = static_cast<std::uint32_t>(points.size());
    if (count < 2)
        return TravelWalk::NO_POINT;
    std::uint32_t at = 1;
    float along = 0.0f;
    for (std::uint32_t i = 1; i < count; ++i)
    {
        along += TravelWalk::Distance(points[i - 1], points[i]);
        if (along > lookahead)
            break;
        at = i;
    }
    return at;
}
// Pathing PA47: a local piece's order ends at the holder's reach, so the bot stops there between two AI asks and the
// holder's approach takes the last yards (the trace: every bot on the banker had walked a 20-30 yd piece to the spawn
// before its next ask)
using CutFn = TravelWalk::ProbePoint (*)(Path const& points, TravelWalk::ProbePoint const& place, float reach);

TravelWalk::ProbePoint RealCut(Path const& points, TravelWalk::ProbePoint const& place, float reach)
{
    return TravelWalk::ReachCut(points, place, reach);
}

void LocalCuts(CutFn cut, Counts& c)
{
    // The bank's line: from x = 0 to the banker at x = 28 (a point each 4 yd), the visit's reach 20
    TravelWalk::ProbePoint const banker{28.0f, 0.0f, 0.0f};
    TravelWalk::ProbePoint const at = cut(Line(8), banker, 20.0f);
    float const left = TravelWalk::Distance(at, banker);
    c.Check(left > 18.9f && left < 19.1f && at.y == 0.0f,
            "PA47: the order ends on the path where it comes within the reach less the margin (19 yd from the place)");
    c.Check(TravelWalk::Distance(cut(Line(8), banker, 5.5f), banker) > 4.4f &&
                TravelWalk::Distance(cut(Line(8), banker, 5.5f), banker) < 4.6f,
            "PA47: a flight master's reach 5.5 cuts 4.5 yd short");
    c.Check(TravelWalk::Distance(cut(Line(8), banker, 1.5f), banker) < 0.8f,
            "PA47: a reach under twice the margin cuts at half the reach");
    // A path whose end stays outside the reach (carried by the judge's own rule elsewhere): its end
    TravelWalk::ProbePoint const far{60.0f, 0.0f, 0.0f};
    c.Check(TravelWalk::Distance(cut(Line(8), far, 20.0f), TravelWalk::ProbePoint{28.0f, 0.0f, 0.0f}) < 0.01f,
            "PA47: a path that never comes within the reach orders its end");
    // A path around a counter: out along x, then back along y to a place behind the start's side
    Path bend = Line(6);
    for (int k = 1; k <= 5; ++k)
        bend.push_back({20.0f, 4.0f * static_cast<float>(k), 0.0f});
    TravelWalk::ProbePoint const behind{20.0f, 20.0f, 0.0f};
    TravelWalk::ProbePoint const bent = cut(bend, behind, 10.0f);
    c.Check(bent.x > 19.9f && bent.y > 10.9f && bent.y < 11.1f,
            "PA47: the cut follows the path, not the straight line (the first point within 9 yd along it)");
    c.Check(cut(Path(), banker, 20.0f).x == banker.x, "PA47: no path, the place itself");
}

// PA115e, PA.26 item 2: the approach's bound and a bounded search's walk (an approach, a route's direct walk, a trip's
// leave and join)
void Bounds(Counts& c)
{
    c.Check(GoTo::ApproachBound(10.0f) == GoTo::APPROACH_FLOOR_YARDS && GoTo::ApproachBound(50.0f) == 200.0f,
            "bound: the floor near, four times the straight line beyond it");
    c.Check(GoTo::ApproachBound(20.0f) >= 150.0f,
            "PA196: a way the leave's bound takes (150 yd) is walked on the mesh, however near its place lies");
    bool sameBound = true;
    for (float straight = 0.0f; straight <= 1000.0f; straight += 12.5f)
        sameBound = sameBound && GoTo::ApproachBound(straight) ==
                                     std::max(GoTo::APPROACH_FLOOR_YARDS, Acore::CornerPath::CostBound(straight));
    c.Check(sameBound, "PA158: the approach's bound is the core's search bound (SearchBound.h) over its own floor");
    TravelWalk::StepAnswer answer;
    answer.result = true;
    answer.type = NORMAL;
    answer.points = {{0.0f, 0.0f, 0.0f}, {30.0f, 0.0f, 0.0f}, {30.0f, 40.0f, 0.0f}};
    TravelWalk::ProbePoint const aim{30.0f, 41.0f, 0.0f};
    std::optional<float> const walked = GoTo::WalkWithin(answer, aim);
    c.Check(walked && *walked > 69.9f && *walked < 70.1f, "walk within: a way that reaches the aim, its walked yards");
    TravelWalk::StepAnswer far = answer;
    far.points = {{0.0f, 0.0f, 0.0f}, {300.0f, 0.0f, 0.0f}};
    c.Check(GoTo::WalkWithin(far, {300.0f, 0.0f, 0.0f}).has_value(), "walk within: at any length where it reaches");
    TravelWalk::StepAnswer cut = answer;
    cut.type = INCOMPLETE;
    cut.why = TravelWalk::ProbeWhy::TooLong;
    c.Check(!GoTo::WalkWithin(cut, aim), "walk within: no way within the bound (too_long) is none");
    TravelWalk::StepAnswer shortOf = answer;
    shortOf.type = INCOMPLETE;
    c.Check(!GoTo::WalkWithin(shortOf, {30.0f, 60.0f, 0.0f}), "walk within: a way that stops 20 yd short is none");
    TravelWalk::StepAnswer none;
    c.Check(!GoTo::WalkWithin(none, aim), "walk within: no answer is none");
}

TravelWalk::ProbePoint CutAtEnd(Path const& points, TravelWalk::ProbePoint const& place, float)
{
    return points.empty() ? place : points.back();
}

TravelWalk::ProbePoint CutOnRim(Path const& points, TravelWalk::ProbePoint const& place, float reach)
{
    return TravelWalk::ReachCut(points, place, reach + TravelWalk::CUT_MARGIN_YARDS);
}

// Pathing PA207, PA208b (PA.55): the approach under the sighted floor, run in NewRpgBaseAction::Approach's order with
// the stand rules themselves (StandRules.h: SightedFloor, JudgeSight, FallsBack, AskLadder with AfterRegion's listed
// ends, AfterAsk, TripAim, Arrive with sight, AfterArrival, DropBlind; GoTo::RepickStand) against a toy world: floor
// round a target on a yard's grid, sectors a wall hides from the grid's rays, a rim along each wall's edge where the
// ray from where the bot really stands is blind though the grid point's sees, a sector the bot's floor does not join
// (a counter's inside), occupants, a stretch that puts the way beyond the bound (a trip first), a trip to a seen point
// that fails, a target that moves, a cooking fire. The invariant, searched over drawn worlds: every approach ends
// There in reach and, by sight, in sight, or no_path; no region ask repeats from the same place with the same set and
// target; an approach asks once per re-pick, once after a blind arrival and once without sight when none of the
// seeing floor can be walked to; one trip arrives at most; a fire is never used without sight and one no floor sees
// asks no region and takes no trip; every other target is used without sight where no floor sees it or none of the
// seeing floor can be walked to (no way, or the trip to it failed); every end taken is a listed point (never the
// region's nearest point) and a list is empty only where no floor point was asked
namespace Sighted
{
namespace SR = StandRules;
using P = std::array<float, 3>;

constexpr float TWO_PI = 6.28318531f;
constexpr float QUARTER_TURN = 1.57079633f;
constexpr int MAX_STEPS = 16;
constexpr int WORLDS = 3000;
constexpr std::uint32_t SEED = 20261214u;
constexpr float REACH_YARDS = 8.0f;        // the caller's reach: a place's target
constexpr float WALK_JITTER_YARDS = 0.2f;  // a walk ends this near its end (within ARRIVE_YARDS)

struct Sector
{
    float from{0.0f};   // radians round the target, counter-clockwise
    float width{0.0f};  // TWO_PI or more: every bearing
};

struct World
{
    SR::Target target = SR::ForPlace(0.0f, 0.0f, 0.0f, REACH_YARDS);
    bool fire{false};
    std::vector<P> floor;       // every floor point, on z 0
    std::vector<Sector> walls;  // a grid point in one does not see the target
    float rim{0.0f};            // the ray from where the bot stands is blind this near a wall's edge
    std::vector<Sector> apart;  // floor near the target the bot's floor does not join
    std::vector<P> occupants;
    P start{30.0f, 0.0f, 0.0f};
    float stretch{1.0f};  // a way's cost per yard across, before the trip and after it
    float stretchAfterTrip{1.0f};
    bool tripArrives{true};      // a trip to the target's place
    bool seenTripArrives{true};  // a trip to a seen point (its floor unjoined to the graph's)
    float moves{0.0f};           // the target moves this far along x when the bot first arrives
};

float Across(P const& place, float x, float y) { return std::hypot(place[0] - x, place[1] - y); }

float Turn(float angle)
{
    float const turn = std::fmod(angle, TWO_PI);
    return turn < 0.0f ? turn + TWO_PI : turn;
}

float BearingOf(SR::Target const& target, P const& place)
{
    return std::atan2(place[1] - target.y, place[0] - target.x);
}

bool InSector(Sector const& sector, float bearing)
{
    return sector.width >= TWO_PI || Turn(bearing - sector.from) <= sector.width;
}

// The grid point's ray (the set's)
bool GridSees(World const& world, SR::Target const& target, P const& place)
{
    for (Sector const& wall : world.walls)
        if (InSector(wall, BearingOf(target, place)))
            return false;
    return true;
}

// The ray from where the bot stands: blind along a wall's edge as well
bool LiveSees(World const& world, SR::Target const& target, P const& place)
{
    if (!GridSees(world, target, place))
        return false;
    float const across = Across(place, target.x, target.y);
    float const bearing = BearingOf(target, place);
    for (Sector const& wall : world.walls)
        for (float const edge : {wall.from, wall.from + wall.width})
        {
            float off = Turn(bearing - edge);
            off = std::min(off, TWO_PI - off);
            if (across * std::sin(std::min(off, QUARTER_TURN)) < world.rim)
                return false;
        }
    return true;
}

// The floor a place lies on: an apart sector's near the target, else the bot's (-1)
int FloorOf(World const& world, SR::Target const& target, P const& place)
{
    if (Across(place, target.x, target.y) > SR::GreatestAcross(target) + 3.0f)
        return -1;
    for (std::size_t index = 0; index < world.apart.size(); ++index)
        if (InSector(world.apart[index], BearingOf(target, place)))
            return static_cast<int>(index);
    return -1;
}

// A region search's answer, as NewRpgInternal::RegionEnd carries it
struct Answer
{
    SR::RegionStep step{SR::RegionStep::Unreachable};
    bool usable{false};
    bool shortOf{false};
    bool tooLong{false};
    float cost{0.0f};
    P end{};
    bool wide{false};
    bool alone{false};
};

// The core's region search as the toy sees it: the cheapest of the ends (the listed points, else every floor point)
// in the ring and band, on the bot's floor, clear of the occupants; none there: the floor's point nearest the target,
// short of the region; a way dearer than the bound is too long. Read by AfterRegion as AskRegion reads it
Answer Search(World const& world, SR::Target const& target, P const& from, std::vector<P> const* listed,
              SR::Ring const& ring, bool crowded, float bound, float stretch, bool onRing, bool listedRule)
{
    Answer answer;
    std::vector<P> const& ends = listed ? *listed : world.floor;
    int const floor = FloorOf(world, target, from);
    bool any = false;
    P best{};
    float bestCost = 0.0f;
    for (P const& place : ends)
    {
        if (!SR::InRegion(target, ring, place) || FloorOf(world, target, place) != floor)
            continue;
        bool taken = false;
        for (P const& occupant : world.occupants)
            taken = taken || (crowded && Across(place, occupant[0], occupant[1]) < SR::APART_YARDS);
        float const cost = Across(place, from[0], from[1]) * stretch;
        if (taken || (any && cost >= bestCost))
            continue;
        any = true;
        best = place;
        bestCost = cost;
    }
    if (!any)
    {
        float nearest = 0.0f;
        for (P const& place : world.floor)
        {
            float const yards = Across(place, target.x, target.y);
            if (FloorOf(world, target, place) != floor || (any && yards >= nearest))
                continue;
            any = true;
            best = place;
            nearest = yards;
        }
        answer.shortOf = any;
        bestCost = any ? Across(best, from[0], from[1]) * stretch : 0.0f;
    }
    bool const found = any && bestCost <= bound;
    answer.tooLong = any && !found;
    answer.end = best;
    answer.cost = bestCost;
    answer.usable = found && SR::Usable(target, best, best[2]);
    answer.step =
        SR::AfterRegion(onRing, found, answer.shortOf, crowded, answer.usable, false, answer.tooLong, listedRule);
    return answer;
}

// One rule broken on purpose; each must fail the invariant's search or a named case
enum class Mutant : std::uint8_t
{
    None,
    NearestTaken,         // the listed ladder takes the region's nearest point
    RefuseUnseen,         // a target no floor sees refused, as before PA208b (only a fire is)
    FireUnsighted,        // a fire no floor sees, or none of whose seeing floor is walkable, used without sight
    EmptyIsWhole,         // an ask without sight with an empty list (the whole region, ends beyond the core's check)
    NoFallback,           // seeing floor none of which can be walked to ends no_path
    TripFailEnds,         // a failed trip to a seen point ends the approach
    ArriveBlind,          // the arrival asks no sight
    AskForever,           // a blind arrival asks again every time
    AskForeverKeepBlind,  // and keeps its set
    KeepBlind,            // the one ask again keeps the blind points
    TripsTwice            // a trip after the approach's own trip
};

// How an approach ended
enum class End : std::uint8_t
{
    Loops,
    Refused,     // before any search
    NoPath,      // after an ask
    TripFailed,  // its trip did not arrive
    Arrival,     // on its end: short, or blind again
    There
};

struct Run
{
    SR::SightVerdict verdict{SR::SightVerdict::Seen};  // the first set's, by the rule itself
    bool fire{false};
    End end{End::Loops};
    bool there{false};
    bool bySight{false};
    bool repeated{false};
    bool endUnlisted{false};
    bool emptyListed{false};
    bool emptyUnsighted{false};  // an ask without sight with an empty list though floor points were asked
    bool fireUnsighted{false};   // a fire asked without sight
    bool couldFallBack{false};   // the last ask by sight answered no way, and floor no ray saw could be asked
    bool tripToSeen{false};      // the last trip aimed at a seen point
    bool blindThere{false};
    int asks{0};
    int trips{0};
    int failedTrips{0};
    int fallbacks{0};
    int builds{0};
    int askedAgain{0};
    char const* word{""};
    P tripAim{};
    P tripEnd{};
};

Run Approach(World const& world, std::mt19937& rng, Mutant mutant)
{
    using SR::SightVerdict;
    Run run;
    run.fire = world.fire;
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    SR::Target target = world.target;
    P bot = world.start;
    P end{};
    float stretch = world.stretch;
    float bound = 0.0f;
    float draw = 0.0f;
    bool tripped = false;
    bool askedAgain = false;
    bool moved = false;
    bool unsighted = false;  // none of the seeing floor walkable: the rest of the approach without sight
    bool const fire = world.fire && mutant != Mutant::FireUnsighted;
    std::vector<P> seen;
    std::vector<P> blind;
    SightVerdict used = SightVerdict::Seen;
    struct Asked
    {
        P from;
        std::vector<P> set;
        float targetX;
    };
    std::vector<Asked> asked;
    auto const placeOf = [](P const& place) { return place; };
    auto const near = [&](P const& at, float yards)
    {
        float const angle = unit(rng) * TWO_PI;
        float const radius = unit(rng) * yards;
        return P{at[0] + radius * std::cos(angle), at[1] + radius * std::sin(angle), at[2]};
    };
    // One region ask (AskLadder): by sight the seen points, without it every floor point asked
    auto const ask = [&](bool bySight)
    {
        std::vector<P> listed = seen;
        if (!bySight)
        {
            if (mutant == Mutant::EmptyIsWhole)
                listed.clear();
            else
                listed.insert(listed.end(), blind.begin(), blind.end());
        }
        run.emptyListed = run.emptyListed || (bySight && listed.empty());
        run.emptyUnsighted = run.emptyUnsighted || (!bySight && listed.empty() && !(seen.empty() && blind.empty()));
        run.fireUnsighted = run.fireUnsighted || (world.fire && !bySight);
        for (Asked const& before : asked)
            run.repeated = run.repeated || (before.set == listed && before.targetX == target.x &&
                                            SR::PointYards(bot[0], bot[1], bot[2], before.from[0], before.from[1],
                                                           before.from[2]) <= SR::ARRIVE_YARDS);
        asked.push_back({bot, listed, target.x});
        ++run.asks;
        bool const listedRule = !listed.empty() && mutant != Mutant::NearestTaken;
        Answer const answer = SR::AskLadder<Answer>(
            [&](bool onRing, bool alone)
            {
                SR::Ring const ring = onRing ? SR::DrawRing(target, draw) : SR::WholeRing(target);
                Answer one = Search(world, target, bot, listed.empty() ? nullptr : &listed, ring,
                                    !world.occupants.empty() && !alone, bound, stretch, onRing, listedRule);
                one.wide = !onRing;
                one.alone = alone;
                return one;
            });
        if (answer.step == SR::RegionStep::Take)
            run.endUnlisted = run.endUnlisted ||
                              (!listed.empty() && std::find(listed.begin(), listed.end(), answer.end) == listed.end());
        return answer;
    };
    auto const after = [&](Answer const& answer)
    {
        return SR::AfterAsk(answer.step == SR::RegionStep::Take, answer.tooLong,
                            tripped && mutant != Mutant::TripsTwice, [] { return false; });
    };
    enum class Phase : std::uint8_t
    {
        Repick,
        Ask,
        Arrive
    };
    Phase phase = Phase::Repick;
    for (int step = 0; step < MAX_STEPS; ++step)
    {
        if (phase == Phase::Repick)
        {
            // the set, once per re-pick: the floor's points in the whole ring and band, and the bot's own place
            ++run.builds;
            SR::Ring const whole = SR::WholeRing(target);
            std::vector<P> floor;
            for (P const& place : world.floor)
                if (SR::InRegion(target, whole, place))
                    floor.push_back(place);
            std::size_t count = 0;
            blind.clear();
            seen = SR::SightedFloor(
                floor, &bot, target, whole, placeOf, [&](P const& place)
                { return place == bot ? LiveSees(world, target, place) : GridSees(world, target, place); }, count,
                &blind);
            SightVerdict const verdict = SR::JudgeSight(count, seen.size(), world.fire);
            if (run.builds == 1)
                run.verdict = verdict;
            used = verdict;
            if (verdict == SightVerdict::Unsighted && mutant == Mutant::RefuseUnseen)
                used = SightVerdict::Refused;
            if (verdict == SightVerdict::Refused && mutant == Mutant::FireUnsighted)
                used = count > 0 ? SightVerdict::Unsighted : SightVerdict::NoFloor;
            if (unsighted && SR::FallsBack(SR::BySight(used), fire))
                used = SightVerdict::Unsighted;
            if (used == SightVerdict::Refused)
            {
                run.word = SR::SightedWord(used, false, false, false);
                run.end = End::Refused;
                return run;
            }
            run.bySight = SR::BySight(used);
            bound = GoTo::ApproachBound(Across(bot, target.x, target.y));
            draw = unit(rng);
            phase = Phase::Ask;
            continue;
        }
        if (phase == Phase::Ask)
        {
            Answer answer = ask(run.bySight);
            SR::AskStep next = after(answer);
            // none of the seen points walkable: once more without sight, where floor no ray saw makes it another ask
            bool const more = !blind.empty();
            if (next == SR::AskStep::NoPath && SR::FallsBack(run.bySight, fire) && more && mutant != Mutant::NoFallback)
            {
                used = SightVerdict::Unsighted;
                run.bySight = false;
                unsighted = true;
                ++run.fallbacks;
                answer = ask(false);
                next = after(answer);
            }
            if (next == SR::AskStep::Take)
            {
                run.word = SR::SightedWord(used, answer.shortOf, answer.alone, answer.wide);
                end = answer.end;
                bot = near(end, WALK_JITTER_YARDS);
                phase = Phase::Arrive;
                continue;
            }
            if (next == SR::AskStep::Trip)
            {
                // to the seen point nearest the target, within a walk's reach; without sight: its place. A trip to a
                // seen point that fails goes on to the place, without sight (a fire's ends)
                ++run.trips;
                std::size_t const aim = SR::TripAim(seen, target, placeOf);
                run.tripToSeen = run.bySight && aim < seen.size();
                run.tripAim = run.tripToSeen ? seen[aim] : P{target.x, target.y, target.z};
                if (!(run.tripToSeen ? world.seenTripArrives : world.tripArrives))
                {
                    ++run.failedTrips;
                    if (!run.tripToSeen || !SR::FallsBack(true, fire) || mutant == Mutant::TripFailEnds)
                    {
                        run.end = End::TripFailed;
                        return run;
                    }
                    unsighted = true;
                    ++run.trips;
                    run.tripToSeen = false;
                    run.tripAim = P{target.x, target.y, target.z};
                    if (!world.tripArrives)
                    {
                        ++run.failedTrips;
                        run.end = End::TripFailed;
                        return run;
                    }
                }
                bot = near(run.tripAim, (run.tripToSeen ? SR::TRIP_AIM_YARDS : SR::GreatestAcross(target)) * 0.9f);
                run.tripEnd = bot;
                tripped = true;
                stretch = world.stretchAfterTrip;
                phase = Phase::Repick;
                continue;
            }
            run.couldFallBack = SR::FallsBack(run.bySight, world.fire) && more;
            run.end = End::NoPath;
            return run;
        }
        // the arrival; the target may have moved on the way (GoTo::RepickStand)
        if (!moved && world.moves > 0.0f)
        {
            moved = true;
            target.x += world.moves;
            if (GoTo::RepickStand(true, REACH_YARDS, REACH_YARDS, world.moves))
            {
                phase = Phase::Repick;
                continue;
            }
        }
        float const pointYards = SR::PointYards(bot[0], bot[1], bot[2], end[0], end[1], end[2]);
        auto const reaches = [&] { return SR::Reaches(target, end, bot); };
        auto const sees = [&] { return LiveSees(world, target, bot); };
        SR::Arrival const arrival = mutant == Mutant::ArriveBlind ? SR::Arrive(pointYards, reaches)
                                                                  : SR::Arrive(pointYards, reaches, run.bySight, sees);
        bool const bounded = mutant != Mutant::AskForever && mutant != Mutant::AskForeverKeepBlind;
        SR::ArrivalStep const next = SR::AfterArrival(arrival, askedAgain && bounded);
        if (next == SR::ArrivalStep::There)
        {
            run.there = true;
            run.end = End::There;
            run.blindThere = !SR::Reaches(target, end, bot) || (run.bySight && !LiveSees(world, target, bot));
            return run;
        }
        run.end = End::Arrival;
        if (next != SR::ArrivalStep::AskAgain)
            return run;
        // from where it stands, the blind points round it dropped, the approach's bound kept (PA199c)
        askedAgain = true;
        ++run.askedAgain;
        bool const keep = mutant == Mutant::KeepBlind || mutant == Mutant::AskForeverKeepBlind;
        if (!keep && !SR::DropBlind(seen, bot, placeOf))
            return run;
        phase = Phase::Ask;
    }
    run.end = End::Loops;
    return run;
}

// The invariant; `why` names the first broken part
bool Holds(Run const& run, char const*& why)
{
    // a target lost: every target but a fire is used without sight where no floor sees it or none of the seeing floor
    // can be walked to (PA.55 item 8)
    bool const lost = !run.fire && (run.end == End::Refused || (run.end == End::NoPath && run.couldFallBack) ||
                                    (run.end == End::TripFailed && run.tripToSeen));
    why = run.end == End::Loops                       ? "an approach that does not end"
          : run.repeated                              ? "an ask repeated from the same place"
          : run.asks > run.builds + 1 + run.fallbacks ? "more asks than re-picks, one and the fallback"
          : run.fallbacks > 1                         ? "a second fallback"
          : run.trips - run.failedTrips > 1           ? "a second trip"
          : run.verdict == SR::SightVerdict::Refused && (run.asks || run.trips || run.there) ? "a refusal searched"
          : run.fireUnsighted  ? "a fire used without sight"
          : lost               ? "a target lost though it could be used without sight"
          : run.endUnlisted    ? "an end that is no listed point"
          : run.emptyListed    ? "an empty list of seen points"
          : run.emptyUnsighted ? "an ask without sight with an empty list"
          : run.blindThere     ? "There out of reach or sight"
                               : nullptr;
    return !why;
}

World Draw(std::mt19937& rng)
{
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    auto const pick = [&rng](std::initializer_list<float> values)
    { return *(values.begin() + static_cast<std::ptrdiff_t>(rng() % values.size())); };
    World world;
    float const least = SR::LeastAcross(world.target);
    float const greatest = SR::GreatestAcross(world.target);
    world.fire = unit(rng) < 0.3f;
    bool const hole = unit(rng) < 0.08f;
    float const offsetX = SR::GridOffset(unit(rng));
    float const offsetY = SR::GridOffset(unit(rng));
    int const cells = static_cast<int>(greatest) + 5;
    for (int ix = -cells; ix <= cells; ++ix)
        for (int iy = -cells; iy <= cells; ++iy)
        {
            P const place{static_cast<float>(ix) + offsetX, static_cast<float>(iy) + offsetY, 0.0f};
            if (!hole || Across(place, 0.0f, 0.0f) > greatest + 0.5f)
                world.floor.push_back(place);
        }
    if (unit(rng) < 0.15f)
        world.walls.push_back({0.0f, TWO_PI});
    else
        for (std::uint32_t count = rng() % 4; count > 0; --count)
            world.walls.push_back({unit(rng) * TWO_PI, 0.2f + unit(rng) * 2.3f});
    world.rim = pick({0.0f, 0.0f, 0.5f, 1.0f});
    if (unit(rng) < 0.3f)
        world.apart.push_back({unit(rng) * TWO_PI, 0.5f + unit(rng) * 2.5f});
    for (std::uint32_t count = rng() % 11; count > 0; --count)
    {
        float const angle = unit(rng) * TWO_PI;
        float const radius = least + unit(rng) * (greatest - least);
        world.occupants.push_back({radius * std::cos(angle), radius * std::sin(angle), 0.0f});
    }
    float const startYards = unit(rng) < 0.2f ? least + unit(rng) * (greatest - least) : 8.0f + unit(rng) * 72.0f;
    float const startAngle = unit(rng) * TWO_PI;
    world.start = {startYards * std::cos(startAngle), startYards * std::sin(startAngle), 0.0f};
    world.stretch = pick({1.0f, 1.3f, 3.0f, 60.0f});
    world.stretchAfterTrip = pick({1.0f, 1.0f, 60.0f});
    world.tripArrives = unit(rng) < 0.9f;
    world.moves = pick({0.0f, 0.0f, 0.0f, 2.0f, 12.0f});
    world.seenTripArrives = unit(rng) < 0.8f;
    // a counter's inside alone sees the target: walls round the rest
    if (!world.apart.empty() && unit(rng) < 0.3f)
        world.walls = {{world.apart.front().from + world.apart.front().width, TWO_PI - world.apart.front().width}};
    return world;
}

// Every world of the search under one mutant: the number of runs that break the invariant (the first is printed when
// `loud`); `exercised` counts what the real rules met
struct Exercised
{
    int there{0};
    int refused{0};
    int unsighted{0};
    int fallback{0};
    int tripFallback{0};
    int noFloor{0};
    int trips{0};
    int askedAgain{0};
    int crowded{0};
    int unreached{0};
};

int SearchWorlds(Mutant mutant, bool loud, Exercised& exercised)
{
    int broken = 0;
    for (int index = 0; index < WORLDS; ++index)
    {
        std::mt19937 rng(SEED + static_cast<std::uint32_t>(index));
        World const world = Draw(rng);
        Run const run = Approach(world, rng, mutant);
        char const* why = nullptr;
        if (!Holds(run, why))
        {
            if (loud && broken == 0)
                std::printf("PA208b invariant: world %d (seed %u): %s\n", index,
                            SEED + static_cast<std::uint32_t>(index), why);
            ++broken;
        }
        exercised.there += run.there ? 1 : 0;
        exercised.refused += run.verdict == SR::SightVerdict::Refused ? 1 : 0;
        exercised.unsighted += run.verdict == SR::SightVerdict::Unsighted && run.there ? 1 : 0;
        exercised.fallback += run.fallbacks > 0 && run.there ? 1 : 0;
        exercised.tripFallback += run.failedTrips > 0 && run.there ? 1 : 0;
        exercised.noFloor += run.verdict == SR::SightVerdict::NoFloor ? 1 : 0;
        exercised.trips += run.trips;
        exercised.askedAgain += run.askedAgain;
        exercised.crowded += std::string_view(run.word) == "crowded" ? 1 : 0;
        exercised.unreached += run.fire && run.verdict == SR::SightVerdict::Seen && run.asks > 0 && !run.there ? 1 : 0;
    }
    return broken;
}

World Plain()
{
    World world;
    int const cells = static_cast<int>(SR::GreatestAcross(world.target)) + 5;
    for (int ix = -cells; ix <= cells; ++ix)
        for (int iy = -cells; iy <= cells; ++iy)
            world.floor.push_back({static_cast<float>(ix), static_cast<float>(iy), 0.0f});
    return world;
}

Run Once(World const& world, Mutant mutant = Mutant::None)
{
    std::mt19937 rng(SEED);
    return Approach(world, rng, mutant);
}

void Suite(Counts& c)
{
    using SR::SightVerdict;
    SR::Target const target = Plain().target;
    {
        Run const run = Once(Plain());
        c.Check(run.verdict == SightVerdict::Seen && run.there && run.bySight && run.asks == 1 && run.trips == 0 &&
                    run.builds == 1,
                "PA207: a target seen from its floor: one set, one ask, There in reach and in sight");
    }
    {
        World world = Plain();
        world.walls.push_back({0.0f, TWO_PI});
        Run const run = Once(world);
        Run const old = Once(world, Mutant::RefuseUnseen);
        c.Check(run.verdict == SightVerdict::Unsighted && run.there && !run.bySight && run.asks == 1 &&
                    std::string_view(run.word) == "out_of_sight" && !old.there,
                "PA208b: a target no floor sees: asked without sight on the floor within reach, There by reach, row "
                "out_of_sight (mutant killed: refused as before)");
        world.fire = true;
        Run const fire = Once(world);
        c.Check(fire.verdict == SightVerdict::Refused && !fire.there && fire.asks == 0 && fire.trips == 0 &&
                    std::string_view(fire.word) == "out_of_sight",
                "PA208b: a fire no floor sees is refused before its trip: no search, no trip, out_of_sight");
        world.stretch = 60.0f;
        Run const far = Once(world);
        c.Check(far.asks == 0 && far.trips == 0, "PA208b: a fire refused before its trip also where the way is long");
    }
    {
        // only a narrow wedge east sees the target, and occupants fill it: asked again alone
        World world = Plain();
        world.walls.push_back({0.3f, TWO_PI - 0.6f});
        for (int ix = 1; ix <= 7; ++ix)
            for (int iy = -2; iy <= 2; ++iy)
                world.occupants.push_back({static_cast<float>(ix), static_cast<float>(iy), 0.0f});
        Run const run = Once(world);
        c.Check(run.there && run.asks == 1 && std::string_view(run.word) == "crowded",
                "PA207: seen points all taken by others: asked without the occupants (crowded), There");
        // the wedge's floor not joined to the bot's: asked again without sight, There on the joined floor; a fire's
        // ends no_path, never on the region's nearest point (item 7)
        world.occupants.clear();
        world.apart.push_back({-0.35f, 0.7f});
        Run const unwalked = Once(world);
        Run const kept = Once(world, Mutant::NoFallback);
        c.Check(unwalked.there && unwalked.fallbacks == 1 && unwalked.asks == 2 && !unwalked.bySight &&
                    !unwalked.endUnlisted && std::string_view(unwalked.word) == "out_of_sight" && !kept.there,
                "PA208b: none of the seeing floor walkable: asked once more without sight, There, out_of_sight "
                "(mutant killed: no_path)");
        world.fire = true;
        Run const unreached = Once(world);
        Run const nearest = Once(world, Mutant::NearestTaken);
        Run const fireUnsighted = Once(world, Mutant::FireUnsighted);
        c.Check(!unreached.there && unreached.asks == 1 && !unreached.endUnlisted && nearest.endUnlisted &&
                    fireUnsighted.fireUnsighted,
                "PA208b: a fire's seeing floor not reached ends no_path, the nearest point is no end (mutants killed: "
                "the nearest taken, the fire used without sight)");
    }
    {
        World world = Plain();
        world.stretch = 60.0f;
        Run const run = Once(world);
        c.Check(run.trips == 1 && run.builds == 2 && run.there &&
                    Across(run.tripAim, target.x, target.y) <= SR::LeastAcross(target) + 1.5f &&
                    Across(run.tripEnd, run.tripAim[0], run.tripAim[1]) <= SR::TRIP_AIM_YARDS,
                "PA207: a way beyond the bound: one trip to the seen point nearest the target, a walk's reach, There");
        // the trip to the seen point fails: on to the target's place, asked there without sight
        World failing = world;
        failing.seenTripArrives = false;
        Run const fallen = Once(failing);
        Run const ends = Once(failing, Mutant::TripFailEnds);
        c.Check(fallen.there && fallen.trips == 2 && fallen.failedTrips == 1 && !fallen.bySight &&
                    std::string_view(fallen.word) == "out_of_sight" &&
                    Across(fallen.tripAim, target.x, target.y) < 0.001f && !ends.there,
                "PA208b: a failed trip to a seen point goes on to the target's place, There without sight (mutant "
                "killed: the approach ends)");
        failing.fire = true;
        Run const fire = Once(failing);
        c.Check(!fire.there && fire.trips == 1 && fire.failedTrips == 1,
                "PA208b: a fire's failed trip to a seen point ends the approach");
        // a wedge east alone sees it, and not from where a bot stands (the rim): the trip's end is no seen point
        world.walls.push_back({0.3f, TWO_PI - 0.6f});
        world.rim = 3.0f;
        world.stretchAfterTrip = 1000.0f;
        Run const again = Once(world);
        Run const twice = Once(world, Mutant::TripsTwice);
        c.Check(again.trips == 1 && !again.there && twice.trips > 1,
                "PA207: still too long after its trip: no_path, no second trip (mutant killed)");
    }
    {
        // the ray from where the bot stands grazes a wall the grid point's clears: asked again once, There elsewhere
        World world = Plain();
        world.walls.push_back({0.02f, TWO_PI * 0.5f});
        world.rim = 1.6f;
        Run const run = Once(world);
        Run const kept = Once(world, Mutant::KeepBlind);
        c.Check(run.there && run.askedAgain == 1 && run.asks == 2 && !kept.there,
                "PA207: in reach but blind is not There: asked again with the blind points dropped, then There "
                "(mutant killed: the blind points kept)");
        // a wedge blind from everywhere a bot stands: the second blind arrival ends no_path
        World blind = Plain();
        blind.walls.push_back({0.25f, TWO_PI - 0.5f});
        blind.rim = 3.0f;
        Run const ends = Once(blind);
        Run const forever = Once(blind, Mutant::AskForever);
        c.Check(!ends.there && ends.askedAgain == 1 && ends.asks <= 2 && forever.askedAgain > 1,
                "PA207: blind again after the ask again: no_path (mutant killed: asked again every time)");
    }
    {
        World world = Plain();
        world.moves = 12.0f;
        Run const run = Once(world);
        c.Check(run.builds == 2 && run.there, "PA207: a target that moved beyond the reach: a new set, There");
        World hole = Plain();
        std::vector<P> kept;
        for (P const& place : hole.floor)
            if (Across(place, 0.0f, 0.0f) > SR::GreatestAcross(target) + 0.5f)
                kept.push_back(place);
        hole.floor = kept;
        Run const none = Once(hole);
        c.Check(
            none.verdict == SightVerdict::NoFloor && none.asks == 1 && std::string_view(none.word) != "out_of_sight",
            "PA207: no floor point asked is no floor, not out_of_sight: the ladder without points");
    }

    // the invariant's search over drawn worlds, and each mutant on the same worlds
    Exercised exercised;
    c.Check(SearchWorlds(Mutant::None, true, exercised) == 0, "PA208b: the invariant holds over every drawn world");
    c.Check(exercised.there > 0 && exercised.refused > 0 && exercised.unsighted > 0 && exercised.fallback > 0 &&
                exercised.tripFallback > 0 && exercised.noFloor > 0 && exercised.trips > 0 &&
                exercised.askedAgain > 0 && exercised.crowded > 0 && exercised.unreached > 0,
            "PA208b: the search met There, fires refused, targets used without sight (none sees, none walkable, a "
            "failed trip), no floor, trips, asks again, crowds and a fire's unreached floor");
    struct Broken
    {
        Mutant mutant;
        char const* name;
    };
    Broken const broken[] = {
        {Mutant::NearestTaken, "PA207 mutant killed: the region's nearest point taken with seen points"},
        {Mutant::RefuseUnseen, "PA208b mutant killed: a target no floor sees refused"},
        {Mutant::FireUnsighted, "PA208b mutant killed: a fire used without sight"},
        {Mutant::EmptyIsWhole, "PA208b mutant killed: an ask without sight with an empty list"},
        {Mutant::NoFallback, "PA208b mutant killed: seeing floor none of which is walkable ends no_path"},
        {Mutant::TripFailEnds, "PA208b mutant killed: a failed trip to a seen point ends the approach"},
        {Mutant::ArriveBlind, "PA207 mutant killed: an arrival without sight"},
        {Mutant::AskForever, "PA207 mutant killed: a blind arrival asks again every time"},
        {Mutant::AskForeverKeepBlind, "PA207 mutant killed: asked again every time from the same set"},
        {Mutant::TripsTwice, "PA207 mutant killed: a second trip"},
    };
    for (Broken const& mutant : broken)
    {
        Exercised ignored;
        c.Check(SearchWorlds(mutant.mutant, false, ignored) > 0, mutant.name);
    }
    std::printf(
        "PA208b invariant: %d worlds, %d There, %d fires refused, %d There unseen, %d There unwalked, %d There after "
        "a failed trip, %d no floor, %d trips, %d asks again, %d crowded, %d fires unreached\n",
        WORLDS, exercised.there, exercised.refused, exercised.unsighted, exercised.fallback, exercised.tripFallback,
        exercised.noFloor, exercised.trips, exercised.askedAgain, exercised.crowded, exercised.unreached);
}
}  // namespace Sighted
}  // namespace

int main()
{
    Counts counts;
    Suite(Real, GoTo::Carried, counts);
    Approaches(Real, GoTo::Carried, counts);
    Awaits(counts);
    Refusals(counts);
    Listed(counts);
    Roams(GoTo::RoamCarried, counts);
    Legs(GoTo::Carried, counts);
    Bounds(counts);
    Causes(counts);
    Sighted::Suite(counts);
    BeginRefused(GoTo::AfterBegin, counts);
    {
        Counts silent;
        silent.loud = false;
        BeginRefused(RefusedBeginGoesOn, silent);
        counts.Check(silent.failures > 0, "mutant killed: a refused begin still answers going");
    }

    struct Mutant
    {
        char const* name;
        DecideFn decide;
        CarriedFn carried;
    };
    Mutant const mutants[] = {
        {"mutant killed: steps 2 and 3 swapped (an end read before a refusal)", EndBeforeRefusal, GoTo::Carried},
        {"mutant killed: an end read twice", EndReadTwice, GoTo::Carried},
        {"mutant killed: the holder's own end left to read", HolderEndLeftToRead, GoTo::Carried},
        {"mutant killed: carried judged without the reach", Real, CarriedWithoutReach},
        {"mutant killed: a place on another map taken as a local piece", OtherMapLocal, GoTo::Carried},
        {"mutant killed: a refusal that still orders a move", RefusalMoves, GoTo::Carried},
        {"mutant killed: a near place not carried still orders a move", NotCarriedMoves, GoTo::Carried},
        {"mutant killed: the path query asked on every tick", QueryEveryTick, GoTo::Carried},
        {"mutant killed: an approach point not carried still ordered (a trip asked)", ApproachAsksTrip, GoTo::Carried},
        {"mutant killed: where no route starts, every start refused", RouteRefusalFirst, GoTo::Carried},
        {"mutant killed: where no route starts, a trip still asked", RouteRefusalIgnored, GoTo::Carried},
        {"mutant killed: an arrival holds wherever the bot has gone", ArrivalHoldsAnywhere, GoTo::Carried},
        {"mutant killed: an arrival judged by the place alone (a far one asks trip after trip)", ArrivalByPlaceAlone,
         GoTo::Carried},
    };
    for (Mutant const& mutant : mutants)
    {
        Counts silent;
        silent.loud = false;
        Suite(mutant.decide, mutant.carried, silent);
        Approaches(mutant.decide, mutant.carried, silent);
        counts.Check(silent.failures > 0, mutant.name);
    }
    {
        Counts silent;
        silent.loud = false;
        Approaches(Real, CarriedWithoutReach, silent);
        counts.Check(silent.failures > 0, "mutant killed: an approach takes the path's end beyond the reach");
    }
    struct RoamMutant
    {
        char const* name;
        RoamFn roam;
    };
    RoamMutant const roamMutants[] = {
        {"mutant killed: FARFROMPOLY accepted in the roam mask (a dropped sample ordered anyway)", OldRoamMask},
        {"mutant killed: a roam sample whose path ends short ordered anyway", RoamWithoutReach},
        {"mutant killed: a roam step that ends beside the bot ordered", RoamOnTheSpot},
    };
    for (RoamMutant const& mutant : roamMutants)
    {
        Counts silent;
        silent.loud = false;
        Roams(mutant.roam, silent);
        counts.Check(silent.failures > 0, mutant.name);
    }
    struct LegMutant
    {
        char const* name;
        CarriedFn leg;
    };
    LegMutant const legMutants[] = {
        {"mutant killed: FARFROMPOLY accepted in the leg's order (the old far walk's mask)", OldLegMask},
    };
    for (LegMutant const& mutant : legMutants)
    {
        Counts silent;
        silent.loud = false;
        Legs(mutant.leg, silent);
        counts.Check(silent.failures > 0, mutant.name);
    }

    RepickStep(GoTo::RepickStand, GoTo::MarksFailure, counts);
    {
        Counts silent;
        silent.loud = false;
        RepickStep(StandWithoutReach, GoTo::MarksFailure, silent);
        counts.Check(silent.failures > 0, "mutant killed: the stand point kept when the reach changes");
    }
    {
        Counts silent;
        silent.loud = false;
        RepickStep(StandEveryCall, GoTo::MarksFailure, silent);
        counts.Check(silent.failures > 0, "mutant killed: the stand point asked on every call");
    }
    {
        Counts silent;
        silent.loud = false;
        RepickStep(GoTo::RepickStand, MarksAlways, silent);
        counts.Check(silent.failures > 0, "mutant killed: the sight step's quiet flag off (a Stuck row and an avoid)");
    }
    GiveUpStep([](bool quiet, auto const& giveUp) { return GoTo::GiveUpWord(quiet, giveUp); }, counts);
    {
        Counts silent;
        silent.loud = false;
        GiveUpStep([](bool, auto const& giveUp) { return giveUp(); }, silent);
        counts.Check(silent.failures > 0, "mutant killed: a quiet order's give-up writes the Stuck row and the avoid");
    }

    ApproachOrders(RealOrder, counts);
    LocalCuts(RealCut, counts);
    {
        struct CutMutant
        {
            char const* name;
            CutFn cut;
        };
        CutMutant const cutMutants[] = {
            {"mutant killed: a local piece ordered to the place itself (onto the banker)", CutAtEnd},
            {"mutant killed: the order ends on the reach's rim, not inside it", CutOnRim},
        };
        for (CutMutant const& mutant : cutMutants)
        {
            Counts silent;
            silent.loud = false;
            LocalCuts(mutant.cut, silent);
            counts.Check(silent.failures > 0, mutant.name);
        }
    }
    {
        struct OrderMutant
        {
            char const* name;
            OrderFn order;
        };
        OrderMutant const orderMutants[] = {
            {"mutant killed: the order is the place (the path's end), not a point within the lookahead", OrderThePlace},
            {"mutant killed: the order kept at a point by the bot (a path that doubles back)", OrderWithoutSkip},
        };
        for (OrderMutant const& mutant : orderMutants)
        {
            Counts silent;
            silent.loud = false;
            ApproachOrders(mutant.order, silent);
            counts.Check(silent.failures > 0, mutant.name);
        }
    }

    // Pathing PA129: a place order whose place lies off the joined floor (a vendor's spawn behind its counter: the
    // search answers no_join, or no_end off every polygon) searches the region round the place and walks to its end;
    // a carried place, an approach, no floor under the bot, the node limit and a way beyond the bound do not
    {
        using Why = TravelWalk::ProbeWhy;
        counts.Check(GoTo::AsksPlaceRegion(true, false, Why::NoJoin) &&
                         GoTo::AsksPlaceRegion(true, false, Why::NoEnd) &&
                         GoTo::AsksPlaceRegion(true, false, Why::None),
                     "PA129: a place off the joined floor (no_join, no_end, a way short of it) gets a region end");
        counts.Check(
            !GoTo::AsksPlaceRegion(true, true, Why::None) && !GoTo::AsksPlaceRegion(false, false, Why::NoJoin) &&
                !GoTo::AsksPlaceRegion(true, false, Why::NoStart) && !GoTo::AsksPlaceRegion(true, false, Why::Nodes) &&
                !GoTo::AsksPlaceRegion(true, false, Why::TooLong),
            "PA129: no region for a carried place, an approach, no start, the node limit or a way too long");
    }

    // Pathing PA54, class C (PA53: the link order refused where the mesh joins), decided as today: no arm change
    // until PA58's trace lines show one. Taasginain (G312 3982>5158): a path from a start more than 7 yd off a polygon
    // (0x40 with 0x04), 23 points, its end 0.6 yd from the point: refused (the bot off the mesh is the off-mesh
    // recovery's)
    {
        counts.Check(!GoTo::Carried(0x44, 0.6f, TravelWalk::REACH_YARDS, 60.0f),
                     "PA54 class C: a 0x44 path ending 0.6 yd from its point is refused (as today)");
    }

    std::printf("go-to-selftest: %d/%d passed\n", counts.checks - counts.failures, counts.checks);
    return counts.failures == 0 ? 0 : 1;
}
