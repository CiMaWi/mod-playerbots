/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Consolidation-4 CN25c: where a route order stands (OrderState.h).
//
// The table. GRID holds the whole answer of MoveOrder: every state an order can be in, and where each event leads. Each
// planted fault (Mutant) changes a cell.
//
// The chains. Random plans, starts, ends, trips and interludes run on real goals (GoalApply::BotGoals) through the
// functions the service calls. Every event they tell fits, the state agrees with the order and the trip the route
// holds, and the chains meet every state of the table.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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

constexpr std::size_t EVENTS = static_cast<std::size_t>(Event::Count);

// A state in four letters. The goal: F far trip, W waits for a plan. The order: U under way, T on the group's trip.
// L leaves now, l at the target's end. A set aside
std::string CodeOf(OrderState const& state)
{
    std::string code = "....";
    code[0] = state.goal == Phase::FarTrip ? 'F' : state.goal == Phase::WaitingForPlan ? 'W' : '.';
    code[1] = state.order == Phase::UnderWay ? 'U' : state.order == Phase::FarTrip ? 'T' : '.';
    code[2] = state.leave == OrderLeave::Now ? 'L' : state.leave == OrderLeave::AtTargetEnd ? 'l' : '.';
    code[3] = state.aside ? 'A' : '.';
    return code;
}

OrderState StateOf(std::string_view code)
{
    OrderState state;
    state.goal = code[0] == 'F' ? Phase::FarTrip : code[0] == 'W' ? Phase::WaitingForPlan : Phase::None;
    state.order = code[1] == 'U' ? Phase::UnderWay : code[1] == 'T' ? Phase::FarTrip : Phase::None;
    state.leave = code[2] == 'L' ? OrderLeave::Now : code[2] == 'l' ? OrderLeave::AtTargetEnd : OrderLeave::Stays;
    state.aside = code[3] == 'A';
    return state;
}

// clang-format off
// The state, then the state after each event in the order of OrderEvent; ----: the event does not fit
constexpr auto GRID = std::to_array<std::string_view>({
    //     given far  stop star arri fail away brok back keep leav targ done end  drop
    "....: .U.. F... ---- ---- ---- ---- ---- ---- ---- .... ---- ---- ---- ---- ----",
    ".U..: ---- ---- ---- .T.. .U.. ---- .U.A .UL. .U.. .U.. .UL. .Ul. ---- .... ....",
    ".U.A: ---- ---- ---- ---- ---- ---- .U.A .ULA .U.. .U.A .ULA ---- ---- .... ....",
    ".Ul.: ---- ---- ---- .Tl. .Ul. ---- .UlA .UL. .Ul. .U.. .UL. .Ul. .UL. .... ....",
    ".UlA: ---- ---- ---- ---- ---- ---- .UlA .ULA .Ul. .U.A .ULA ---- .ULA .... ....",
    ".UL.: ---- ---- ---- .TL. .UL. ---- .ULA .UL. .... .U.. .UL. .Ul. ---- .... ....",
    ".ULA: ---- ---- ---- ---- ---- ---- .ULA .ULA .... .U.A .ULA ---- ---- .... ....",
    ".T..: ---- ---- ---- .T.. .U.. ---- .U.A .TL. .T.. .T.. .TL. ---- ---- .... ....",
    ".Tl.: ---- ---- ---- .Tl. .Ul. ---- .UlA .TL. .Tl. .T.. .TL. ---- .TL. .... ....",
    ".TL.: ---- ---- ---- .TL. .UL. ---- .ULA .TL. .... .T.. .TL. ---- ---- .... ....",
    "F...: ---- ---- FU.. ---- WU.. .... ---- ---- ---- F... ---- ---- ---- ---- ----",
    "FU..: ---- ---- ---- ---- WU.. ---- FU.A FUL. FU.. FU.. ---- ---- ---- F... F...",
    "FU.A: ---- ---- ---- ---- WU.. ---- FU.A FULA FU.. FU.A ---- ---- ---- F... F...",
    "FUL.: ---- ---- ---- ---- WU.. ---- FULA FUL. FUL. FU.. ---- ---- ---- F... F...",
    "FULA: ---- ---- ---- ---- WU.. ---- FULA FULA FUL. FU.A ---- ---- ---- F... F...",
    "W...: ---- ---- ---- ---- ---- ---- ---- ---- ---- .... ---- ---- ---- ---- ----",
    "WU..: ---- ---- ---- ---- ---- ---- WU.A WUL. WU.. .U.. .UL. .Ul. ---- W... W...",
    "WU.A: ---- ---- ---- ---- ---- ---- WU.A WULA WU.. .U.A .ULA ---- ---- W... W...",
    "WUL.: ---- ---- ---- ---- ---- ---- WULA WUL. WU.. .U.. .UL. .Ul. ---- W... W...",
    "WULA: ---- ---- ---- ---- ---- ---- WULA WULA WU.. .U.A .ULA ---- ---- W... W...",
});
// clang-format on

