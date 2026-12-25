/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Consolidation-4 CN25c: where a route order stands (OrderState.h) against the notes of RouteGoal it is to replace.
//
// Random chains of plans, starts, ends, trips and interludes run on real goals (GoalApply::BotGoals) through the
// functions the service calls. Each function's result is told to MoveOrder as an event.
//
// The invariant. After every step the state MoveOrder keeps equals the state read from the notes (StateOf), and every
// event fits. Besides, after every fourth step each event is tried on a copy: one that does not fit changes nothing,
// one that fits is a row of the table below, and the target's end fits exactly when TargetEnded ends the order.
//
// The notes the state leaves out, because they are inert there:
//   - `replaced`, `toTargetEnd` and `left` without a running order, and `toTargetEnd` of an order that is not `held`
//     (a break leaves it set)
//   - `left` once a far goal started an order: that start does not clear it (StartFar has no NoteOrderBegun)
//   - `tripLeft`: it can mark a trip that no order holds, so it says nothing of an order
// Not played: a refused start of another goal, which restores the whole route (StartActive).

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "GoalInterface.h"
#include "OrderState.h"

namespace
{
using namespace Planner;
using namespace Planner::GoalApply;
using Event = OrderEvent;
using Phase = OrderPhase;

struct Counts
{
    int passed = 0;
    int failed = 0;

    void Check(bool pass, std::string const& name)
    {
        if (!pass)
            std::printf("FAIL %s\n", name.c_str());
        (pass ? passed : failed)++;
    }
};

struct Random
{
    std::uint32_t state;

    std::uint32_t Below(std::uint32_t bound)
    {
        state = state * 1664525 + 1013904223;
        return (state >> 8) % bound;
    }

    bool OneIn(std::uint32_t bound) { return Below(bound) == 0; }
    bool Percent(std::uint32_t share) { return Below(100) < share; }
};

constexpr std::size_t EVENTS = static_cast<std::size_t>(Event::Count);
constexpr std::array<char const*, EVENTS> EVENT_NAMES = {
    "given",       "far given", "stop given", "trip started", "trip arrived", "trip failed",
    "taken away",  "broken",    "come back",  "plan keeps",   "plan leaves",  "plan leaves at target end",
    "target done", "ended",     "dropped",    "goal started"};
constexpr std::array<char const*, 6> PHASE_NAMES = {"none",      "far trip", "under way",
                                                    "set aside", "leaving",  "waiting for a plan"};

struct Row
{
    Event event;
    Phase from;
    Phase to;