constexpr std::size_t CODE_STEP = 5;  // a code and its space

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
    "a plan brings an order back"};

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
        default:
            break;
    }
    return fits;
}

// The cells of the grid the function answers otherwise
std::size_t WrongCells(Mutant mutant)
{
    std::size_t wrong = 0;
    for (std::string_view const row : GRID)
        for (std::size_t event = 0; event < EVENTS; ++event)
        {
            OrderState state = StateOf(row);
            bool const fits = Move(mutant, state, static_cast<Event>(event));
            std::string const code = CodeOf(state);
            std::string_view const expected = row.substr((event + 1) * CODE_STEP + 1, 4);
            bool const right = expected == "----" ? !fits && code == row.substr(0, 4) : fits && code == expected;
            wrong += right ? 0 : 1;
            if (!right && mutant == Mutant::None)
                std::printf("  %s, %s: %s %s\n", std::string(row.substr(0, 4)).c_str(),
                            OrderEventName(static_cast<Event>(event)), fits ? "fits" : "does not fit", code.c_str());
        }
    return wrong;
}

constexpr std::uint32_t QUESTS = 4;
constexpr std::uint32_t PLACES = 10;
constexpr std::uint32_t OTHER_MAP = 8;  // the places from here on lie on map 1
constexpr std::uint32_t FAR_STOPS = 3;  // the places below are the group's far stops
constexpr std::uint32_t SERVICE = 3;
constexpr std::uint32_t FAR_PLACES = 100;  // a far route's stop and its hand-ins: no near route has them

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
struct Chain
{
    explicit Chain(std::uint32_t seed) : random{seed * 7919 + 17}
    {
        goals.slot.Set(RouteGoalOf(0));
        goals.run.running = true;
    }

    static Active RouteGoalOf(std::uint32_t target)
    {
        Active goal;
        goal.kind = Goals::GoalKind::Quest;
        goal.target = target;
        goal.targetType = Goals::TargetType::Route;
        goal.reason = Goals::ROUTE_REASON;
        return goal;
    }

    void Step()
    {
        std::uint32_t const pick = random.Below(100);
        if (random.OneIn(6))
            openQuests = random.Below(1U << QUESTS);
        // Rare in a chain without help: the trip back to a far stop whose order waits for its target's end
        bool const leavesFar = goals.route.state.leave == OrderLeave::AtTargetEnd &&
                               goals.route.running->stop == QuestStopKind::Far && !Works();
        if (random.OneIn(40))
            goals.routeDues.switchWaits = true;  // a plan deferred a switch
        if (leavesFar && random.Percent(60))
            runs ? WhileItRuns() : Start();
        else if (random.Percent((goals.route.state.leave == OrderLeave::AtTargetEnd)
                                    ? 20
                                    : 2))  // the service's tick, whatever the bot does
            TargetEnded(goals);
        else if (goals.route.running && (goals.route.trip.alone || goals.route.state.AwaitsPlan()) &&
                 random.Percent(10))
        {
            BreakOrder(goals);  // nobody told that the bot was taken away
            Lose();
        }
        else if (goals.route.state.leave == OrderLeave::AtTargetEnd && Works() && random.Percent(40))
            Lose();
        else if (pick < 22)
            TakeOne();
        else if (pick < 25)
            NewGoal();
        else if (pick < 28)
            BreakOrder(goals);
        else if (pick < 33)
            EndEqualOrder();
        else if (runs)
            WhileItRuns();
        else
            Start();
    }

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
    bool GroupTrip() const { return runs && trip && goals.route.running && !goals.route.trip.alone; }

    // The running order works at its place or walks there
    bool Works() const { return runs && !trip && goals.route.running; }