    bool operator<(Row const& other) const
    {
        return std::tie(event, from, to) < std::tie(other.event, other.from, other.to);
    }
};

// Every change of the phase there is
constexpr auto TABLE = std::to_array<Row>({
    {Event::Given, Phase::None, Phase::UnderWay},
    {Event::FarGiven, Phase::None, Phase::FarTrip},
    {Event::StopGiven, Phase::FarTrip, Phase::UnderWay},
    {Event::TripStarted, Phase::UnderWay, Phase::FarTrip},
    {Event::TripStarted, Phase::FarTrip, Phase::FarTrip},
    {Event::TripStarted, Phase::Leaving, Phase::Leaving},
    {Event::TripArrived, Phase::FarTrip, Phase::UnderWay},
    {Event::TripArrived, Phase::UnderWay, Phase::UnderWay},
    {Event::TripArrived, Phase::SetAside, Phase::UnderWay},
    {Event::TripArrived, Phase::Leaving, Phase::UnderWay},
    {Event::TripArrived, Phase::Leaving, Phase::Leaving},
    {Event::TripFailed, Phase::FarTrip, Phase::None},
    {Event::TakenAway, Phase::UnderWay, Phase::SetAside},
    {Event::TakenAway, Phase::FarTrip, Phase::SetAside},
    {Event::TakenAway, Phase::Leaving, Phase::SetAside},
    {Event::TakenAway, Phase::SetAside, Phase::SetAside},
    {Event::Broken, Phase::UnderWay, Phase::Leaving},
    {Event::Broken, Phase::FarTrip, Phase::Leaving},
    {Event::Broken, Phase::SetAside, Phase::SetAside},
    {Event::Broken, Phase::Leaving, Phase::Leaving},
    {Event::ComeBack, Phase::SetAside, Phase::UnderWay},
    {Event::ComeBack, Phase::SetAside, Phase::Leaving},
    {Event::ComeBack, Phase::SetAside, Phase::None},
    {Event::ComeBack, Phase::Leaving, Phase::None},
    {Event::ComeBack, Phase::Leaving, Phase::UnderWay},
    {Event::ComeBack, Phase::Leaving, Phase::Leaving},
    {Event::ComeBack, Phase::UnderWay, Phase::UnderWay},
    {Event::ComeBack, Phase::FarTrip, Phase::FarTrip},
    {Event::PlanKeeps, Phase::None, Phase::None},
    {Event::PlanKeeps, Phase::FarTrip, Phase::FarTrip},
    {Event::PlanKeeps, Phase::UnderWay, Phase::UnderWay},
    {Event::PlanKeeps, Phase::SetAside, Phase::SetAside},
    {Event::PlanKeeps, Phase::Leaving, Phase::UnderWay},
    {Event::PlanKeeps, Phase::Leaving, Phase::FarTrip},
    {Event::PlanKeeps, Phase::WaitingForPlan, Phase::None},
    {Event::PlanLeaves, Phase::UnderWay, Phase::Leaving},
    {Event::PlanLeaves, Phase::FarTrip, Phase::Leaving},
    {Event::PlanLeaves, Phase::SetAside, Phase::SetAside},
    {Event::PlanLeaves, Phase::Leaving, Phase::Leaving},
    {Event::PlanLeavesAtTargetEnd, Phase::UnderWay, Phase::Leaving},
    {Event::PlanLeavesAtTargetEnd, Phase::Leaving, Phase::Leaving},
    {Event::TargetFinished, Phase::Leaving, Phase::Leaving},
    {Event::TargetFinished, Phase::SetAside, Phase::SetAside},
    {Event::Ended, Phase::UnderWay, Phase::None},
    {Event::Ended, Phase::UnderWay, Phase::FarTrip},
    {Event::Ended, Phase::UnderWay, Phase::WaitingForPlan},
    {Event::Ended, Phase::FarTrip, Phase::None},
    {Event::Ended, Phase::SetAside, Phase::None},
    {Event::Ended, Phase::SetAside, Phase::FarTrip},
    {Event::Ended, Phase::SetAside, Phase::WaitingForPlan},
    {Event::Ended, Phase::Leaving, Phase::None},
    {Event::Ended, Phase::Leaving, Phase::FarTrip},
    {Event::Ended, Phase::Leaving, Phase::WaitingForPlan},
    {Event::Dropped, Phase::UnderWay, Phase::None},
    {Event::Dropped, Phase::UnderWay, Phase::FarTrip},
    {Event::Dropped, Phase::UnderWay, Phase::WaitingForPlan},
    {Event::Dropped, Phase::FarTrip, Phase::None},
    {Event::Dropped, Phase::SetAside, Phase::None},
    {Event::Dropped, Phase::SetAside, Phase::FarTrip},
    {Event::Dropped, Phase::SetAside, Phase::WaitingForPlan},
    {Event::Dropped, Phase::Leaving, Phase::None},
    {Event::Dropped, Phase::Leaving, Phase::FarTrip},
    {Event::Dropped, Phase::Leaving, Phase::WaitingForPlan},
    {Event::GoalStarted, Phase::None, Phase::None},
    {Event::GoalStarted, Phase::FarTrip, Phase::None},
    {Event::GoalStarted, Phase::UnderWay, Phase::None},
    {Event::GoalStarted, Phase::SetAside, Phase::None},
    {Event::GoalStarted, Phase::Leaving, Phase::None},
    {Event::GoalStarted, Phase::WaitingForPlan, Phase::None},
});

bool InTable(Row const& row)
{
    return std::any_of(TABLE.begin(), TABLE.end(),
                       [&row](Row const& other) { return !(row < other) && !(other < row); });
}

enum class Mutant : std::uint8_t
{
    None,
    LeavingForGood,
    TargetEndIsNow,
    ArrivalWithoutWait,
    GroupArrivalWaits,
    TargetWithoutLeave,
    UnfitMoves,
    BreakGivenAgain,
    WaitDropsBroken,
    EndForgetsWait,
    PlanKeepsWait,
    StopForgetsFarGoal,
    AsideForgetsLeave,
    ComeBackStaysAside,
    ComeBackKeepsPlan,
    FailedTripKept,
    DangerKeepsOrder,
    BreakUnmarked,
    LeavingForgetsTrip,
    PlanEndsAside,
    GoalKeepsOrder,
    Count
};

constexpr std::array<char const*, static_cast<std::size_t>(Mutant::Count)> MUTANT_NAMES = {
    "none",
    "a later plan does not reverse leaving",
    "leaving at the target's end is leaving now",
    "an arrival loses the wait for a plan",
    "a group's arrival waits for a plan",
    "a target's end moves an order that stays",
    "an unfit event changes the state",
    "a broken order is given again",
    "a broken order is dropped before the plan it waits for",
    "an end forgets the wait",
    "a plan does not end the wait",
    "a stop ends the far goal",
    "an order set aside forgets that it leaves",
    "an order come back stays aside",
    "an order come back forgets the plan that ends it at the target's end",
    "a failed trip keeps the far goal",
    "a dropped order stays",
    "a break leaves no mark",
    "leaving forgets the group's trip",
    "a plan brings an order back",
    "another goal keeps the order"};

// MoveOrder with one planted fault
bool Move(Mutant mutant, OrderState& state, Event event)
{
    OrderState const before = state;
    bool const fits = MoveOrder(state, event);
    switch (mutant)
    {
        case Mutant::LeavingForGood:
            if (event == Event::PlanKeeps)
                state.leave = before.leave;
            break;
        case Mutant::TargetEndIsNow:
            if (fits && event == Event::PlanLeavesAtTargetEnd)
                state.leave = OrderLeave::Now;
            break;
        case Mutant::ArrivalWithoutWait:
            if (fits && event == Event::TripArrived)
                state.goal = Phase::None;
            break;
        case Mutant::GroupArrivalWaits:
            if (fits && event == Event::TripArrived)
                state.goal = Phase::WaitingForPlan;
            break;
        case Mutant::TargetWithoutLeave:
            if (event == Event::TargetFinished && state.HasOrder())
            {
                state.leave = OrderLeave::Now;
                return true;
            }
            break;
        case Mutant::UnfitMoves:
            if (!fits)
                state = {};
            break;
        case Mutant::BreakGivenAgain:
            if (event == Event::ComeBack && fits && !state.HasOrder())
                state.order = Phase::UnderWay;
            break;
        case Mutant::WaitDropsBroken:
            if (event == Event::ComeBack && before.goal == Phase::WaitingForPlan && before.leave == OrderLeave::Now)
                state = {Phase::None, Phase::WaitingForPlan};
            break;
        case Mutant::EndForgetsWait:
            if (event == Event::Ended && fits)
                state = {};
            break;
        case Mutant::PlanKeepsWait:
            if (event == Event::PlanKeeps)
                state.goal = before.goal;
            break;
        case Mutant::StopForgetsFarGoal:
            if (event == Event::StopGiven && fits)
                state.goal = Phase::None;
            break;
        case Mutant::AsideForgetsLeave:
            if (event == Event::TakenAway && fits)
                state.leave = OrderLeave::Stays;
            break;
        case Mutant::ComeBackStaysAside:
            if (event == Event::ComeBack && state.HasOrder())
                state.aside = before.aside;
            break;
        case Mutant::ComeBackKeepsPlan:
            if (event == Event::ComeBack && state.HasOrder())
                state.leave = OrderLeave::Stays;
            break;
        case Mutant::FailedTripKept:
            if (event == Event::TripFailed)
                state = before;
            break;
        case Mutant::DangerKeepsOrder:
            if (event == Event::Dropped)
                state = before;
            break;
        case Mutant::BreakUnmarked:
            if (event == Event::Broken)
                state = before;
            break;
        case Mutant::LeavingForgetsTrip:
            if (event == Event::PlanLeaves && fits)
                state.order = Phase::UnderWay;
            break;
        case Mutant::PlanEndsAside:
            if (event == Event::PlanKeeps)
                state.aside = false;
            break;
        case Mutant::GoalKeepsOrder:
            if (event == Event::GoalStarted)
                state = before;
            break;
        default:
            break;
    }
    return fits;
}

// The state as the notes hold it. `farStarted`: `left` is of an order before the one a far goal started
OrderState StateOf(RouteGoal const& route, bool farStarted)
{
    OrderState state;
    state.goal = route.farOrder ? Phase::FarTrip : route.awaits ? Phase::WaitingForPlan : Phase::None;
    if (!route.running)
        return state;
    state.aside = route.left && !farStarted;
    bool const groupTrip = !state.aside && route.running->stop == QuestStopKind::Far && route.farStopTrips > 0 &&
                           route.farStopNode == route.running->node;
    state.order = groupTrip ? Phase::FarTrip : Phase::UnderWay;
    state.leave = route.replaced                    ? OrderLeave::Now
                  : route.toTargetEnd && route.held ? OrderLeave::AtTargetEnd
                                                    : OrderLeave::Stays;
    return state;
}

struct Totals
{
    std::uint64_t events{0};
    std::uint64_t probes{0};
    std::uint64_t wrongState{0};
    std::uint64_t unfit{0};
    std::uint64_t wrongProbe{0};
    std::uint64_t wrongHeld{0};  // `held` is not what the state and `next` say of it
    std::array<std::uint64_t, TABLE.size()> rows{};
    std::set<Row> unlisted;
    std::string firstWrong;

    std::uint64_t Wrong() const { return wrongState + unfit + wrongProbe; }
};

constexpr std::uint32_t QUESTS = 4;
constexpr std::uint32_t PLACES = 10;
constexpr std::uint32_t OTHER_MAP = 8;  // the places from here on lie on map 1
constexpr std::uint32_t FAR_STOPS = 3;  // the places below are the group's far stops
constexpr std::uint32_t SERVICE = 3;
constexpr std::uint32_t FAR_PLACES = 100;  // a far route's stop and its hand-ins: no near route has them

QuestOrder OrderOf(std::uint32_t place, std::uint32_t map)
{
    QuestOrder order;
    order.mapId = map;
    order.node = 1 + place;
    order.cell = order.node;
    order.word = place % 4 == 1 ? QuestOrderWord::HandIn : QuestOrderWord::Field;
    order.party = place % 5 == 4;
    order.expected = {{1 + place % QUESTS, order.word == QuestOrderWord::HandIn ? ORDER_HAND_IN : 0, 1}};
    return order;
}

QuestOrder NearOrder(std::uint32_t place)
{
    QuestOrder order = OrderOf(place, place >= OTHER_MAP);
    if (place < FAR_STOPS)
        order.stop = QuestStopKind::Far;
    else if (place == SERVICE)
        order.stop = QuestStopKind::Service;
    return order;
}

// One bot's chain
struct Run
{
    Run(std::uint32_t seed, Mutant planted, Totals& sums) : random{seed * 7919 + 17}, mutant(planted), totals(sums) {}