    void TakeOne()
    {
        auto plan = std::make_shared<Goals::GoalPlan>();
        std::uint32_t const stops = random.Below(5);
        for (std::uint32_t stop = 0; stop < stops; ++stop)
        {
            plan->route.orders.push_back(NearOrder(random.Below(PLACES)));
            plan->route.orders.back().pricedMinutes = static_cast<float>(1 + random.Below(9));
        }
        if (goals.route.running && !goals.route.trip.alone && random.Percent(40))  // plans often keep the order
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
        at.stopNumber = at.share ? 1 + random.Below(3) : 0;
        at.targetInHand = Works() && random.Percent(atFarStop ? 90 : 60);
        at.open = OpenNeeds();
        at.memory = SomeMemory();
        at.mapId = map;
        at.leaves = random.Percent(80);
        at.inLog = [quests = random.Below(1U << QUESTS)](std::uint32_t quest)
        { return (quests >> (quest - 1) & 1) != 0; };
        at.trip = GroupTrip() ? goals.route.running->node : 0;
        at.zone = [](std::uint32_t node) { return 1 + node / 2; };
        bool const wasReplaced = OrderReplaced(goals);
        TakePlan(goals, std::move(plan), 1000, std::move(at));
        if (OrderReplaced(goals) && !wasReplaced)
            goals.routeDues.rowDue = true;
    }

    void NewGoal()
    {
        if (random.Percent(20))  // refused: the route goes on
        {
            StartFacts facts;
            facts.key = 77;
            facts.stallRule = false;
            StartActive(goals, Goals::GoalKind::Quest, Executor::Route, facts, []() { return false; });
            return;
        }
        BeginRun(goals, 1, 1);
        runs = trip = false;
        bool const far = random.Percent(50);
        goals.slot.Set(RouteGoalOf(far ? FAR_PLACES + 1 : 0));
        if (far)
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
            EndRouteOrder(goals, order, QuestOrderEnd::Done, Now());
        runs = trip = false;  // that order's status ended the route's
    }

    void Leave(QuestOrder const& order)
    {
        NoteOrderLeft(goals, order, StatusEnd::Outcome::Interrupted, {map, 0.0f, 0.0f});
        asideWrong += goals.route.state.aside ? 0 : 1;
    }

    void WhileItRuns()
    {
        auto& route = goals.route;
        if (trip)
        {
            if (route.trip.left && route.running && random.Percent(70))  // EndLeftTrip
            {
                route.trip.left = 0;
                QuestOrder const order = *route.running;
                EndRouteOrder(goals, order, QuestOrderEnd::Replaced, Now(), false);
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
                BreakOrder(goals);
        }
        else if (pick < 70)  // as Lose
            goals.run.outside = true;
        else if (pick < 80)
            FailRouteOrder(goals, order, StatusEnd::Outcome::Stuck, nullptr, Now());
        else
        {
            constexpr std::array<QuestOrderEnd, 4> ENDS{QuestOrderEnd::Done, QuestOrderEnd::Time, QuestOrderEnd::Dry,
                                                        QuestOrderEnd::Danger};
            QuestOrderEnd const end = OrderReplaced(goals) ? QuestOrderEnd::Replaced : ENDS[random.Below(ENDS.size())];
            EndRouteOrder(goals, order, end, Now(), random.Percent(70));
        }
        runs = false;
    }

    void Begun(std::optional<QuestOrder> const& before, QuestOrder const& order, bool onTrip)
    {
        if (random.OneIn(20))  // the start itself ended a status of the order
            Leave(order);
        NoteOrderBegun(goals, before && SameOrder(*before, order), random.Percent(30), random.Percent(30));
        if (onTrip)
            TellOrder(goals, OrderEvent::TripStarted);
        TakeRouteRow(goals);
        asideWrong += goals.route.state.aside ? 1 : 0;
        runs = true;
        trip = onTrip;
        goals.run.outside = false;
    }

    // StartRoute
    void Start()
    {
        if (goals.route.trip.alone)
        {
            StartFar();
            return;
        }
        if (random.OneIn(8))
            map = 1 - map;
        std::optional<QuestOrder> const before = OrderReplaced(goals) ? std::nullopt : goals.route.running;
        auto const next = NextOrderOnMap(goals, OpenNeeds(), SomeMemory(), map, random.Percent(80));
        if (next.step != RouteStep::Order)
            return;
        QuestOrder const order = *next.order;
        if (order.stop == QuestStopKind::Far)
            StartFarStop(order, before);
        else if (random.Percent(20))
            OrderNotStarted(goals);
        else
            Begun(before, order, false);
    }

    void StartFarStop(QuestOrder const& order, std::optional<QuestOrder> const& before)
    {
        TakeFarStop(goals, order);
        auto const next = NextFar(goals, {}, random.Percent(30), Now());
        if (next.step == RouteStep::Failed)
        {
            EndRouteOrder(goals, order, QuestOrderEnd::Time, Now(), false);
            return;
        }
        bool const onTrip = next.step == RouteStep::Trip;
        if (random.Percent(15))
        {
            if (onTrip)
                FarTripNotStarted(goals);
            OrderNotStarted(goals);
        }
        else
            Begun(before, order, onTrip);
    }

    void StartFar()
    {
        while (true)
        {
            bool const there = random.Percent(10);
            NodeMemory const memory = SomeMemory();
            if (!goals.route.trip.alone && !TakeFarOrder(goals, FAR_PLACES + 1, memory))
                return;
            auto const next = NextFar(goals, memory, there, Now());
            if (next.step == RouteStep::Done)
                return;
            bool const refused = random.Percent(20);
            if (next.step == RouteStep::Trip)
            {
                if (refused)
                    FarTripNotStarted(goals);
                runs = trip = !refused;
                goals.run.outside = false;
                return;
            }
            if (!refused)
            {
                if (random.OneIn(20))  // as in Begun
                    Leave(QuestOrder(*next.order));
                NoteAtWork(goals);
                asideWrong += goals.route.state.aside ? 1 : 0;
                runs = true;
                trip = false;
                return;
            }
            DropOrder(goals);
            if (next.step == RouteStep::Order)
                return;
        }
    }

    Random random;
    BotGoals goals;
    std::uint32_t map{0};
    std::uint32_t openQuests{(1U << QUESTS) - 1};
    bool runs{false};             // a status holds the running order or the trip
    bool trip{false};             // that status is a far goal's or the group's trip
    std::uint64_t asideWrong{0};  // orders left and not set aside, or begun and still set aside
};

// The state says the same as the order and the trips the route holds
bool Agrees(RouteGoal const& route)
{
    OrderState const& state = route.state;
    bool const onGroupTrip =
        route.running && route.running->stop == QuestStopKind::Far && !route.trip.alone && route.trip.trips > 0;
    return state.HasOrder() == route.running.has_value() && (state.goal == Phase::FarTrip) == route.trip.alone &&
           (state.HasOrder() || (state.leave == OrderLeave::Stays && !state.aside)) &&
           (state.order != Phase::FarTrip || onGroupTrip) && (!state.aside || route.left);
}
}  // namespace