    void Play(std::uint32_t steps)
    {
        for (std::uint32_t step = 0; step < steps; ++step)
        {
            Step();
            Compare();
            if (step % 4 == 0)
                Probe();
        }
    }

    void Tell(Event event)
    {
        Phase const from = state.Phase();
        ++totals.events;
        if (!Move(mutant, state, event))
        {
            ++totals.unfit;
            Note("unfit", event, from);
            return;
        }
        Row const row{event, from, state.Phase()};
        for (std::size_t index = 0; index < TABLE.size(); ++index)
            if (!(row < TABLE[index]) && !(TABLE[index] < row))
                ++totals.rows[index];
        if (!InTable(row))
            totals.unlisted.insert(row);
        last = event;
    }

    void Note(char const* what, Event event, Phase from)
    {
        if (totals.firstWrong.empty())
            totals.firstWrong = std::string(what) + ": " + EVENT_NAMES[static_cast<std::size_t>(event)] + " from " +
                                PHASE_NAMES[static_cast<std::size_t>(from)];
    }

    void Compare()
    {
        RouteGoal const& route = goals.route;
        OrderState const old = StateOf(route, farStarted);
        if (!(state == old))
        {
            ++totals.wrongState;
            Note("state after", last, old.Phase());
            state = old;  // the chain goes on, so a fault counts where it happens
        }
        bool const kept = old.HasOrder() && old.goal == Phase::None && old.leave != OrderLeave::Now && !route.next;
        totals.wrongHeld += kept != route.held;
    }

    void Probe()
    {
        for (std::size_t index = 0; index < EVENTS; ++index)
        {
            Event const event = static_cast<Event>(index);
            OrderState probed = state;
            bool const fits = Move(mutant, probed, event);
            ++totals.probes;
            bool right = fits || probed == state;
            if (event == Event::TargetFinished)
            {
                std::optional<RouteGoal> route;  // a copy only where the answer can be yes
                if (goals.route.toTargetEnd)
                    route = goals.route;
                right = right && (route && TargetEnded(*route)) == fits;
            }
            if (!right)
            {
                ++totals.wrongProbe;
                Note("probe", event, state.Phase());
            }
            if (Row const row{event, state.Phase(), probed.Phase()}; fits && !InTable(row))
                totals.unlisted.insert(row);
        }
    }

    void Step()
    {
        std::uint32_t const pick = random.Below(100);
        if (random.OneIn(6))
            openQuests = random.Below(1U << QUESTS);
        // Rare in a chain without help: the trip back to a far stop whose order waits for its target's end
        bool const leavesFar = goals.route.toTargetEnd && goals.route.running &&
                               goals.route.running->stop == QuestStopKind::Far && !Works();
        if (leavesFar && random.Percent(60))
            runs ? WhileItRuns() : Start();
        else if (goals.route.toTargetEnd && random.Percent(20))  // the service's tick, whatever the bot does
        {
            if (TargetEnded(goals.route))
                Tell(Event::TargetFinished);
        }
        else if (goals.route.running && StateOf(goals.route, farStarted).goal != Phase::None && random.Percent(10))
        {
            BreakUnderWay();
            Lose();
        }
        else if (goals.route.toTargetEnd && Works() && random.Percent(40))
            Lose();
        else if (pick < 22)
            TakeOne();
        else if (pick < 25)
            NewGoal();
        else if (pick < 28)
            BreakUnderWay();
        else if (pick < 33)
            EndEqualOrder();
        else if (runs)
            WhileItRuns();
        else
            Start();
    }

    bool Open(QuestOrderNeed const& need) const { return openQuests >> (need.quest - 1) & 1; }

    std::function<bool(QuestOrderNeed const&)> OpenNeeds() const
    {
        return [quests = openQuests](QuestOrderNeed const& need) { return (quests >> (need.quest - 1) & 1) != 0; };
    }

    NodeMemory SomeMemory()
    {
        NodeMemory memory;
        if (random.Percent(20))
            memory.shut = {1 + random.Below(PLACES)};
        if (random.Percent(20))
            memory.danger = {{1 + random.Below(PLACES), 1000, 10}};
        if (random.Percent(5))
            memory.shut = {FAR_PLACES + 1 + random.Below(3)};
        if (goals.route.running && random.Percent(10))
            memory.danger = {{goals.route.running->node, 1000, 10}};
        return memory;
    }

    FailedAt Now() const
    {
        FailedAt at;
        at.nowMs = 1000;
        at.gameMs = 1000;
        at.level = 10;
        return at;
    }

    // The group's trip under way is a status of its own: no order runs in it
    bool GroupTrip() const { return runs && trip && goals.route.running && !goals.route.farOrder; }

    // The running order works at its place or walks there
    bool Works() const { return runs && !trip && goals.route.running; }