int main()
{
    constexpr std::uint32_t SEEDS = 2000;
    constexpr std::uint32_t STEPS = 500;
    constexpr std::uint64_t EXERCISED = 100;  // a state met less often is not tested
    Counts counts;
    std::size_t const wrongCells = WrongCells(Mutant::None);
    counts.Check(wrongCells == 0, "every state and event as the grid says: " + std::to_string(wrongCells));
    for (std::size_t mutant = 1; mutant < static_cast<std::size_t>(Mutant::Count); ++mutant)
        counts.Check(WrongCells(static_cast<Mutant>(mutant)) > 0,
                     std::string("mutant caught: ") + MUTANT_NAMES[mutant]);

    std::uint64_t unfit = 0;
    std::uint64_t disagrees = 0;
    std::uint64_t unlisted = 0;
    std::uint64_t asideWrong = 0;
    std::array<std::uint64_t, GRID.size()> met{};
    for (std::uint32_t seed = 1; seed <= SEEDS; ++seed)
    {
        Chain chain(seed);
        for (std::uint32_t step = 0; step < STEPS; ++step)
        {
            chain.Step();
            for (UnfitEvent const& event : chain.goals.unfitEvents)
                if (!unfit++)
                    std::printf("  first unfit: %s, %s\n", OrderPhaseName(event.phase), OrderEventName(event.event));
            chain.goals.unfitEvents.clear();
            disagrees += Agrees(chain.goals.route) ? 0 : 1;
            std::string const code = CodeOf(chain.goals.route.state);
            auto const row = std::find_if(GRID.begin(), GRID.end(),
                                          [&code](std::string_view listed) { return listed.substr(0, 4) == code; });
            if (row == GRID.end())
                ++unlisted;
            else
                ++met[static_cast<std::size_t>(row - GRID.begin())];
        }
        asideWrong += chain.asideWrong;
    }
    counts.Check(unfit == 0, "every event the route goal tells fits: " + std::to_string(unfit));
    counts.Check(disagrees == 0, "the state agrees with the order and the trips held: " + std::to_string(disagrees));
    counts.Check(asideWrong == 0, "an order left is set aside, one begun is at work: " + std::to_string(asideWrong));
    counts.Check(unlisted == 0, "the grid lists every state: " + std::to_string(unlisted));
    for (std::size_t row = 0; row < GRID.size(); ++row)
    {
        std::string const code(GRID[row].substr(0, 4));
        std::printf("  %s %llu\n", code.c_str(), static_cast<unsigned long long>(met[row]));
        counts.Check(met[row] >= EXERCISED, "the chains meet " + code);
    }
    std::printf("order state selftest: %d passed, %d failed\n", counts.passed, counts.failed);
    return counts.failed ? 1 : 0;
}