    void TakeOne()
    {
        auto plan = std::make_shared<Goals::GoalPlan>();
        std::uint32_t const stops = random.Below(5);
        for (std::uint32_t stop = 0; stop < stops; ++stop)
            plan->route.orders.push_back(NearOrder(random.Below(PLACES)));
        if (goals.route.running && !goals.route.farOrder && random.Percent(40))  // plans often keep the order
            plan->route.orders.insert(plan->route.orders.begin() + random.Below(stops + 1), *goals.route.running);
        Goals::RoutePlan away;
        away.orders = {OrderOf(FAR_PLACES, 1)};
        for (std::uint32_t stop = 1; stop <= random.Below(3); ++stop)
            away.handInStops.push_back(OrderOf(FAR_PLACES + stop, 0));
        plan->route.farRoutes = {std::move(away)};
        OrderAtPlan at;
        at.died = random.Percent(6);
        at.emptied = random.Percent(6);
        at.stalled = random.Percent(6);
        // A target in hand at the group's far stop, and that stop left for another, are rare in a chain without help
        bool const atFarStop = Works() && goals.route.running->stop == QuestStopKind::Far;
        at.share = random.Percent(atFarStop ? 90 : 45);
        at.targetInHand = at.share && Works() && random.Percent(atFarStop ? 90 : 60);
        at.open = OpenNeeds();
        at.memory = SomeMemory();
        at.mapId = map;
        at.leaves = random.Percent(80);
        at.inLog = [quests = random.Below(1U << QUESTS)](std::uint32_t quest)
        { return (quests >> (quest - 1) & 1) != 0; };
        at.trip = GroupTrip() ? goals.route.running->node : 0;
        at.zone = [](std::uint32_t node) { return 1 + node / 2; };
        TakePlan(goals, std::move(plan), 1000, std::move(at));
        RouteGoal const& route = goals.route;
        Tell(route.running && route.replaced ? Event::PlanLeaves
             : route.toTargetEnd             ? Event::PlanLeavesAtTargetEnd
                                             : Event::PlanKeeps);
    }

    void NewGoal()
    {
        BeginRun(goals, 1, 1);
        Tell(Event::GoalStarted);
        farStarted = runs = trip = false;
        if (random.Percent(50))
            StartFar();
        else
            Start();
    }

    // The status was reset and nobody told: the order is given again without a word that it was left
    void Lose()
    {
        if (!Works() || random.Percent(30))
            return;
        goals.run.outside = true;
        runs = false;
    }

    // Broken where nobody told that the bot was taken away
    void BreakUnderWay()
    {
        if (!goals.route.running)
            return;
        BreakOrder(goals.route);
        Tell(Event::Broken);
    }

    // An order given by a test at the running order's place ends or is taken away: the route reads it as its own
    void EndEqualOrder()
    {
        if (!goals.route.running)
            return;
        QuestOrder const order = *goals.route.running;
        if (random.Percent(GroupTrip() ? 50 : 20))
        {
            Leave(order);
            goals.run.outside = true;
        }
        else
        {
            EndRouteOrder(goals, order, QuestOrderEnd::Done, Now());
            Tell(Event::Ended);
        }
        runs = trip = false;  // that order's status ended the route's
    }

    void Leave(QuestOrder const& order)
    {
        NoteOrderLeft(goals, order, StatusEnd::Outcome::Interrupted, {map, 0.0f, 0.0f});
        farStarted = false;
        Tell(Event::TakenAway);
    }

    void WhileItRuns()
    {
        RouteGoal& route = goals.route;
        if (trip)
        {
            if (route.tripLeft && route.running && random.Percent(70))  // EndLeftTrip
            {
                route.tripLeft = 0;
                QuestOrder const order = *route.running;
                EndRouteOrder(goals, order, QuestOrderEnd::Replaced, Now(), false);
                Tell(Event::Ended);
            }
            goals.run.outside = random.Percent(55);
            goals.run.judged = !goals.run.outside;
            goals.run.lastOutcome = random.Percent(70) ? StatusEnd::Outcome::Arrived : StatusEnd::Outcome::TimedOut;
            runs = trip = false;
            return;
        }
        if (!route.running)
        {
            runs = false;
            return;
        }
        QuestOrder const order = *route.running;
        std::uint32_t const pick = random.Below(100);
        goals.run.outside = false;
        if (pick < 65)
        {
            goals.run.outside = true;
            Leave(order);
            if (random.Percent(25))
            {
                BreakOrder(route);
                Tell(Event::Broken);
            }
        }
        else if (pick < 70)  // as Lose
            goals.run.outside = true;
        else if (pick < 80)
        {
            FailRouteOrder(goals, order, StatusEnd::Outcome::Stuck, nullptr, Now());
            Tell(Event::Ended);
        }
        else
        {
            constexpr std::array<QuestOrderEnd, 4> ENDS{QuestOrderEnd::Done, QuestOrderEnd::Time, QuestOrderEnd::Dry,
                                                        QuestOrderEnd::Danger};
            QuestOrderEnd const end = route.replaced ? QuestOrderEnd::Replaced : ENDS[random.Below(ENDS.size())];
            EndRouteOrder(goals, order, end, Now(), random.Percent(70));
            Tell(Event::Ended);
        }
        runs = false;
    }

    // The start NextOrderOnMap gave was refused (OrderNotStarted). A kept order stands as before it was given again
    void Refused()
    {
        OrderNotStarted(goals);
        if (!goals.route.running)
            Tell(Event::Dropped);
        else if (goals.route.left)
        {
            farStarted = false;
            Tell(Event::TakenAway);
        }
    }

    void Begun(std::optional<QuestOrder> const& before, QuestOrder const& order, bool onTrip)
    {
        NoteOrderBegun(goals.route, before && SameOrder(*before, order), random.Percent(30), random.Percent(30));
        farStarted = false;
        runs = true;
        trip = onTrip;
        goals.run.outside = false;
    }

    // StartRoute
    void Start()
    {
        if (goals.route.farOrder)
        {
            StartFar();
            return;
        }
        if (random.OneIn(8))
            map = 1 - map;
        RouteGoal const old = goals.route;
        std::optional<QuestOrder> const before = old.replaced ? std::nullopt : old.running;
        RouteNext const next = NextOrderOnMap(goals, OpenNeeds(), SomeMemory(), map, random.Percent(80));
        RouteGoal const& route = goals.route;
        bool given = next.step == RouteStep::Order;
        if (old.running)
        {
            bool const again = given && SameOrder(*old.running, *route.running) && (!old.held || route.held);
            if (old.awaits ? given : old.replaced || again)
            {
                Tell(Event::ComeBack);
                given = given && !old.awaits && old.replaced;
            }
            else
                Tell(Event::Dropped);
        }
        if (given)
            Tell(Event::Given);
        if (next.step != RouteStep::Order)
            return;
        QuestOrder const order = *next.order;
        if (order.stop == QuestStopKind::Far)
        {
            StartFarStop(order, before);
            return;
        }
        if (random.Percent(20))
            Refused();
        else
            Begun(before, order, false);
    }

    void StartFarStop(QuestOrder const& order, std::optional<QuestOrder> const& before)
    {
        bool const counted = goals.route.farStopNode == order.node && goals.route.farStopTrips > 0;
        FarStopNext const next = NextFarStop(goals, order, random.Percent(30));
        if (next.step == FarStopStep::Failed)
        {
            EndRouteOrder(goals, order, QuestOrderEnd::Time, Now(), false);
            Tell(Event::Ended);
            return;
        }
        bool const refused = random.Percent(15);
        if (next.step == FarStopStep::Trip)
        {
            if (refused)
            {
                FarStopTripNotStarted(goals);
                Refused();
                return;
            }
            Tell(Event::TripStarted);
            Begun(before, order, true);
            return;
        }
        if (counted)
            Tell(Event::TripArrived);
        if (refused)
            Refused();
        else
            Begun(before, order, false);
    }

    void StartFar()
    {
        while (true)
        {
            RouteGoal const old = goals.route;
            bool const there = random.Percent(10);
            RouteNext const next =
                NextFar(goals, FAR_PLACES + 1, SomeMemory(), [there](QuestOrder const&) { return there; }, Now());
            RouteGoal const& route = goals.route;
            if (!old.farOrder)
            {
                if (next.step == RouteStep::Done)
                    return;
                Tell(Event::FarGiven);
            }
            bool const refused = random.Percent(20);
            if (next.step == RouteStep::Order)
            {
                Tell(Event::TripArrived);
                if (refused)
                {
                    goals.route.running.reset();
                    Tell(Event::Dropped);
                    return;
                }
                farStarted = runs = true;
                trip = false;
                return;
            }
            bool const again = next.step == RouteStep::Stop && old.running && route.stopGiven == old.stopGiven + 1;
            if (again)
                Tell(Event::ComeBack);
            else if (old.running)
                Tell(Event::Dropped);
            if (next.step == RouteStep::Done)
            {
                Tell(Event::TripFailed);
                return;
            }
            if (next.step == RouteStep::Trip)
            {
                if (refused)
                    FarTripNotStarted(goals);
                runs = trip = !refused;
                goals.run.outside = false;
                return;
            }
            if (!again)
                Tell(Event::StopGiven);
            if (!refused)
            {
                farStarted = runs = true;
                trip = false;
                return;
            }
            goals.route.running.reset();
            Tell(Event::Dropped);
        }
    }

    Random random;
    Mutant mutant;
    Totals& totals;
    BotGoals goals;
    OrderState state;
    Event last{Event::GoalStarted};
    std::uint32_t map{0};
    std::uint32_t openQuests{(1U << QUESTS) - 1};
    bool runs{false};  // a status holds the running order or the trip
    bool trip{false};  // that status is a far goal's or the group's trip
    bool farStarted{false};
};

Totals PlayAll(std::uint32_t seeds, Mutant mutant)
{
    constexpr std::uint32_t STEPS = 500;
    Totals totals;
    for (std::uint32_t seed = 1; seed <= seeds; ++seed)
        Run(seed, mutant, totals).Play(STEPS);
    return totals;
}
}  // namespace

int main()
{
    constexpr std::uint32_t SEEDS = 4000;
    constexpr std::uint32_t MUTANT_SEEDS = 100;
    constexpr std::uint64_t EXERCISED = 100;  // a row met less often is not tested
    Counts counts;
    Totals const totals = PlayAll(SEEDS, Mutant::None);
    std::printf("%llu events, %llu probes\n", static_cast<unsigned long long>(totals.events),
                static_cast<unsigned long long>(totals.probes));
    if (!totals.firstWrong.empty())
        std::printf("first wrong: %s\n", totals.firstWrong.c_str());
    counts.Check(totals.wrongState == 0, "the state is what the notes say: " + std::to_string(totals.wrongState));
    counts.Check(totals.unfit == 0, "every event told fits: " + std::to_string(totals.unfit));
    counts.Check(totals.wrongProbe == 0,
                 "an event that does not fit changes nothing, a target's end fits as "
                 "TargetEnded: " +
                     std::to_string(totals.wrongProbe));
    counts.Check(totals.wrongHeld == 0,
                 "`held` is a near order that is not to leave now, before the route's first "
                 "place: " +
                     std::to_string(totals.wrongHeld));
    for (Row const& row : totals.unlisted)
        std::printf("  not in the table: %s, %s -> %s\n", EVENT_NAMES[static_cast<std::size_t>(row.event)],
                    PHASE_NAMES[static_cast<std::size_t>(row.from)], PHASE_NAMES[static_cast<std::size_t>(row.to)]);
    counts.Check(totals.unlisted.empty(), "the table lists every change of the phase");
    for (std::size_t index = 0; index < TABLE.size(); ++index)
    {
        Row const& row = TABLE[index];
        std::string const name = std::string(EVENT_NAMES[static_cast<std::size_t>(row.event)]) + ", " +
                                 PHASE_NAMES[static_cast<std::size_t>(row.from)] + " -> " +
                                 PHASE_NAMES[static_cast<std::size_t>(row.to)];
        std::printf("  %-58s %llu\n", name.c_str(), static_cast<unsigned long long>(totals.rows[index]));
        counts.Check(totals.rows[index] >= EXERCISED, name + " is exercised");
    }
    for (std::size_t mutant = 1; mutant < static_cast<std::size_t>(Mutant::Count); ++mutant)
    {
        std::uint64_t const caught = PlayAll(MUTANT_SEEDS, static_cast<Mutant>(mutant)).Wrong();
        counts.Check(caught > 0, std::string("mutant caught: ") + MUTANT_NAMES[mutant]);
        std::printf("  mutant: %-70s %llu\n", MUTANT_NAMES[mutant], static_cast<unsigned long long>(caught));
    }
    std::printf("order state selftest: %d passed, %d failed\n", counts.passed, counts.failed);
    return counts.failed ? 1 : 0;
}
