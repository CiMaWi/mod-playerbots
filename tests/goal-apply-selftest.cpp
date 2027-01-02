/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Offline proof of applying the planner's goals (travel plan WT16, GoalInterface.h): who the planner leads (the pinned
// table, questing WQ6e), source precedence, the ticket match, the idle step's fallback reasons and bounded wait, the
// interlude's return, the executors (each quest option to what it names), the one stall rule of every goal the planner
// starts (keys, the log signature without XP, the loops of a stalled goal and a move it ends), the ends from
// outside it does not judge (change 2, CS14e), the planned point of interest, and that every block ends (questing WQ6b:
// a search over every state of the blocks, with its mutants). Build (Git Bash, module root): clang-cl /std:c++20 /EHsc
// /W4 /WX /I src/Ai/World/Rpg tests/goal-apply-selftest.cpp

#include <algorithm>
#include <cstdio>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "ClassQuestRules.h"
#include "GoalInterface.h"
#include "GoalModelHarness.h"
#include "GoalModelLog.h"
#include "PlannerPoolTypes.h"
#include "QuestFailBook.h"
#include "QuestFieldExec.h"
#include "TestConstraints.h"
#include "WorldTravelRules.h"
#include "creature-mark-replay.h"

namespace
{
using namespace Planner;
using namespace Planner::GoalApply;

// A running order set by hand, without the start that gives it
void SetRunning(BotGoals& goals, QuestOrder const& order, OrderPhase goal = OrderPhase::None)
{
    goals.route.running = order;
    goals.route.state = {OrderPhase::UnderWay, goal};
}

// The running order goes on behind a route that begins elsewhere
bool HeldBehind(BotGoals const& goals)
{
    return OrderUnderWay(goals) && !goals.route.state.AwaitsPlan() && goals.route.next == 0;
}

// Such an order leaves once the executor's target ends
bool ToTargetEnd(BotGoals const& goals) { return goals.route.state.leave == OrderLeave::AtTargetEnd; }

// A plan taken when the order's (first) quest is in the log no more: nothing of the order is left
OrderAtPlan LeftLog(QuestOrder const& order)
{
    std::uint32_t const gone = order.expected.front().quest;
    OrderAtPlan at;
    at.inLog = [gone](std::uint32_t quest) { return quest != gone; };
    at.open = [gone](QuestOrderNeed const& need) { return need.quest != gone; };
    return at;
}

int passed = 0;
int failed = 0;

void Check(bool pass, char const* name)
{
    std::printf("%s %s\n", pass ? "PASS" : "FAIL", name);
    (pass ? passed : failed)++;
}

Active GoalOf(Goals::GoalKind kind, std::uint32_t target, Source source)
{
    Active goal;
    goal.kind = kind;
    goal.target = target;
    goal.source = source;
    return goal;
}

// A planner goal as GoalModel makes it: the route (target type route), a move
Active Typed(Goals::GoalKind kind, Goals::TargetType targetType, char const* reason, std::uint32_t target = 1)
{
    Active goal = GoalOf(kind, target, Source::Planner);
    goal.targetType = targetType;
    goal.reason = reason;
    return goal;
}

// A failure's first pause
constexpr std::uint32_t BLOCK = FailureBook::FIRST_PAUSE_MS;

// The cases of the stall rule's keys: the clock stands still at 0, the level is 0
bool MayStart(BotGoals const& goals, std::uint64_t key) { return GoalApply::MayStart(goals, key, 0, 0); }

void EndRun(BotGoals& goals, std::uint64_t log, std::uint64_t xp = 0) { GoalApply::EndRun(goals, log, xp, 0, 0); }

// The goals the book holds as stalled
std::size_t Stalls(BotGoals const& goals)
{
    return std::count_if(goals.failures.entries.begin(), goals.failures.entries.end(),
                         [](FailureBook::Entry const& entry)
                         { return entry.cause == FailureBook::Cause::GoalStalled; });
}

// Whether the interlude in the slot waits for its next try
bool Waits(BotGoals goals, std::uint64_t ms, std::uint8_t level = 0, std::uint64_t gold = 0)
{
    Active const goal = goals.slot.Query();
    return ErrandWaits(goals, goal, {ms, level, gold});
}

bool WaitsFor(BotGoals goals, Active const& goal, std::uint64_t ms, std::uint8_t level = 0, std::uint64_t gold = 0)
{
    return ErrandWaits(goals, goal, {ms, level, gold});
}

// WQ6b (CN24c: in the book): the stall loop with the clock running. A goal that ends without progress, or whose start
// is refused, may start again after 10, 20, 40, 80 and 80 min, each time with its one row; another goal's stall and a
// changed log free nothing
void StallsInTheBook()
{
    constexpr std::uint64_t KEY = 21;
    constexpr std::uint64_t OTHER = 22;
    constexpr std::uint64_t LOG = 7;
    constexpr std::uint8_t LEVEL = 5;
    for (bool const refused : {false, true})
    {
        BotGoals goals;
        std::uint64_t ms = 1000;
        bool right = true;
        for (std::uint64_t const times : {1, 2, 4, 8, 8})
        {
            StartResult const result = StartActive(goals, Goals::GoalKind::Grind, Executor::Grind,
                                                   {KEY, LOG, 0, true, ms, LEVEL}, [refused] { return !refused; });
            right = right && result == (refused ? StartResult::Refused : StartResult::Started);
            GoalApply::EndRun(goals, LOG, 0, ms, LEVEL);
            std::optional<StallRow> const row = std::exchange(goals.stallRow, std::nullopt);
            right = right && row && row->refused == refused;
            std::uint64_t const until = ms + times * BLOCK;
            int starts = 0;
            StartResult const early =
                StartActive(goals, Goals::GoalKind::Grind, Executor::Grind, {KEY, LOG + 1, 0, true, until - 1, LEVEL},
                            [&starts]
                            {
                                ++starts;
                                return true;
                            });
            right = right && early == StartResult::Stalled && !starts && !goals.stallRow &&
                    GoalApply::MayStart(goals, KEY, until, LEVEL) &&
                    GoalApply::MayStart(goals, KEY, until - 1, LEVEL + 1) &&
                    GoalApply::MayStart(goals, OTHER, until - 1, LEVEL);
            ms = until;
        }
        Check(right, refused ? "WQ6b: a goal whose start is refused waits 10, 20, 40, 80, 80 min, a row each time; a "
                               "changed log frees nothing (D1), a level does, another goal is free"
                             : "WQ6b: a goal that ends without progress waits 10, 20, 40, 80, 80 min, a row each "
                               "time; a changed log frees nothing (D1), a level does, another goal is free");
    }
    BotGoals goals;
    for (std::uint64_t const ms : {std::uint64_t{0}, std::uint64_t{BLOCK}})
    {
        BeginRun(goals, KEY, LOG);
        GoalApply::EndRun(goals, LOG, 0, ms, LEVEL);
    }
    BeginRun(goals, OTHER, LOG);
    GoalApply::EndRun(goals, LOG + 1, 0, 2 * BLOCK, LEVEL);
    bool const kept = !GoalApply::MayStart(goals, KEY, 2 * BLOCK, LEVEL);
    BeginRun(goals, KEY, LOG);
    GoalApply::EndRun(goals, LOG + 1, 0, 3 * BLOCK, LEVEL);
    bool const forgotten = !Stalls(goals);
    BeginRun(goals, KEY, LOG);
    GoalApply::EndRun(goals, LOG, 0, 4 * BLOCK, LEVEL);
    Check(kept && forgotten && GoalApply::MayStart(goals, KEY, 5 * BLOCK, LEVEL),
          "progress forgets the goal's own stalls and their count, never another goal's (D7; mutants: EndRun without "
          "Success, or a changed log clears the book)");
}

// CN.40: an order without a node is kept by its service's creature, else by its square, and passed over while it holds
void OrdersWithoutANode()
{
    using Word = QuestOrderWord;
    auto const at = [](std::uint32_t service, std::uint64_t cell)
    {
        QuestOrder order;
        order.word = Word::Way;
        order.stop = QuestStopKind::Service;
        order.serviceEntry = service;
        order.cell = cell;
        return order;
    };
    auto const planOf = [](std::vector<QuestOrder> orders)
    {
        auto plan = std::make_shared<Goals::GoalPlan>();
        plan->route.orders = std::move(orders);
        return plan;
    };
    auto const memory = [](BotGoals const& goals, std::uint64_t ms)
    { return HeldPlanMemory(goals, RememberedNodes(goals, 3, ms, static_cast<std::uint32_t>(ms))); };
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    QuestOrder const vendor = at(54, 9);
    QuestOrder const origin = at(0, 0);  // the square of map 0 whose key is 0
    QuestOrder const beside = at(0, 54);
    for (QuestOrder const& failing : {vendor, origin, beside})
    {
        bool right = true;
        BotGoals goals;
        std::uint64_t ms = 1000;
        for (std::uint64_t const times : {1, 2, 4, 8, 8})
        {
            TakePlan(goals, planOf({failing}), 1000);
            goals.route = {};
            RouteNext const next = AdvanceRoute(goals, anyOpen, memory(goals, ms));
            right = right && next.step == RouteStep::Order;
            right = right && EndRouteOrder(goals, failing, QuestOrderEnd::Time, {1, 0, ms, 3}, false) &&
                    std::exchange(goals.stallRow, std::nullopt).has_value();
            std::uint64_t const until = ms + times * BLOCK;
            NodeMemory const held = memory(goals, until - 1);
            for (QuestOrder const& order : {vendor, origin, beside})
                right = right && Remembered(held, order) ==
                                     (!order.serviceEntry && PlaceSubject(order) == PlaceSubject(failing));
            // The next plan names it again: a shop stop is given (CN.67), another is passed over for the one after it
            QuestOrder const after = at(77, 1);
            BotGoals again = goals;
            TakePlan(again, planOf({failing, after}), 2000);
            again.route = {};
            RouteNext const passes = AdvanceRoute(again, anyOpen, held);
            right = right && passes.order && passes.order->serviceEntry == (failing.serviceEntry ? 54u : 77u) &&
                    memory(goals, until).places.empty();
            ms = until;
        }
        SetRunning(goals, failing);
        EndRouteOrder(goals, failing, QuestOrderEnd::Done, {1, 0, ms - 1, 3});
        Check(right && goals.failures.entries.empty(),
              failing.serviceEntry ? "CN.40, CN.67: a failed service order is kept by its creature, and the group's "
                                     "next stop there is joined; done forgets it (mutants: no entry, the stop left out)"
              : failing.cell       ? "CN.40: a failed order without a service is kept by its square"
                                   : "CN.40: the square with key 0 is kept too (mutant: the key untagged)");
    }

    // CN.66: the member's own errand at its group's shop stop, failed or refused (EndService: Arrived) and done
    {
        auto const alone = [](Goals::ErrandPurpose purpose, bool vendorNear = false)
        {
            Goals::Option option;
            option.kind = Goals::GoalKind::Errand;
            option.target = 54;
            option.SetErrand(purpose, vendorNear);
            return FromOption(option, Source::Planner, 1000);
        };
        QuestOrder share = vendor;
        share.services =
            Goals::ErrandBit(WorldTravel::ErrandKind::Sell) | Goals::ErrandBit(WorldTravel::ErrandKind::Repair);
        BotGoals goals;
        SetRunning(goals, share);
        goals.facts.repair = Goals::NeedLevel::Pressing;
        EndRouteOrder(goals, share, QuestOrderEnd::Arrived, {1, 0, 1000, 3});
        bool const waits = WaitsFor(goals, alone(Goals::ErrandPurpose::BagsFull, true), 999 + BLOCK, 3) &&
                           WaitsFor(goals, alone(Goals::ErrandPurpose::Repair), 999 + BLOCK, 3) &&
                           !WaitsFor(goals, alone(Goals::ErrandPurpose::Repair), 1000 + BLOCK, 3) &&
                           !WaitsFor(goals, alone(Goals::ErrandPurpose::Training), 1001, 3);
        SetRunning(goals, share);
        goals.facts = {};
        goals.facts.Note(Goals::ErrandPurpose::BagsFull);
        EndRouteOrder(goals, share, QuestOrderEnd::Done, {1, 0, 2000, 3});
        Check(waits && !WaitsFor(goals, alone(Goals::ErrandPurpose::Repair), 2001, 3) && goals.failures.entries.empty(),
              "CN.66: a member's failed errand at its group's shop stop pauses that shop for an errand of its own, "
              "done forgets it (mutant: the group alone remembers)");
    }
}
}  // namespace

// Questing WQ18a: an order of a route in a cell of map 0, at the cell's own node (a route's order names its node)
QuestOrder OrderAt(std::int32_t cellX, std::int32_t cellY, QuestOrderWord word, std::vector<QuestOrderNeed> expected,
                   std::uint32_t mapId = 0)
{
    QuestOrder order;
    order.word = word;
    order.mapId = mapId;
    order.cell = FieldCellKey(mapId, cellX, cellY);
    order.x = (static_cast<float>(cellX) + 0.5f) * FIELD_CELL_YARDS;
    order.y = (static_cast<float>(cellY) + 0.5f) * FIELD_CELL_YARDS;
    order.expected = std::move(expected);
    order.minutes = 5.0f;
    order.node =
        1 + mapId * 1000000 + static_cast<std::uint32_t>(cellX + 500) * 1000 + static_cast<std::uint32_t>(cellY + 500);
    return order;
}

// An order's failure and the book's nodes at one time on both clocks, for a bot of level 0
FailedAt FailedWhen(std::uint64_t log, std::uint32_t ms) { return {log, ms, ms, 0}; }
NodeMemory NodesAt(BotGoals const& goals, std::uint32_t ms) { return RememberedNodes(goals, 0, ms, ms); }
// As a held plan's order is read by a bot in no party
NodeMemory AloneAt(BotGoals const& goals, std::uint32_t ms) { return HeldPlanMemory(goals, NodesAt(goals, ms)); }

std::shared_ptr<Goals::GoalPlan const> RouteOf(std::vector<QuestOrder> orders)
{
    auto plan = std::make_shared<Goals::GoalPlan>();
    plan->route.orders = std::move(orders);
    plan->route.worth = 100.0f;
    plan->route.minutes = 10.0f;
    return plan;
}

// The square's key (QuestOrderTypes.h), which the order's rows keep: floor, negative indices, round trip
void SquareKeys()
{
    Check(FieldCellOf(0.0f) == 0 && FieldCellOf(99.99f) == 0 && FieldCellOf(100.0f) == 1 && FieldCellOf(-0.01f) == -1 &&
              FieldCellOf(-100.0f) == -1 && FieldCellOf(-100.01f) == -2,
          "square key: a coordinate's cell is its floor over 100 yd, negative ones too");
    std::size_t wrong = 0;
    for (std::int32_t const cx : {-171, -2, -1, 0, 1, 170})
        for (std::int32_t const cy : {-170, -1, 0, 3, 171})
        {
            std::uint64_t const key = FieldCellKey(571, cx, cy);
            wrong += FieldMapOf(key) != 571 || FieldCellXOf(key) != cx || FieldCellYOf(key) != cy;
        }
    Check(!wrong, "square key: the key of a map and a cell decodes to them");
    Check(FieldCellKey(0, 0, 0) != FieldCellKey(1, 0, 0) && FieldCellKeyAt(1, -0.01f, 100.0f) == FieldCellKey(1, -1, 1),
          "square key: the map is part of the key, a point's key is its cell's");
}

// Questing WQ18a: the rules that walk a bot through its route (AdvanceRoute, EndOrder, the memory of a failed node,
// TakePlan's keep rule)
void RouteRules()
{
    constexpr std::uint32_t BLOCK_MS = 10 * 60 * 1000;
    constexpr std::uint64_t LOG0 = 11;
    constexpr std::uint64_t LOG1 = 12;
    constexpr std::uint64_t HUB_KEY = 40;
    using Word = QuestOrderWord;
    Active const routeGoal = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0);
    std::uint64_t const routeKey = GoalKey(routeGoal, Executor::Route);
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    auto const sameAs = [](RouteNext const& next, QuestOrder const& order)
    { return next.step == RouteStep::Order && next.order && SameOrder(*next.order, order); };

    {
        Reach const nowhere;
        Reach everywhere;
        everywhere.there = true;
        Check(ExecutorFor(routeGoal, nowhere) == Executor::Route &&
                  ExecutorFor(routeGoal, everywhere) == Executor::Route && RunsRoute(routeGoal) &&
                  !RunsRoute(Typed(Goals::GoalKind::Quest, Goals::TargetType::Default, Goals::ROUTE_REASON)) &&
                  !RunsRoute(Typed(Goals::GoalKind::Quest, Goals::TargetType::Camp, Goals::ROUTE_REASON, 0)),
              "route: its option runs the route executor wherever the bot is; a move named route does not "
              "(mutant: RoleOf by the reason word)");
        std::size_t keys = 0;
        std::size_t meet = 0;
        std::vector<std::uint64_t> orderKeys;
        for (std::uint32_t const map : {0u, 1u, 530u, 571u, 724u, 16383u})
            for (std::int32_t x = -400; x <= 400; x += 37)
                for (std::int32_t y = -400; y <= 400; y += 41)
                {
                    QuestOrder way = OrderAt(x, y, Word::Way, {}, map);
                    way.node = 0;  // a way or a test order at a point keeps its square's key
                    std::uint64_t const key = PlaceSubject(way).id;
                    ++keys;
                    meet += !(key & ORDER_STOP);
                    orderKeys.push_back(key);
                }
        std::sort(orderKeys.begin(), orderKeys.end());
        meet += std::adjacent_find(orderKeys.begin(), orderKeys.end()) != orderKeys.end();
        for (std::uint32_t executor = 0; executor <= static_cast<std::uint32_t>(Executor::Step); ++executor)
            for (std::uint32_t kind = 0; kind < static_cast<std::uint32_t>(Goals::GoalKind::Count); ++kind)
                for (std::uint32_t type = 0; type < static_cast<std::uint32_t>(Goals::TargetType::Count); ++type)
                    for (std::uint32_t const target : {0u, 1u, 0xFFFFFFFFu})
                    {
                        Active goal = GoalOf(static_cast<Goals::GoalKind>(kind), target, Source::Planner);
                        goal.targetType = static_cast<Goals::TargetType>(type);
                        std::uint64_t const key = GoalKey(goal, static_cast<Executor>(executor));
                        meet += IsRouteKey(key) != (static_cast<Executor>(executor) == Executor::Route);
                    }
        Check(keys > 1000 && meet == 0,
              "route: the ids of orders at a point are distinct and tagged, and only a route's goal key is a route's");
    }

    // AdvanceRoute over every set of open needs
    {
        QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}, {1, 1, 2}});
        QuestOrder const b = OrderAt(5, 0, Word::HandIn, {{2, ORDER_HAND_IN, 1}, {3, ORDER_TAKE, 1}});
        QuestOrder const c = OrderAt(9, 9, Word::Field, {{4, 0, 5}});
        std::vector<QuestOrder> const orders = {a, b, c};
        std::vector<QuestOrderNeed> needs;
        for (QuestOrder const& order : orders)
            needs.insert(needs.end(), order.expected.begin(), order.expected.end());
        std::size_t wrong = 0;
        std::size_t notDue = 0;
        std::size_t started = 0;
        for (std::uint32_t mask = 0; mask < (1u << needs.size()); ++mask)
        {
            auto const open = [&needs, mask](QuestOrderNeed const& need)
            {
                for (std::size_t i = 0; i < needs.size(); ++i)
                    if (needs[i] == need)
                        return ((mask >> i) & 1) != 0;
                return false;
            };
            std::vector<std::uint64_t> expected;
            for (QuestOrder const& order : orders)
                if (std::any_of(order.expected.begin(), order.expected.end(), open))
                    expected.push_back(order.cell);
            BotGoals goals;
            TakePlan(goals, RouteOf(orders), 1000);
            BeginRun(goals, routeKey, LOG0);
            std::vector<std::uint64_t> walked;
            bool freshBefore = goals.plan && !goals.planUsed;
            for (std::size_t step = 0; step <= orders.size(); ++step)
            {
                RouteNext const next = AdvanceRoute(goals, open, {});
                if (next.step == RouteStep::Done)
                    break;
                wrong += !next.order || !goals.route.running || !SameOrder(*goals.route.running, *next.order) ||
                         std::none_of(next.order->expected.begin(), next.order->expected.end(), open);
                walked.push_back(next.order->cell);
                ++started;
                freshBefore = freshBefore && !goals.planUsed;
                EndOrder(goals, QuestOrderEnd::Done, FailedWhen(LOG0, 2000));
            }
            wrong += walked != expected || goals.route.running.has_value() ||
                     AdvanceRoute(goals, open, {}).step != RouteStep::Done;
            IdleInput idle;
            idle.ready = true;
            idle.freshPlan = goals.plan && !goals.planUsed;  // PlannerService's IdleInput
            idle.jobComing = true;
            notDue += !freshBefore || DecideIdle(idle).action == IdleAction::Apply || (Stalls(goals) != 0);
        }
        Check(
            wrong == 0 && started > 0,
            "route: the next order is the next one with an expected need still open; an order with none open is never "
            "started; after the last the answer is done (mutant: the next order whatever is open)");
        Check(notDue == 0,
              "route: a done route leaves its plan used, so the idle step waits for a new plan instead of starting the "
              "old one again, and blocks nothing (mutant: planUsed untouched)");
    }

    // Groups-guilds WS18g (WS.65): the group's service stop in front of the member's route expects nothing and is
    // still given; its end goes on to the next order and does not give it again. A plain way expecting nothing is not
    {
        QuestOrder service = OrderAt(0, 0, Word::Way, {});
        service.node = 0;
        service.stop = QuestStopKind::Service;
        service.services = 1;
        QuestOrder const way = OrderAt(1, 0, Word::Way, {});
        QuestOrder const field = OrderAt(2, 0, Word::Field, {{1, 0, 3}});
        BotGoals goals;
        TakePlan(goals, RouteOf({service, way, field}), 1000);
        BeginRun(goals, routeKey, LOG0);
        bool const first = sameAs(AdvanceRoute(goals, anyOpen, {}), service);
        EndRouteOrder(goals, service, QuestOrderEnd::Arrived, FailedWhen(LOG0, 2000));
        bool const remembered = goals.stallRow.has_value();
        bool const next = sameAs(NextOrder(goals, anyOpen, {}), field);
        Check(first && next && !remembered && OwnEndGoesOn(QuestOrderEnd::Arrived, true),
              "route (WS18g): a service order is given with nothing expected, ends without a memory and is not "
              "given again; a plain way is passed over (mutant: AdvanceRoute passes the service order over)");
    }

    // Questing-3 QT25 (QT.11): a dry end remembers the order's node for the block time, and nothing else: an order
    // 60 yd off in the same square at another node and the node's own hand-in are still given, a field order there is
    // not
    {
        constexpr std::uint32_t start = 1000000;
        QuestOrder const x = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
        QuestOrder beside = OrderAt(0, 0, Word::Field, {{2, 0, 3}});
        beside.x += 60.0f;
        beside.node = x.node + 1;
        QuestOrder xField = x;  // a held plan's other field order at the same node
        xField.expected = {{3, 0, 3}};
        QuestOrder const xHandIn = OrderAt(0, 0, Word::HandIn, {{5, ORDER_HAND_IN, 1}});
        QuestOrder const otherMap = OrderAt(0, 0, Word::Field, {{4, 0, 3}}, 1);
        BotGoals goals;
        TakePlan(goals, RouteOf({x, beside, xField, xHandIn, otherMap}), 1000);
        BeginRun(goals, routeKey, LOG0);
        bool const first = sameAs(AdvanceRoute(goals, anyOpen, {}), x);
        StallGoal(goals, HUB_KEY, start - 1000, 0);
        bool const fresh = EndOrder(goals, QuestOrderEnd::Dry, FailedWhen(LOG1, start));
        // WQ18b: the memory's row, which the service writes at once (Planner::OnOrderEnd, NoteStalled)
        bool const dryRow = goals.stallRow && goals.stallRow->node == x.node;
        goals.stallRow.reset();
        NodeMemory const memory = NodesAt(goals, start);
        Check(first && fresh && dryRow && xHandIn.node == x.node && x.node != otherMap.node &&
                  memory.dry == std::vector<std::uint32_t>{x.node} && memory.shut.empty(),
              "route: an order that ended dry remembers its node as dry, the node in its row (mutant: EndOrder "
              "blocks nothing, or the route's key)");
        Check(Stalls(goals) == 1 && GoalApply::MayStart(goals, routeKey, start, 0) &&
                  GoalApply::MayStart(goals, HUB_KEY + 1, start, 0) && !GoalApply::MayStart(goals, HUB_KEY, start, 0),
              "route: the dry end blocks nothing else: not the route, no other goal, no other node");
        Check(NodesAt(goals, start + BLOCK_MS - 1) == memory && NodesAt(goals, start + BLOCK_MS) == NodeMemory{},
              "route: the node stays remembered for the block time and no longer");
        bool const besideNext = sameAs(AdvanceRoute(goals, anyOpen, memory), beside);
        EndOrder(goals, QuestOrderEnd::Done, FailedWhen(LOG1, start + 1));
        bool const handInNext = sameAs(AdvanceRoute(goals, anyOpen, memory), xHandIn);
        EndOrder(goals, QuestOrderEnd::Done, FailedWhen(LOG1, start + 1));
        bool const mapApart = sameAs(AdvanceRoute(goals, anyOpen, memory), otherMap);
        EndOrder(goals, QuestOrderEnd::Done, FailedWhen(LOG1, start + 2));
        Check(besideNext && handInNext && mapApart && AdvanceRoute(goals, anyOpen, memory).step == RouteStep::Done &&
                  NodesAt(goals, start + 2) == memory,
              "route: at a dry node a field order is never the next, its hand-in is; an order 60 yd off at another "
              "node and one on another map are (mutants: AdvanceRoute without the memory, the square rule)");
        // The route's goal ends with the log changed since its start: another goal's stall and the node stay (D1)
        GoalApply::EndRun(goals, LOG1, 0, start + 5000, 0);
        Check(NodesAt(goals, start + 5000) == memory && !GoalApply::MayStart(goals, HUB_KEY, start + 5000, 0) &&
                  !goals.stallRow,
              "route: the end of the route's goal after a changed log keeps the other goal's stall and the node");
    }
    {
        std::size_t blocked = 0;
        for (QuestOrderEnd const end : {QuestOrderEnd::Done, QuestOrderEnd::Arrived, QuestOrderEnd::Time,
                                        QuestOrderEnd::Replaced, QuestOrderEnd::NoEnder, QuestOrderEnd::EnderAway})
        {
            BotGoals goals;
            TakePlan(goals, RouteOf({OrderAt(0, 0, Word::Field, {{1, 0, 3}})}), 1000);
            BeginRun(goals, routeKey, LOG0);
            AdvanceRoute(goals, anyOpen, {});
            blocked +=
                EndOrder(goals, end, FailedWhen(LOG0, 5000)) || (Stalls(goals) != 0) || goals.route.running.has_value();
            GoalApply::EndRun(goals, LOG0, 0, 6000, 0);
            blocked += (Stalls(goals) != 0) || goals.stallRow.has_value();
        }
        BotGoals other;
        BeginRun(other, HUB_KEY, LOG0);
        GoalApply::EndRun(other, LOG0, 0, 6000, 0);
        Check(blocked == 0 && Stalls(other) && other.stallRow,
              "route: no other end of an order blocks anything, and a route's goal that ends without progress is not "
              "stalled as another goal's is (mutant: EndRun blocks the route's key)");
        BotGoals refused;
        StartFacts facts;
        facts.key = routeKey;
        facts.log = LOG0;
        facts.gameMs = 7000;
        StartResult const result =
            StartActive(refused, Goals::GoalKind::Quest, Executor::Route, facts, []() { return false; });
        StartFacts hub = facts;
        hub.key = HUB_KEY;
        BotGoals refusedHub;
        StartActive(refusedHub, Goals::GoalKind::Quest, Executor::Travel, hub, []() { return false; });
        Check(result == StartResult::Refused && !Stalls(refused) && !refused.stallRow && Stalls(refusedHub),
              "route: a refused start of the route blocks nothing either; another goal's still blocks its key");
    }

    // TakePlan: the order that is running goes on when the new route begins with it
    {
        QuestOrder const x = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
        QuestOrder const y = OrderAt(4, 0, Word::Field, {{2, 0, 3}});
        QuestOrder const z = OrderAt(8, 0, Word::Field, {{3, 0, 3}});
        QuestOrder refreshed = x;
        refreshed.expected = {{1, 0, 1}, {5, 0, 4}};
        refreshed.minutes = 3.0f;
        BotGoals goals;
        TakePlan(goals, RouteOf({x, y}), 1000);
        BeginRun(goals, routeKey, LOG0);
        bool const runs = sameAs(AdvanceRoute(goals, anyOpen, {}), x);
        PlanLook const first = TakePlan(goals, RouteOf({refreshed, z}), 2000);
        bool const kept = !goals.route.state.LeavesNow() && goals.route.running && SameOrder(*goals.route.running, x) &&
                          goals.route.running->minutes == x.minutes;
        auto const carries = [](BotGoals const& held, QuestOrder const& of)
        {
            auto const same = [](QuestOrderNeed const& a, QuestOrderNeed const& b)
            { return a == b && a.credits == b.credits; };
            return held.route.running &&
                   std::equal(held.route.running->expected.begin(), held.route.running->expected.end(),
                              of.expected.begin(), of.expected.end(), same);
        };
        QuestOrder const xElsewhere = OrderAt(12, 0, Word::Field, {{1, 0, 2}});  // x's quest at another place
        BotGoals behind;
        TakePlan(behind, RouteOf({x, y}), 1000);
        BeginRun(behind, routeKey, LOG0);
        AdvanceRoute(behind, anyOpen, {});
        PlanLook const later = TakePlan(behind, RouteOf({z, xElsewhere}), 2000);
        Check(kept && carries(goals, refreshed) && goals.route.running->walkMinutes == x.walkMinutes &&
                  KeptBy(goals, first) == OrderKept::First && KeptBy(behind, later) == OrderKept::Working &&
                  carries(behind, x),
              "kept: a running order the new route begins with takes that plan's needs, its stay as it was; one kept "
              "behind another first stop keeps its own (mutant: the needs of the plan that started it stay)");
        EndOrder(goals, QuestOrderEnd::Time, FailedWhen(LOG0, 3000));
        bool const walksOn = sameAs(AdvanceRoute(goals, anyOpen, {}), z);
        Check(runs && kept && walksOn,
              "route: a refreshed route that begins with the running order leaves it running and never starts it "
              "again; the walk goes on behind it (mutant: every plan starts the route from its first order)");

        // Questing-4 QU34 (rule 1): a walk under way and a fresh route with another first stop that still works its
        // quest: the walk goes on, and at its own end the fresh route's first order follows; the kept order's own place
        // in that route is passed over
        auto const walking = [&](std::vector<QuestOrder> fresh, OrderAtPlan const& at = {})
        {
            BotGoals held;
            TakePlan(held, RouteOf({x, y}), 1000);
            BeginRun(held, routeKey, LOG0);
            AdvanceRoute(held, anyOpen, {});
            TakePlan(held, RouteOf(std::move(fresh)), 2000, at);
            return held;
        };
        BotGoals moved = walking({y, z, x});
        bool const goesOn = !moved.route.state.LeavesNow() && moved.route.running && SameOrder(*moved.route.running, x);
        EndOrder(moved, QuestOrderEnd::Time, FailedWhen(LOG0, 3000));
        bool const thenFirst = sameAs(AdvanceRoute(moved, anyOpen, {}), y) &&
                               sameAs(AdvanceRoute(moved, anyOpen, {}), z) &&
                               AdvanceRoute(moved, anyOpen, {}).step == RouteStep::Done;
        QuestOrder handIn = x;
        handIn.word = Word::HandIn;
        BotGoals worded = walking({handIn, y});
        bool const wordedKept = !worded.route.state.LeavesNow();
        EndOrder(worded, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
        bool const handInNext = sameAs(AdvanceRoute(worded, anyOpen, {}), handIn);
        BotGoals gone = walking({y, z}, LeftLog(x));
        OrderAtPlan dropped;  // planner-5 PY17a: the order's quest left the log
        dropped.open = [](QuestOrderNeed const&) { return false; };
        dropped.inLog = [](std::uint32_t) { return false; };
        BotGoals emptied = walking({}, dropped);
        BotGoals const nothingNow = walking({});
        BotGoals idle;
        TakePlan(idle, RouteOf({x, y}), 1000);
        TakePlan(idle, RouteOf({y, x}), 2000);
        Check(goesOn && thenFirst && wordedKept && handInNext && gone.route.state.LeavesNow() &&
                  sameAs(AdvanceRoute(gone, anyOpen, {}), y) && emptied.route.state.LeavesNow() &&
                  AdvanceRoute(emptied, anyOpen, {}).step == RouteStep::Done && HeldBehind(nothingNow) &&
                  !nothingNow.route.state.LeavesNow() && !idle.route.state.LeavesNow() &&
                  sameAs(AdvanceRoute(idle, anyOpen, {}), y),
              "route: a new route that begins elsewhere but works the running order's quest lets the walk go on to "
              "its own end, then gives its first order and passes the kept order's own place over; the order "
              "is replaced when its quest left the log, also by a route with no order (PY17a, CN.70); no order "
              "running, nothing is replaced (mutant: the rule before QU34, every route that begins elsewhere "
              "replaces)");

        // Every pair of a held and a refreshed route over three cells, two of them one quest's
        std::vector<QuestOrder> const all = {x, y, xElsewhere};
        std::size_t pairs = 0;
        std::size_t wrong = 0;
        for (std::uint32_t held = 1; held < 27; ++held)
            for (std::uint32_t fresh = 0; fresh < 27; ++fresh)
            {
                auto const routeFrom = [&all](std::uint32_t code)
                {
                    std::vector<QuestOrder> orders;
                    for (; code; code /= 3)
                        if (std::none_of(orders.begin(), orders.end(),
                                         [&](QuestOrder const& order) { return SameOrder(order, all[code % 3]); }))
                            orders.push_back(all[code % 3]);
                    return orders;
                };
                std::vector<QuestOrder> const before = routeFrom(held);
                std::vector<QuestOrder> const after = routeFrom(fresh);
                BotGoals pair;
                TakePlan(pair, RouteOf(before), 1000);
                BeginRun(pair, routeKey, LOG0);
                AdvanceRoute(pair, anyOpen, {});
                TakePlan(pair, RouteOf(after), 2000);
                ++pairs;
                wrong += pair.route.state.LeavesNow() ? 1 : 0;
                EndOrder(pair, QuestOrderEnd::Time, FailedWhen(LOG0, 3000));
                for (RouteNext next = AdvanceRoute(pair, anyOpen, {}); next.step == RouteStep::Order;
                     next = AdvanceRoute(pair, anyOpen, {}))
                    wrong += SameOrder(*next.order, before.front());
            }
        Check(
            pairs > 600 && wrong == 0,
            "route: over every pair of a held and a refreshed route the running order goes on, also when the new route "
            "leaves its quest out (CN.70), and it is never given again");
    }

    // A new goal starts the route's progress anew; a refused start and an interlude keep it
    {
        QuestOrder const x = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
        QuestOrder const y = OrderAt(4, 0, Word::Field, {{2, 0, 3}});
        BotGoals goals;
        TakePlan(goals, RouteOf({x, y}), 1000);
        BeginRun(goals, routeKey, LOG0);
        AdvanceRoute(goals, anyOpen, {});
        StartFacts facts;
        facts.key = HUB_KEY;
        facts.log = LOG0;
        facts.gameMs = 2000;
        StartActive(goals, Goals::GoalKind::Grind, Executor::Grind, facts, []() { return false; });
        bool const keptOnRefusal = goals.route.running && goals.route.next == 1;
        StartActive(goals, Goals::GoalKind::Errand, Executor::Errand, facts, []() { return true; });
        bool const keptOnInterlude = goals.route.running && goals.route.next == 1;
        ResumeRoute(goals);
        bool const again = sameAs(AdvanceRoute(goals, anyOpen, {}), x);
        TakePlan(goals, RouteOf({y}), 3000);
        ResumeRoute(goals);
        bool const replacedFirst = sameAs(AdvanceRoute(goals, anyOpen, {}), y);
        facts.key = HUB_KEY + 2;
        StartActive(goals, Goals::GoalKind::Grind, Executor::Grind, facts, []() { return true; });
        Check(
            keptOnRefusal && keptOnInterlude && again && replacedFirst && !goals.route.running && goals.route.next == 0,
            "route: a refused start and an interlude keep the route's progress, the goal resumed after the interlude "
            "gets its interrupted order again (the new first one after a replacing plan), and a new goal starts the "
            "progress anew (mutant: StartActive leaves the route's progress)");
    }
}

// Questing-3 QT30 (QT.12, QT.19): the node memory's "seen empty", which only ages and keeps the bot from nothing, and
// the plan that answers the report: kept as a wait at the new plan's price, or replaced
void SeenEmpty()
{
    constexpr std::uint32_t BLOCK_MS = 10 * 60 * 1000;
    constexpr std::uint64_t LOG0 = 11;
    using Word = QuestOrderWord;
    using Emptied = std::vector<EmptiedNode>;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    auto const sameAs = [](RouteNext const& next, QuestOrder const& order)
    { return next.step == RouteStep::Order && next.order && SameOrder(*next.order, order); };
    QuestOrder a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    a.pricedMinutes = 1.0f;
    QuestOrder const b = OrderAt(5, 0, Word::HandIn, {{2, ORDER_HAND_IN, 1}});
    QuestOrder const c = OrderAt(9, 9, Word::Field, {{4, 0, 5}});
    auto const running = [&](std::vector<QuestOrder> orders)
    {
        BotGoals goals;
        TakePlan(goals, RouteOf(std::move(orders)), 1000);
        NextOrder(goals, anyOpen, {});
        return goals;
    };

    // the clock early, past half its range and across its wrap
    for (std::uint32_t const start : {1000000u, 0x90000000u, 0xFFFFFFFFu - 1000u})
    {
        BotGoals goals;
        TakePlan(goals, RouteOf({a, b}), 1000);
        NoteEmpty(goals, a.node, start);
        NoteEmpty(goals, 0, start);  // no node: nothing
        NodeMemory const fresh = NodesAt(goals, start);
        NodeMemory const aged = NodesAt(goals, start + 90 * 1000);
        NodeMemory const old = NodesAt(goals, start + 10 * BLOCK_MS);
        Check(fresh.emptied == Emptied{{a.node, 0.0f}} && aged.emptied == Emptied{{a.node, 90.0f}} &&
                  old.emptied == Emptied{{a.node, 6000.0f}},
              "empty: a node seen empty is remembered with the seconds since, which only grow: past the block time "
              "and at another log too, across the clock's wrap (mutant: the memory is a block)");
        bool const noBlock =
            fresh.dry.empty() && fresh.shut.empty() && !Stalls(goals) && !goals.stallRow && !Remembered(fresh, a);
        bool const given = sameAs(NextOrder(goals, anyOpen, fresh), a);
        Check(noBlock && given,
              "empty: it blocks nothing and writes no row: the node's field order is still given (mutant: a node "
              "seen empty is passed over)");
        // a dry end at the node: the dry memory closes its field work for the block time, the emptiness stays beside
        bool const dryNew = EndRouteOrder(goals, a, QuestOrderEnd::Dry, FailedWhen(LOG0, start + 1000));
        NodeMemory const both = NodesAt(goals, start + 2000);
        NoteEmpty(goals, a.node, start + 5000);
        NodeMemory const again = NodesAt(goals, start + 6000);
        Check(dryNew && both.dry == std::vector<std::uint32_t>{a.node} && both.emptied == Emptied{{a.node, 2.0f}} &&
                  Remembered(both, a) && again.emptied == Emptied{{a.node, 1.0f}},
              "empty: a dry end at the node closes its field work beside it, and a node "
              "seen empty again counts from the newer look");
        for (std::uint32_t i = 0; i < MAX_EMPTIED + 2; ++i)
            NoteEmpty(goals, 1000 - i, start + 10000 + i);
        NodeMemory const many = NodesAt(goals, start + 20000);
        bool const sorted = std::is_sorted(many.emptied.begin(), many.emptied.end(),
                                           [](EmptiedNode const& x, EmptiedNode const& y) { return x.node < y.node; });
        bool const newest = many.emptied.size() == MAX_EMPTIED &&
                            many.emptied.front().node == 1000 - (MAX_EMPTIED + 1) &&
                            many.emptied.back().node == 1000 - 2;
        Release(goals);
        Check(sorted && newest && NodesAt(goals, start + 20000) == NodeMemory{},
              "empty: at most MAX_EMPTIED nodes, the newest, listed by node; a test's release forgets them");
        // PN34: the look's neighbours, nearest first, more than the cap
        std::vector<std::uint32_t> inSight;
        for (std::uint32_t i = 0; i < MAX_EMPTIED + 2; ++i)
            inSight.push_back(7 + i);
        NoteEmpty(goals, 3, start);
        NoteSeenEmpty(goals, 9, inSight, start + 1000);
        std::vector<std::uint32_t> kept;
        for (EmptySeen const& seen : goals.emptied)
            kept.push_back(seen.node);
        std::vector<std::uint32_t> wanted;
        for (std::uint32_t node = 7 + MAX_EMPTIED - 1; node >= 7; --node)
            if (node != 9)
                wanted.push_back(node);
        wanted.push_back(9);
        Check(kept.size() == MAX_EMPTIED && kept == wanted,
              "empty: a look stamps the held node and its nearest, the held node newest, the oldest and the farthest "
              "gone (mutant: the held node first, so the cap drops it)");
        // PK1: the largest place of one quest (37 nodes within 200 yards), seen in looks of up to 13, each after the
        // last: its first node is still known at the end (mutant: a memory of 8 forgets it, and the plan leads back to
        // it)
        Release(goals);
        for (std::uint32_t first = 1; first <= 37; first += 13)
        {
            std::vector<std::uint32_t> look;
            for (std::uint32_t node = first; node < std::min(first + 13, 38u); ++node)
                look.push_back(node);
            NoteSeenEmpty(goals, first, look, start + first * 1000);
        }
        NodeMemory const place = NodesAt(goals, start + 60000);
        Check(place.emptied.size() == 37 && place.emptied.front().node == 1 && place.emptied.back().node == 37,
              "empty: the memory holds the largest place whole");
    }

    {
        // the report's plan (the order found a target lately, then saw its node empty)
        OrderAtPlan const report{.emptied = true};
        QuestOrder priced = a;
        priced.pricedMinutes = 2.5f;
        BotGoals wait = running({a, b});
        NoteEmpty(wait, a.node, 1500);
        PlanLook const waitLook = TakePlan(wait, RouteOf({priced, c}), 2000, report);
        bool const kept = !OrderReplaced(wait) && IsRouteOrder(wait, a) && KeptMinutes(wait, waitLook) == 2.5f;
        BotGoals leave = running({a, b});
        PlanLook const leaveLook = TakePlan(leave, RouteOf({c, b}), 2000, report);
        bool const left = OrderReplaced(leave) && !KeptMinutes(leave, leaveLook);
        QuestOrder handIn = priced;
        handIn.word = Word::HandIn;
        BotGoals other = running({a, b});
        PlanLook const otherLook = TakePlan(other, RouteOf({handIn, c}), 2000, report);
        bool const otherWord = OrderReplaced(other) && !KeptMinutes(other, otherLook);
        BotGoals idle;
        PlanLook const idleLook = TakePlan(idle, RouteOf({priced, c}), 1000, report);
        BotGoals none = running({a, b});
        PlanLook const noneLook = TakePlan(none, RouteOf({}), 2000, report);
        Check(kept && left && otherWord && !KeptMinutes(idle, idleLook) && !KeptMinutes(none, noneLook),
              "empty: the plan taken after the report keeps the order when it begins with it, at the new plan's "
              "priced stay, and replaces it when it begins elsewhere, a working order too (mutant: the report's plan "
              "waits behind a working order, or the wait takes the old price)");
        // the wait's ends: dry writes the dry memory and the route goes on; the stay's time writes none
        bool const dryNew = EndRouteOrder(wait, a, QuestOrderEnd::Dry, FailedWhen(LOG0, 152000));
        NodeMemory const after = NodesAt(wait, 152000);
        bool const goesOn = sameAs(NextOrder(wait, anyOpen, after), c);
        BotGoals timed = running({a, b});
        NoteEmpty(timed, a.node, 1500);
        TakePlan(timed, RouteOf({priced, c}), 2000, report);
        bool const timeNew = EndRouteOrder(timed, a, QuestOrderEnd::Time, FailedWhen(LOG0, 302000));
        NodeMemory const afterTime = NodesAt(timed, 302000);
        Check(dryNew && after.dry == std::vector<std::uint32_t>{a.node} && after.emptied.size() == 1 && goesOn &&
                  !timeNew && afterTime.dry.empty() && afterTime.emptied.size() == 1,
              "empty: a paid wait that ends dry remembers its node as dry and the route's next order follows; one "
              "the stay's time ends remembers nothing new");
    }
}

// Groups-guilds WS16b (WS.40): a danger entry is part of the memory (a changed entry is a changed memory) and keeps
// the bot from no order: the route lists a node's fight needs by the side's strength, and a group member's party stop
// stands though its own memory holds the node, so a held plan's order there is given (a shut node's is not)
void DangerMemory()
{
    using Word = QuestOrderWord;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    NodeMemory marked;
    marked.danger.push_back({a.node, 5000, 10});
    NodeMemory stronger = marked;
    stronger.danger.front().strength = 6000;
    NodeMemory higher = marked;
    higher.danger.front().level = 11;
    Check(!(marked == NodeMemory{}) && !(marked == stronger) && !(marked == higher) &&
              marked == NodeMemory{{}, {}, {}, {{a.node, 5000, 10}}},
          "danger: an entry, its strength and its level are part of the memory (a changed one replans)");
    NodeMemory shut;
    shut.shut.push_back(a.node);
    BotGoals goals;
    TakePlan(goals, RouteOf({a}), 1000);
    RouteNext const next = NextOrder(goals, anyOpen, marked);
    Check(!Remembered(marked, a) && Remembered(shut, a) && next.step == RouteStep::Order && next.order &&
              SameOrder(*next.order, a),
          "danger: a held plan's field order at a node with a danger entry is given; the route's rule decides");
}

// Awareness-8 BA12: a night's orders replayed through the book. An order whose node the memory shuts is not given; one
// that is ends as it did: its node is not reached for travel's first pause, and the creatures shut its ways
struct ReplayResult
{
    std::uint32_t given{0};
    std::uint32_t afterMark{0};  // given at a node a creature shut an order at since the mark on it that still holds
    std::uint32_t written{0};
    std::uint32_t joined{0};
    std::uint32_t evicted{0};
    std::size_t nodes{0};  // the most nodes shut under one mark
};

// `asRecorded`: every order is given, as the night's book gave it; it fills the book as it was filled then
ReplayResult ReplayOrders(std::span<ReplayedOrder const> orders, bool asRecorded = false)
{
    constexpr std::uint32_t START = 1000;
    ReplayResult result;
    BotGoals goals;
    struct Mark
    {
        std::uint64_t untilMs{0};
        std::vector<std::uint32_t> nodes;
    };
    std::map<std::uint32_t, Mark> marks;  // kept beside the book, without its bounds
    std::map<std::uint32_t, std::vector<std::uint32_t>> row;
    for (ReplayedOrder const& one : orders)
    {
        QuestOrder order;
        order.node = one.node;
        order.word = one.field ? QuestOrderWord::Field : QuestOrderWord::HandIn;
        order.expected = {{one.quest, one.field ? std::uint8_t{0} : ORDER_HAND_IN, 1}};
        std::uint32_t const begins = START + one.atMs;
        if (!asRecorded && Remembered(RememberedNodes(goals, 10, begins, begins), order))
            continue;
        ++result.given;
        for (auto const& [creature, mark] : marks)
            if (one.field && begins < mark.untilMs &&
                std::find(mark.nodes.begin(), mark.nodes.end(), one.node) != mark.nodes.end())
                ++result.afterMark;
        FailedAt at = FailedWhen(1, begins + one.ranMs);
        at.level = 10;
        at.wayBlocked = true;
        at.endsMs = at.gameMs + FailureBook::FIRST_PAUSE_MS;
        RememberOrder(goals, order, OrderFail::Unreached, StatusEnd::Outcome::Danger, "way_blocked", at);
        std::vector<std::uint32_t> const quests =
            one.field ? std::vector<std::uint32_t>{one.quest} : std::vector<std::uint32_t>{};
        for (Marked const& marked : NoteShutBy(goals, quests, one.node, one.creatures, at))
        {
            ++(marked.joined ? result.joined : result.written);
            if (!marked.joined)
                marks[marked.creature] = {FailureBook::MarkOf(goals.failures, marked.creature, 10, at.gameMs)->untilMs,
                                          {}};
        }
        if (one.field)
            for (std::uint32_t const creature : one.creatures)
            {
                std::vector<std::uint32_t>& last = row[creature];
                last.push_back(one.node);
                auto const mark = marks.find(creature);
                if (mark == marks.end() || at.gameMs >= mark->second.untilMs)
                    continue;
                std::vector<std::uint32_t>& nodes = mark->second.nodes;
                nodes.insert(nodes.end(), last.end() - std::min<std::ptrdiff_t>(std::ssize(last), 3), last.end());
                std::sort(nodes.begin(), nodes.end());
                nodes.erase(std::unique(nodes.begin(), nodes.end()), nodes.end());
                result.nodes = std::max(result.nodes, nodes.size());
                last.clear();
            }
        for (FailureBook::Ended const& ended : std::exchange(goals.cleared, {}))
            if (ended.entry.cause == FailureBook::Cause::CreatureThere && std::string(ended.why) == "evicted")
                ++result.evicted;
    }
    return result;
}

// Questing classic QC8 (QC.4): an order that ended because its targets were shut marks their quests as wanting company
void CompanyMarks()
{
    namespace X = Planner::QuestFieldExec;
    using Word = QuestOrderWord;
    using End = QuestOrderEnd;
    using Quests = std::vector<std::uint32_t>;
    constexpr std::uint64_t AT = 1000;
    auto const closed = [](BotGoals const& goals, std::uint8_t level)
    { return FailureBook::CompanyQuests(goals.failures, level, [](std::uint32_t) { return false; }, AT); };

    // Two targets' quests and one only handed in; quest 4 is a mate's
    QuestOrderRun run;
    run.order =
        OrderAt(0, 0, Word::Field, {{1, 0, 3}, {2, 1, 1}, {3, ORDER_HAND_IN, 1}, {4, 0, 0, 2}, {5, ORDER_TAKE, 1}});
    run.marks = {{1, 10, 0}, {2, 20, 0}};
    Check(X::PlaceQuests(run.order) == Quests{1, 2},
          "company: a way to the place shuts the bot's own field quests (mutants: the hand-in, the take, the mate's)");
    X::NoteShut(run, 2);
    X::NoteShut(run, 2);
    Check(X::ShutQuests(run) == Quests{2}, "company: a target passed over shuts its own quest alone, once");
    X::Note(run.marks, 1, 11);
    bool const other = X::ShutQuests(run) == Quests{2};
    X::Note(run.marks, 2, 21);
    bool const credited = X::ShutQuests(run).empty();
    X::NoteShut(run, 2);
    Check(other && credited && X::ShutQuests(run) == Quests{2},
          "company: a credit of the quest after the pass takes it back, a pass after the credit counts again");

    // Which ends say so: danger by a way given up at a creature, and a dry one (with targets passed over)
    bool none = EndsShut(End::Danger, true) && EndsShut(End::Dry, false) && !EndsShut(End::Danger, false);
    for (End const end :
         {End::Done, End::Time, End::Stall, End::Replaced, End::Arrived, End::NoEnder, End::Bags, End::EnderAway})
        none = none && !EndsShut(end, false);
    Check(none, "company: a flight's danger and every other end mark no quest");

    BotGoals goals;
    bool const first = NoteWantsCompany(goals, Quests{1, 2}, 10, AT) == Quests{1, 2};
    bool const again = NoteWantsCompany(goals, Quests{2}, 10, AT + 1).empty();
    FailureBook::RefusedQuests const refused = FailureBook::QuestsRefused(
        goals.failures, 10, [](std::uint32_t) { return false; }, [](std::uint32_t) { return true; }, AT);
    Check(first && again && closed(goals, 10) == Quests{1, 2} && closed(goals, 11) == Quests{1, 2} &&
              closed(goals, 12).empty() && refused.aside.empty() && refused.held.empty(),
          "company: the mark is told once and holds until the bot is two levels higher");
    FailureBook::Credit(goals.failures, 1, AT + 2);
    Check(closed(goals, 10) == Quests{2}, "company: a credit ends its quest's mark");

    // An ordinary death on such an order marks no quest, twice by one creature neither
    BotGoals died;
    for (std::uint32_t at : {1000u, 2000u})
    {
        FailedAt when = FailedWhen(1, at);
        when.level = 10;
        NoteKilledBy(died, Quests{1}, run.order.node, 77, when);
    }
    Check(!died.failures.entries.empty() && closed(died, 10).empty(), "company: a death marks no quest");
}

void CreatureReplays()
{
    for (auto const& [bot, orders] : {std::pair<char const*, std::span<ReplayedOrder const>>{"2694", REPLAY_2694},
                                      std::pair<char const*, std::span<ReplayedOrder const>>{"1785", REPLAY_1785}})
    {
        ReplayResult const got = ReplayOrders(orders);
        std::printf(
            "replay of bot %s: %zu orders, %u given, %u at a node its mark had shut, %u marks, %u joins, "
            "%u marks pushed out, at most %zu nodes a mark\n",
            bot, orders.size(), got.given, got.afterMark, got.written, got.joined, got.evicted, got.nodes);
        ReplayResult const full = ReplayOrders(orders, true);
        std::printf("  as recorded: %u marks, %u joins, %u marks pushed out\n", full.written, full.joined,
                    full.evicted);
        std::string const name = std::string("creature replay: bot ") + bot;
        Check(got.written && got.joined && !got.afterMark && got.given < orders.size(),
              (name + " gets no order at a node its creature shut while the mark holds").c_str());
        Check(!got.evicted && full.written && !full.evicted, (name + ": no live mark is pushed out").c_str());
    }
}

// Groups-guilds WS16d-1 (WS.40): a danger entry's life on the bot. An order keeps the lowest fight left and the
// strongest begun alone (NoteLeft, NoteTaken); WS16d-3: the judgement that lowers it writes the entry (NoteDanger,
// before any end; an equal or stronger fight writes nothing), which reaches the memory (RememberedNodes); a held plan
// older than the entry does not give an order there (HeldPlanMemory); a fight held alone at least as strong
// (NoteNodeSuccess), a level-up, a credit or its pause's end clear it, and a release forgets it
void DangerEntries()
{
    namespace X = Planner::QuestFieldExec;
    using Word = QuestOrderWord;
    constexpr std::uint32_t BLOCK_MS = 10 * 60 * 1000;
    constexpr std::uint64_t LOG1 = 12;
    QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    QuestOrder const b = OrderAt(5, 0, Word::Field, {{2, 0, 3}});
    QuestOrderRun run;
    run.order = a;
    // The judgement's writes as Judge makes them (Planner::NoteDangerJudged): NoteDanger only when NoteLeft changed
    BotGoals judged;
    std::uint32_t writes = 0;
    EliteQuest::Party const weakest{};  // a side that holds nothing: every fight left is one the route refuses
    auto const when = [](std::uint32_t ms, std::uint8_t level)
    {
        FailedAt at = FailedWhen(LOG1, ms);
        at.level = level;
        return at;
    };
    auto const judge = [&](std::uint32_t strength, std::uint8_t level, std::uint32_t at)
    {
        if (X::NoteLeft(run, strength, level, weakest) && NoteDanger(judged, a, run.left, when(at, level)))
            ++writes;
    };
    auto const dangers = [](BotGoals const& goals, std::uint8_t level, std::uint32_t at)
    { return RememberedNodes(goals, level, at, at).danger; };
    using Dangers = std::vector<DangerNode>;
    judge(3000, 10, 100);
    bool const atOnce = writes == 1 && dangers(judged, 10, 100) == Dangers{{a.node, 3000, 10}};
    judge(2000, 10, 200);
    judge(2500, 10, 300);
    judge(2000, 10, 350);
    judge(0, 10, 450);  // no strength given: no entry
    bool const lowest = run.left == DangerNode{a.node, 2000, 10} && writes == 2 &&
                        judged.failures.entries.size() == 1 && dangers(judged, 10, 450) == Dangers{run.left};
    judge(2600, 11, 500);
    bool const newestLevel = run.left == DangerNode{a.node, 2600, 11} && writes == 3 &&
                             dangers(judged, 11, 500) == Dangers{run.left} &&
                             judged.failures.entries.front().writtenMs == 500;
    Check(atOnce, "danger: the first fight left on an order writes the node's entry at the judgement, before any end");
    X::NoteTaken(run, 1500, 10);
    X::NoteTaken(run, 1800, 10);
    X::NoteTaken(run, 1200, 10);
    X::NoteTaken(run, 0, 10);
    Check(lowest && newestLevel && run.taken == DangerNode{a.node, 1800, 10},
          "danger: an order keeps the lowest fight left (written only when it changes) and the strongest begun alone, "
          "at the newest level");

    constexpr std::uint32_t AT = 5000;
    BotGoals goals;
    TakePlan(goals, RouteOf({a, b}), 1000);
    bool const written = NoteDanger(goals, a, {a.node, 2000, 10}, when(AT, 10)) &&
                         !NoteDanger(goals, a, {0, 2000, 10}, when(AT, 10)) &&
                         !NoteDanger(goals, a, {a.node, 0, 10}, when(AT, 10)) && goals.failures.entries.size() == 1;
    bool const otherNew =
        RememberOrder(goals, b, OrderFail::Danger, StatusEnd::Outcome::TimedOut, "danger", when(AT, 10));
    NodeMemory const memory = RememberedNodes(goals, 10, AT + 1, AT + 1);
    bool const inMemory = memory.danger == Dangers{{a.node, 2000, 10}} && memory.shut.empty() && memory.dry.empty() &&
                          memory.lone == std::vector<std::uint32_t>{b.node};
    // A danger end nobody judged beside the judged entry: its own entry, no second row (CN.59)
    BotGoals beside = goals;
    beside.stallRow.reset();
    bool const besideJudged =
        !RememberOrder(beside, a, OrderFail::Danger, StatusEnd::Outcome::TimedOut, "danger", when(AT, 10)) &&
        !beside.stallRow && RememberedNodes(beside, 10, AT + 1, AT + 1).lone.size() == 2;
    Check(written && otherNew && inMemory && besideJudged,
          "danger: a judged danger reaches the memory for the route to weigh; one nobody judged keeps a lone bot away");
    goals.planMs = AT - 1;
    bool const olderPlan = Remembered(HeldPlanMemory(goals, memory), a) && !Remembered(memory, a);
    goals.planMs = AT + 1;
    bool const newerPlan = !Remembered(HeldPlanMemory(goals, memory), a) &&
                           HeldPlanMemory(goals, memory).dry == std::vector<std::uint32_t>{b.node} &&
                           HeldPlanMemory(goals, memory, false) == memory;
    Check(olderPlan && newerPlan,
          "danger: a held plan older than the entry gives no order at its node; a newer one may");

    // Awareness-7 AZ13: a held plan older than a creature's mark gives no field order, at any node: only the next plan
    // knows which of them hold the creature. BA12: a node that joins the mark later is just dry
    {
        constexpr std::uint32_t CREATURE = 5844;
        QuestOrder const other = OrderAt(9, 0, Word::Field, {{1, 1, 3}});
        QuestOrder const handIn = OrderAt(7, 0, Word::HandIn, {{1, ORDER_HAND_IN, 1}});
        BotGoals held;
        TakePlan(held, RouteOf({a, b, other, handIn}), 1000);
        std::vector<std::uint32_t> const quests{1};
        bool const early = NoteKilledBy(held, quests, a.node, CREATURE, when(AT, 10)).empty();
        bool const now =
            NoteKilledBy(held, quests, a.node, CREATURE, when(AT, 10)) == std::vector<Marked>{{CREATURE, false}};
        NodeMemory const knows = RememberedNodes(held, 10, AT + 1, AT + 1);
        held.planMs = AT - 1;
        NodeMemory const older = HeldPlanMemory(held, knows);
        held.planMs = AT + 1;
        Check(early && now && knows.creatures == std::vector<std::uint32_t>{CREATURE} &&
                  knows.dry == std::vector<std::uint32_t>{a.node} && Remembered(older, a) && Remembered(older, other) &&
                  Remembered(older, b) && !Remembered(older, handIn) && HeldPlanMemory(held, knows) == knows,
              "creature: a held plan older than the mark gives no field order; its hand-in and a newer plan stay");
        std::vector<std::uint32_t> const shutBy{CREATURE};
        bool const joins =
            NoteShutBy(held, quests, b.node, shutBy, when(AT + 9000, 10)) == std::vector<Marked>{{CREATURE, true}} &&
            NoteShutBy(held, quests, b.node, shutBy, when(AT + 9000, 10)).empty();
        NodeMemory const joined = HeldPlanMemory(held, RememberedNodes(held, 10, AT + 9001, AT + 9001));
        std::uint64_t const endMs = held.failures.entries.front().untilMs;
        Check(joins && Remembered(joined, a) && Remembered(joined, b) && !Remembered(joined, other) &&
                  endMs == AT + BLOCK_MS,
              "creature: one more order the creature shuts closes its node for the plan the bot holds, no other, and "
              "the mark ends when it did (mutant: the end moves with each node)");
        bool const died = NoteKilledBy(held, quests, other.node, CREATURE, when(AT + 9500, 10)) ==
                          std::vector<Marked>{{CREATURE, true}};
        Check(died, "creature: a death while the mark holds closes the order's node too");

        // BA12: a group's order may hold a quest that only a mate still has. The planner reads the log around each
        // death (Planner::NoteKilledBy); a quest that is not in it takes neither the count nor the mark along
        BotGoals mate;
        auto const settle = [&mate](std::uint64_t nowMs)
        { FailureBook::ReadProgress(mate.failures, [](std::uint32_t) { return std::nullopt; }, nowMs); };
        std::vector<std::uint32_t> counted;
        for (ReplayedDeath const& death : REPLAY_2707)
        {
            settle(AT + death.atMs);
            std::vector<std::uint32_t> const theirs{death.quest};
            counted.push_back(static_cast<std::uint32_t>(
                NoteKilledBy(mate, theirs, death.node, REPLAY_2707_CREATURE, when(AT + death.atMs, 10)).size()));
            settle(AT + death.atMs);
        }
        std::uint64_t const after = AT + REPLAY_2707[1].atMs + 1;
        NodeMemory const closed = RememberedNodes(mate, 10, after, after);
        Check(counted == std::vector<std::uint32_t>{0, 1} &&
                  closed.dry == std::vector<std::uint32_t>{REPLAY_2707[1].node} &&
                  closed.creatures == std::vector<std::uint32_t>{REPLAY_2707_CREATURE},
              "creature: two deaths at a mate's quest write the mark (mutant: the count goes with a quest not in the "
              "log)");
        NoteNodeSuccess(held, 777, {}, 10, AT + 9600);
        bool const stays = held.cleared.empty() && RememberedNodes(held, 10, AT + 9600, AT + 9600).dry.size() == 3;
        NoteNodeSuccess(held, b.node, {}, 10, AT + 9600);
        Check(stays && RememberedNodes(held, 10, AT + 9600, AT + 9600) == NodeMemory{},
              "creature: a credit at one of its nodes ends the mark, one elsewhere does not");

        // What an order's end counts as, and the entry's rows
        using Says = CreatureSays;
        using End = QuestOrderEnd;
        using Out = StatusEnd::Outcome;
        bool own = true;
        for (End const end : {End::Done, End::Dry, End::Time, End::Stall})
            own = own && CreatureSaysOf(end, false, true) == Says::OtherEnd;
        for (End const end : {End::Replaced, End::Arrived, End::NoEnder, End::Bags, End::EnderAway})
            own = own && CreatureSaysOf(end, false, true) == Says::Nothing;
        Check(own && CreatureSaysOf(End::Danger, true, true) == Says::ShutBy &&
                  CreatureSaysOf(End::Danger, true, false) == Says::Nothing &&
                  CreatureSaysOf(End::Danger, false, true) == Says::Nothing &&
                  CreatureSaysOf(Out::Danger, true, true) == Says::ShutBy &&
                  CreatureSaysOf(Out::Danger, false, true) == Says::Nothing &&
                  CreatureSaysOf(Out::Stuck, false, true) == Says::OtherEnd,
              "creature: only a way that creatures shut counts for them; a flight, a way nobody is known to have shut "
              "and an order taken away say nothing, any other end is over the row");
        BotGoals told;
        std::vector<std::uint32_t> const shut{CREATURE, CREATURE + 2};
        std::vector<Marked> const both{{CREATURE, false}, {CREATURE + 2, false}};
        // Two quests at one node are one order; an order without field work counts for nothing
        std::vector<std::uint32_t> const twoQuests{1, 2};
        std::vector<std::uint32_t> const noQuest;
        bool const twice = NoteShutBy(told, twoQuests, a.node, shut, when(AT, 10)).empty() &&
                           NoteShutBy(told, noQuest, a.node, shut, when(AT, 10)).empty() &&
                           NoteShutBy(told, noQuest, a.node, {}, when(AT, 10)).empty() &&
                           NoteShutBy(told, quests, b.node, shut, when(AT, 10)).empty();
        bool const third =
            NoteShutBy(told, quests, other.node, shut, when(AT, 10)) == both && told.cleared.empty() &&
            RememberedNodes(told, 10, AT, AT).dry == std::vector<std::uint32_t>{a.node, b.node, other.node};
        NoteEnded(told, 11, AT + 1);
        Check(twice && third && told.cleared.size() == 2 &&
                  told.cleared[0].entry.subject == FailureBook::CreatureSubject(CREATURE) &&
                  std::string(told.cleared[0].why) == "level",
              "creature: the third refused order in a row, whatever the quests, marks each creature in the way and "
              "closes the "
              "three nodes; its end waits for a row (mutant: an order counts once for each of its quests)");
        BotGoals many;
        NoteKilledBy(many, quests, a.node, CREATURE, when(AT, 10));
        NoteKilledBy(many, quests, a.node, CREATURE, when(AT, 10));
        for (std::uint32_t i = 1; i <= FailureBook::MAX_ENTRIES + 1; ++i)
            NoteDanger(many, a, {1000 + i, 2000, 10}, when(AT + i, 10));
        Check(many.cleared.size() == 1 && std::string(many.cleared[0].why) == "evicted" &&
                  many.cleared[0].entry.subject.id == 1001 &&
                  RememberedNodes(many, 10, AT + 1, AT + 1).creatures == std::vector<std::uint32_t>{CREATURE},
              "creature: an entry pushed out of the book is named for its row, and it is not the mark");
    }

    auto const wins = [&goals](DangerNode const& fight) { return NoteNodeSuccess(goals, fight.node, fight, 10, AT); };
    bool const weakKeeps = !wins({a.node, 1999, 10}) && !wins({b.node, 9000, 10}) && !wins({a.node, 1600, 11}) &&
                           dangers(goals, 10, AT).size() == 1 && goals.cleared.empty();
    bool const cleared = wins({a.node, 1700, 11});  // 2040 at level 10
    auto const rows = [&goals]
    {
        std::vector<std::pair<std::uint32_t, std::string>> got;
        for (FailureBook::Ended const& one : std::exchange(goals.cleared, {}))
            got.push_back({DangerOf(one.entry).node, one.why});
        return got;
    };
    using Rows = std::vector<std::pair<std::uint32_t, std::string>>;
    Check(weakKeeps && cleared && goals.failures.entries.empty() && rows() == Rows{{a.node, "held"}},
          "danger: a fight held alone at least as strong at the entry's level clears it; a weaker one keeps it; a "
          "credit at a node forgets a danger nobody judged");

    // The rows: each ended entry once
    NoteDanger(goals, a, {a.node, 2000, 10}, when(AT, 10));
    NoteDanger(goals, b, {b.node, 3000, 11}, when(AT + 100, 11));
    bool const byLevel = rows() == Rows{{a.node, "level"}};
    NoteEnded(goals, 11, AT + 100 + BLOCK_MS - 1);
    bool const none = rows().empty();
    NoteEnded(goals, 11, AT + 100 + BLOCK_MS);
    bool const byTime = rows() == Rows{{b.node, "expired"}} && dangers(goals, 11, AT + 100 + BLOCK_MS).empty();
    NoteEnded(goals, 11, AT + 200 + BLOCK_MS);
    bool const once = rows().empty();
    goals.failures = {};
    std::uint32_t progress = 3;
    auto const credit = [&](std::uint32_t quest) -> std::optional<std::uint32_t>
    { return quest == 1 ? std::optional(progress) : std::nullopt; };
    NoteDanger(goals, a, {a.node, 2000, 10}, when(AT, 10));  // about quest 1
    FailureBook::ReadProgress(goals.failures, credit, AT);
    bool const kept = dangers(goals, 10, AT + 1).size() == 1;
    progress = 4;
    FailureBook::ReadProgress(goals.failures, credit, AT + 1);
    NoteEnded(goals, 10, AT + 1);
    bool const byCredit = kept && rows() == Rows{{a.node, "credit"}} && dangers(goals, 10, AT + 1).empty();
    goals.failures = {};
    for (std::uint32_t i = 1; i <= FailureBook::MAX_ENTRIES + 2; ++i)
        NoteDanger(goals, a, {1000 + i, 2000, 10}, when(AT + i, 10));
    bool const named = rows() == Rows{{1001, "evicted"}, {1002, "evicted"}} &&
                       dangers(goals, 10, AT + 50).size() == FailureBook::MAX_ENTRIES;
    NoteDanger(goals, a, {1005, 2500, 10}, when(AT + 60, 10));
    bool const anew = rows().empty();
    Release(goals);
    Check(none && byLevel && byTime && once && byCredit && goals.failures.entries.empty(),
          "danger: a level-up, the pause's end and a credit of its quest each clear an entry with one row; a release "
          "forgets (mutant: TakeEnded without `told`)");
    Check(named && anew,
          "danger: an entry pushed out of the book is named for its evicted row; one written anew pushes none out");
}

// Groups-guilds WS20e (WS.83): one predicate for the danger entry's write and the route's read (NodeRoute::Refuses).
// An entry is written only for a fight the route refuses for the bot unhurt and not careful, at the judgement's level,
// and the bot's route reads it unheld at any health; a fight left hurt (or careful) that the bot holds unhurt writes
// no entry, and its order's danger end shuts no node; an order with no judgement at its place shuts its node as before
void DangerPredicate()
{
    namespace X = Planner::QuestFieldExec;
    constexpr std::uint8_t LEVEL = 10;
    constexpr std::uint64_t LOG = 12;
    constexpr std::uint32_t AT = 5000;
    auto const side = [](std::uint8_t healthPct)
    {
        std::array<EliteQuest::Fighter, 1> const self{EliteQuest::Fighter{0, healthPct, LEVEL}};
        return EliteQuest::FightStrength(self);
    };
    EliteQuest::Party const unhurt = side(100);
    QuestOrder const a = OrderAt(0, 0, QuestOrderWord::Field, {{1, 0, 3}});

    // The write and the read agree over fights around the bot's own strength
    std::int32_t const ours = static_cast<std::int32_t>(unhurt.Ours());
    std::vector<std::uint32_t> fights;
    for (std::int32_t step = -32; step <= 32; ++step)
        fights.push_back(static_cast<std::uint32_t>(ours + step * ours / 64));
    for (std::int32_t const near : {ours - 1, ours, ours + 1})
        fights.push_back(static_cast<std::uint32_t>(near));
    std::size_t agree = 0;
    std::size_t written = 0;
    bool hurtRead = true;
    for (std::uint32_t const fight : fights)
    {
        QuestOrderRun run;
        run.order = a;
        bool const wrote = X::NoteLeft(run, fight, LEVEL, unhurt);
        std::vector<DangerNode> const entries = {{a.node, fight, LEVEL}};
        agree += wrote == NodeRoute::Unheld(entries, unhurt, a.node) && (!wrote || run.left == entries.front());
        written += wrote;
        for (std::uint8_t const health : {std::uint8_t{70}, std::uint8_t{30}, std::uint8_t{5}})
            hurtRead = hurtRead && (!wrote || NodeRoute::Unheld(entries, side(health), a.node));
    }
    std::string const agreed =
        "danger predicate: a fight left writes an entry exactly when the route refuses it for "
        "the bot unhurt (" +
        std::to_string(agree) + " of " + std::to_string(fights.size()) +
        "), and the bot's route at that level reads it unheld at any health (mutant: NoteLeft "
        "without the unhurt side)";
    Check(agree == fights.size() && written > 0 && written < fights.size() && hurtRead, agreed.c_str());

    // A fight the bot left at 30 % health (the hurt side does not hold it) that it holds unhurt
    std::uint32_t const between = (side(30).Ours() + unhurt.Ours()) / 2;
    bool const fixture = side(30).Ours() < unhurt.Ours() && NodeRoute::Refuses(side(30), {a.node, between, LEVEL}) &&
                         !NodeRoute::Refuses(unhurt, {a.node, between, LEVEL});
    QuestOrderRun hurt;
    hurt.order = a;
    bool const noEntry = !X::NoteLeft(hurt, between, LEVEL, unhurt) && !hurt.left.strength && hurt.judged;
    auto const endInDanger = [&](bool judged, SpotEnd end)
    {
        BotGoals goals;
        TakePlan(goals, RouteOf({a}), 1000);
        NextOrder(goals, [](QuestOrderNeed const&) { return true; }, NodeMemory{});
        EndRouteOrder(goals, a, QuestOrderEnd::Danger, FailedWhen(LOG, AT), true, RemembersNode(end, judged));
        return NodesAt(goals, AT + 1).lone;
    };
    std::vector<std::uint32_t> const shutA = {a.node};
    bool const unshut =
        endInDanger(hurt.judged, SpotEnd::Danger).empty() && endInDanger(hurt.judged, SpotEnd::SameDanger).empty();
    bool const unjudgedShut =
        endInDanger(false, SpotEnd::Danger) == shutA && endInDanger(false, SpotEnd::SameDanger) == shutA;
    Check(fixture && noEntry && unshut && unjudgedShut,
          "danger predicate: a fight left hurt that the bot holds unhurt writes no entry and its danger end shuts no "
          "node; a danger end with no judgement at its place shuts it as before (mutants: NoteLeft without the "
          "unhurt side, RemembersNode without the judgement)");
}

// Consolidation-4 CN24h (CN.65): a hurt bot that breaks off twice at one spot heals to full health before it goes back,
// with food or without; a first danger end, another cause and a full bot ask no rest. `asked` false: the rule is out
struct HealRun
{
    std::uint32_t seconds{0};  // held at the rest
    float backAt{0.0f};        // the health it goes back with
};

// `sameCamp`: per danger end, whether it was at the last one's camp (SameCamp)
HealRun HealsAfter(std::vector<bool> const& sameCamp, float health, bool food, bool asked)
{
    constexpr float LOW_HEALTH = 45.0f;
    bool healFirst = false;
    for (bool const same : sameCamp)
        healFirst = healFirst || (asked && HealsFirst(OrderFail::Danger, same, health));
    HealRun run;
    bool resting = false;
    for (; run.seconds < 1000; ++run.seconds, health = std::min(100.0f, health + (food ? 5.0f : 1.0f)))
    {
        // RestToFullTrigger::IsActive and RestToFullAction::Execute
        healFirst = Upkeep::HealFirstGoesOn(healFirst, health, false);
        resting = Upkeep::RestGoesOn(resting, health, -1.0f, false, LOW_HEALTH, 0.0f);
        if (!(healFirst || resting) || !(food || Upkeep::RestWaitsUnfed(healFirst, false)))
            break;
    }
    run.backAt = health;
    return run;
}

void HealFirst()
{
    constexpr std::uint32_t CAMP = 7;
    constexpr std::uint32_t OTHER = 8;
    struct End
    {
        std::uint32_t node;
        BotSpot at;
        std::uint64_t ms;
        std::uint64_t log{5};
    };
    // Per danger end in a row, whether it is at the last one's camp and how it ends at its spot, as AnswerSpot asks
    struct Read
    {
        std::vector<bool> sameCamp;
        std::vector<SpotEnd> spot;
    };
    auto const read = [](std::vector<End> const& ends)
    {
        BotGoals goals;
        Read out;
        for (End const& end : ends)
        {
            out.sameCamp.push_back(SameCamp(goals.spotEnds, end.node, end.at, end.log, end.ms));
            out.spot.push_back(SpotEndOf(goals, OrderFail::Danger, false, end.node, end.at, end.log, end.ms));
        }
        return out;
    };
    BotSpot const at{0, 100.0f, 100.0f};
    BotSpot const near{0, 106.0f, 100.0f};
    BotSpot const across{0, 140.0f, 100.0f};
    std::vector<bool> const again{false, true};
    std::vector<bool> const first{false, false};
    Read const camp = read({{CAMP, at, 1'000'000}, {CAMP, across, 1'040'000}});
    bool heals = camp.sameCamp == again;
    for (bool const food : {true, false})
        for (float const health : {46.0f, 60.0f, 99.0f})
        {
            HealRun const run = HealsAfter(camp.sameCamp, health, food, true);
            heals = heals && run.seconds > 0 && run.backAt == 100.0f;
            heals = heals && HealsAfter(camp.sameCamp, health, food, false).backAt == health;  // red without the rule
        }
    Check(
        heals,
        "heal first: twice off at one camp, 40 yd apart, a hurt bot goes back at full health, fed or not (without the "
        "rule it goes back as hurt as it left; mutant: SameCamp by NearSpot alone)");
    Check(camp.spot == std::vector<SpotEnd>{SpotEnd::Danger, SpotEnd::Danger},
          "heal first: the second danger end 40 yd off at the same camp does not end the route's run");
    Check(HealsAfter({false}, 60.0f, true, true).seconds == 0 && HealsAfter(again, 100.0f, true, true).seconds == 0,
          "heal first: a first danger end and a bot at full health wait for nothing");
    Read const beside = read({{CAMP, at, 1'000'000}, {OTHER, near, 1'040'000}});
    Check(beside.sameCamp == first && beside.spot.back() == SpotEnd::SameDanger &&
              read({{CAMP, at, 1'000'000}, {CAMP, at, 1'000'000 + Planner::QuestAside::DANGER_LAPSE_MS}}).sameCamp ==
                  first &&
              read({{CAMP, at, 1'000'000}, {CAMP, at, 1'040'000, 6}}).sameCamp == first &&
              !HealsFirst(OrderFail::Unreached, true, 60.0f),
          "heal first: another camp 6 yd off (its run still ends), a danger 10 min old, a log changed since and an end "
          "that is no danger ask no rest");
    Check(read({{0, at, 1'000'000}, {0, near, 1'040'000}}).sameCamp == again &&
              read({{0, at, 1'000'000}, {0, across, 1'040'000}}).sameCamp == first,
          "heal first: orders without a node ask it within 10 yd of the last danger end only");
    Check(!Upkeep::HealFirstGoesOn(true, 60.0f, true) && !Upkeep::RestWaitsUnfed(true, true),
          "heal first: death, a person's lead or a battleground ends it, and no bot sits it out under water");
}

// Planner-4 PW2: the spot of one danger lapses by game time, a chain of ends renews its stamp; each mutant is one
// switch of LapseRun
struct LapseMutant
{
    bool spotStamped{true};  // false: the spot never lapses
    bool renews{true};       // false: a later danger end keeps the first stamp
    std::uint64_t shift{0};  // 1: the boundary is off by one (every end but the first reads the clock 1 ms early)
};

bool LapseRun(LapseMutant const& mutant)
{
    using namespace Planner::QuestAside;
    constexpr std::uint64_t T0 = 7'000'000;
    constexpr std::uint64_t LOGN = 5;
    BotSpot const rise{0, 100.0f, 100.0f};
    auto const spotClock = [&](std::uint64_t at) { return mutant.spotStamped ? at - (at > T0 ? mutant.shift : 0) : 0; };
    auto const end = [&](BotGoals& goals, std::uint64_t at)
    {
        std::uint64_t const stamp = goals.spotEnds.dangerMs;
        SpotEnd const word = SpotEndOf(goals, OrderFail::Danger, false, 0, rise, LOGN, spotClock(at));
        if (!mutant.renews && stamp)
            goals.spotEnds.dangerMs = stamp;
        return word;
    };
    BotGoals goals;
    bool const first = end(goals, T0) == SpotEnd::Danger;
    bool const inside = end(goals, T0 + DANGER_LAPSE_MS - 1) == SpotEnd::SameDanger;
    bool const chain = end(goals, T0 + DANGER_LAPSE_MS - 1 + DANGER_LAPSE_MS / 2) == SpotEnd::SameDanger;
    bool const again = end(goals, T0 + 3 * DANGER_LAPSE_MS) == SpotEnd::Danger;
    BotGoals edge;
    end(edge, T0);
    bool const boundary = end(edge, T0 + DANGER_LAPSE_MS) == SpotEnd::Danger;

    return first && inside && chain && again && boundary;
}

void DangerSpanLapse()
{
    LapseMutant const sound;
    LapseMutant spotNever;
    spotNever.spotStamped = false;
    LapseMutant noRenew;
    noRenew.renews = false;
    LapseMutant offByOne;
    offByOne.shift = 1;
    Check(LapseRun(sound) && !LapseRun(spotNever) && !LapseRun(noRenew) && !LapseRun(offByOne),
          "PW2: a danger end after the lapse is a first one, a chain of ends renews its stamp (mutants: spot never "
          "lapses, stamp not renewed, off by one at the boundary)");
}

// Questing-4 QU36 (QuestAside.h): the rounds that say when a quest gives nothing and when its targets are dead. What
// follows is the book's (failure-book-selftest)
void SetAside()
{
    using namespace Planner::QuestAside;
    using Quests = std::vector<std::uint32_t>;
    std::uint32_t reads = 0;
    auto const listed8483 = [&reads]()
    {
        ++reads;
        return Quests{19018, 1157};
    };
    auto const none = []() { return Quests{}; };
    // PV6: no respawn known, so a look that saw every node empty sets the quest aside at once
    EmptyAnswer answer;
    auto const noRespawn = [](Quests const&) -> std::optional<Respawn> { return std::nullopt; };
    auto const note =
        [&](Rounds& book, std::uint32_t quest, std::uint32_t node, auto const& listedOf, std::uint32_t progress)
    { return NoteEmptyNode(book, quest, node, listedOf, noRespawn, 300000, 0, progress, answer); };
    {
        // bot 41 at 8483 on lab26-20261210-173109: 1157 seen empty at 0 s, 19018 at 10.3 s, 1157 again at 20.3 s
        Rounds book;
        std::optional<Aside> const first = note(book, 8483, 1157, listed8483, 0);
        std::optional<Aside> const second = note(book, 8483, 19018, listed8483, 0);
        Check(!first && second && second->quest == 8483 && second->cause == Cause::SeenEmpty && second->count == 2 &&
                  CauseName(second->cause) == "seen_empty" && reads == 1 && book.empty(),
              "aside: bot 41's looks at 8483 replayed: set aside at its second node, cause seen_empty, the listed "
              "nodes read once, and the round ends with it");
    }
    {
        Rounds book;
        auto const two = []() { return Quests{1, 2}; };
        bool const one = !note(book, 7, 1, two, 0) && !note(book, 7, 1, two, 0) && !note(book, 7, 3, two, 0);
        Check(one,
              "aside: one listed node seen empty twice and an unlisted one: not set aside (mutant: one node is "
              "enough)");
        std::optional<Aside> const credit = note(book, 7, 2, two, 1);
        std::optional<Aside> const after = note(book, 7, 1, two, 1);
        Check(!credit && after,
              "aside: a credit between the two looks starts the round anew: not set aside, until both nodes are seen "
              "empty after it (mutant: credits ignored)");
    }
    {
        // planner-3 PV6 (PV.2): a named target's respawn decides; 8483 and 9283 name QU36's targets that never stand
        auto const one = []() { return Quests{5}; };
        auto const at = [](std::uint64_t pending, std::uint64_t full, bool dead)
        {
            return [=](Quests const&) -> std::optional<Respawn> { return Respawn{pending, full, dead}; };
        };
        Rounds book;
        EmptyAnswer a;
        bool const wait = !NoteEmptyNode(book, 6, 5, one, at(40000, 60000, true), 75000, 1000, 0, a) &&
                          a.waitMs == 43000 && !a.holdMs && HoldsEnded(book, 1000000).empty();
        Check(wait,
              "aside: every node empty with a respawn within the cap waits for it, no set-aside and no hold "
              "(mutant: the old immediate set-aside)");
        Rounds far;
        bool const hold = !NoteEmptyNode(far, 88, 5, one, at(150000, 180000, true), 75000, 1000, 0, a) && !a.waitMs &&
                          a.holdMs == 153000;
        Check(hold, "aside: a respawn beyond the cap holds the quest to it plus 3 s (mutant: no hold)");
        Check(
            HoldsEnded(far, 153999).empty() && HoldsEnded(far, 154000) == Quests{5} && HoldsEnded(far, 200000).empty(),
            "aside: a hold's end names its nodes once, so a plan is asked and the node is offered again");
        Rounds twice;
        std::optional<Aside> const first = NoteEmptyNode(twice, 6, 5, one, at(40000, 60000, true), 75000, 1000, 0, a);
        std::optional<Aside> const early = NoteEmptyNode(twice, 6, 5, one, at(40000, 60000, true), 75000, 120999, 0, a);
        std::optional<Aside> const late = NoteEmptyNode(twice, 6, 5, one, at(40000, 60000, true), 75000, 121000, 0, a);
        Check(!first && !early && late && late->cause == Cause::SeenEmpty,
              "aside: set aside only when two respawn times have passed since every node was empty (mutant: one "
              "respawn time is enough)");
        Rounds credit;
        NoteEmptyNode(credit, 6, 5, one, at(40000, 60000, true), 75000, 1000, 0, a);
        Check(!NoteEmptyNode(credit, 6, 5, one, at(40000, 60000, true), 75000, 200000, 1, a) && a.waitMs,
              "aside: a credit starts the round and its clock anew (mutant: the clock survives a credit)");
        // PV7 (PV6 review): a kill without its drop between two empty looks keeps the progress; the living target
        // seen then starts the empty round anew
        Rounds alive;
        NoteEmptyNode(alive, 6, 5, one, at(40000, 60000, true), 75000, 1000, 0, a);
        NoteAlive(alive, 6, 2000);
        NoteAlive(alive, 7, 2000);
        bool const fresh = !NoteEmptyNode(alive, 6, 5, one, at(40000, 60000, true), 75000, 121000, 0, a) && a.waitMs;
        std::optional<Aside> const later = NoteEmptyNode(alive, 6, 5, one, at(40000, 60000, true), 75000, 241000, 0, a);
        Check(fresh && later && later->cause == Cause::SeenEmpty,
              "aside: a living target seen between two empty looks starts the round's clock anew; two respawn times "
              "after the new empty look it is set aside (mutant: only a credit resets, set aside at 121 s)");
        Rounds seen;
        NoteEmptyNode(seen, 88, 5, one, at(150000, 180000, true), 75000, 1000, 0, a);
        bool const holds = HoldsEnded(seen, 2000).empty();
        NoteAlive(seen, 88, 2000);
        Check(holds && HoldsEnded(seen, 2000) == Quests{5} && HoldsEnded(seen, 200000).empty(),
              "aside: a living target ends the hold, its nodes named once (mutant: the hold stays)");
        for (std::uint32_t const quest : {8483u, 9283u})
        {
            Rounds never;
            bool const held1 = !NoteEmptyNode(never, quest, 5, one, at(300000, 300000, false), 300000, 0, 0, a) &&
                               !a.waitMs && a.holdMs == 303000;
            bool const held2 = !NoteEmptyNode(never, quest, 5, one, at(300000, 300000, false), 300000, 303000, 0, a);
            std::optional<Aside> const out =
                NoteEmptyNode(never, quest, 5, one, at(300000, 300000, false), 300000, 606000, 0, a);
            Check(held1 && held2 && out && out->quest == quest,
                  "aside: a target with a respawn time that never stands (8483, 9283) is held, never waited for, and "
                  "set aside after two respawn times (mutant: a guessed respawn is waited for)");
        }
    }
    {
        Rounds book;
        bool const once = !NoteStallEnd(book, 7, 0);
        std::optional<Aside> const twice = NoteStallEnd(book, 7, 0);
        bool const anew = !NoteStallEnd(book, 7, 0);
        Rounds credit;
        NoteStallEnd(credit, 7, 0);
        Check(once && twice && twice->cause == Cause::StallNet && twice->count == ASIDE_STALLS &&
                  CauseName(twice->cause) == "stall_net" && anew && !NoteStallEnd(credit, 7, 1),
              "aside: ASIDE_STALLS stall ends without a credit set the quest aside, cause stall_net; one does not, "
              "nor two with a credit between; after it a new round begins (mutants: a stall end counted across "
              "credits, the old round set it aside again)");
    }
    {
        Rounds book;
        bool given = false;
        for (std::uint32_t node : {1u, 2u, 3u, 1u})
            given = given || note(book, 7, node, none, 0).has_value();
        Check(!given,
              "aside: a quest with no listed node (a wide need, places only) is never set aside (mutant: a "
              "vacuous every)");
    }
}

// Planner PN24 (PN.32): a status end to idle asks a plan, unless it is the near route's own end of an order the route
// goes on from while the held route has an order after it; the idle step asks a held ask whose route gave no order
void HeldAsk()
{
    constexpr std::uint64_t LOG0 = 11;
    using Word = QuestOrderWord;
    using Outcome = StatusEnd::Outcome;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    NodeMemory const none;
    std::vector<QuestOrder> const orders = {OrderAt(0, 0, Word::Field, {{1, 0, 3}}),
                                            OrderAt(5, 0, Word::HandIn, {{2, ORDER_HAND_IN, 1}}),
                                            OrderAt(9, 9, Word::Field, {{4, 0, 5}})};
    Active const near = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0);
    Active const far = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 7);
    Active const grind = GoalOf(Goals::GoalKind::Grind, 3, Source::Planner);
    // Planner PN7: a held plan that ranks a wanted errand (wanted training) above the route goal, or a pressing one a
    // finish_first deferred
    Goals::Option wanted;
    wanted.kind = Goals::GoalKind::Errand;
    wanted.target = 911;
    wanted.level = Goals::NeedLevel::Wanted;
    wanted.SetErrand(Goals::ErrandPurpose::Training);
    wanted.minutes = 10.0f;
    wanted.valuePerMinute = 4.68f;
    Goals::Option pressing = wanted;
    pressing.level = Goals::NeedLevel::Pressing;
    Goals::Option routeOption;
    routeOption.kind = Goals::GoalKind::Quest;
    routeOption.targetType = Goals::TargetType::Route;
    routeOption.minutes = 10.0f;
    routeOption.valuePerMinute = 100.0f;
    // A bot whose goal runs the first order of a route of `count` orders, its plan ranking `above` or nothing
    auto const onRoute = [&](std::size_t count, Active const& goal, Goals::Option const* above = nullptr)
    {
        BotGoals goals;
        BeginRun(goals, 1, LOG0);
        goals.slot.Set(goal);
        auto plan = std::make_shared<Goals::GoalPlan>(
            *RouteOf({orders.begin(), orders.begin() + static_cast<std::ptrdiff_t>(count)}));
        plan->ranked.ok = above != nullptr;
        if (above)
            plan->ranked.options = {*above, routeOption};
        TakePlan(goals, plan, 1000);
        NextOrder(goals, anyOpen, none);
        return goals;
    };
    std::vector<QuestOrderEnd> const ends = {QuestOrderEnd::Done,     QuestOrderEnd::Arrived,  QuestOrderEnd::Time,
                                             QuestOrderEnd::Dry,      QuestOrderEnd::Replaced, QuestOrderEnd::NoEnder,
                                             QuestOrderEnd::Bags,     QuestOrderEnd::Danger,   QuestOrderEnd::Stall,
                                             QuestOrderEnd::EnderAway};
    // The table's own word for an end the route goes on from (not the header's OwnEndGoesOn)
    auto const goesOn = [](QuestOrderEnd end, bool reached)
    {
        return end == QuestOrderEnd::Done || end == QuestOrderEnd::Arrived || end == QuestOrderEnd::Replaced ||
               (end == QuestOrderEnd::Time && reached);
    };

    // The rule's table: each own end, reached or not, each outcome, by the route's state
    enum class Held : std::uint8_t
    {
        Left,      // the near route's order with orders after it
        Last,      // its last order
        Far,       // a far goal's order
        InPlace,   // its ends in place ended the run (EndInPlace)
        Other,     // the slot holds another goal
        Awaits,    // a far arrival's order, waiting for the asked plan
        Errand,    // as Left, the held plan ranking an errand its switch picks up at a stop (planner PN7)
        Pressing,  // as Left, the held plan ranking a pressing need its switch takes at a stop (planner PN7)
        Count
    };
    std::size_t rows = 0;
    std::size_t wrong = 0;
    for (std::uint8_t s = 0; s < static_cast<std::uint8_t>(Held::Count); ++s)
    {
        Held const state = static_cast<Held>(s);
        for (QuestOrderEnd const end : ends)
            for (bool const reached : {false, true})
                for (Outcome const outcome : {Outcome::Finished, Outcome::TimedOut, Outcome::Danger})
                {
                    BotGoals goals = onRoute(state == Held::Last ? 1 : 3,
                                             state == Held::Far     ? far
                                             : state == Held::Other ? grind
                                                                    : near,
                                             state == Held::Errand     ? &wanted
                                             : state == Held::Pressing ? &pressing
                                                                       : nullptr);
                    goals.run.running = state != Held::InPlace;
                    if (state == Held::Awaits)
                        goals.route.state.goal = OrderPhase::WaitingForPlan;
                    QuestOrder const ended = *goals.route.running;
                    EndRouteOrder(goals, ended, end, FailedWhen(LOG0, 2000), reached);
                    bool const asks = StatusEndAsks(goals, outcome, true);
                    // A done order's end is the checkpoint the held plan switches at (planner PN7): an ask of its own,
                    // not a spare one; the other ends set no stop
                    bool const above = state == Held::Errand || state == Held::Pressing;
                    bool const switches = above && end == QuestOrderEnd::Done && outcome != Outcome::Danger;
                    bool const expected = !((state == Held::Left || above) && goesOn(end, reached) &&
                                            outcome != Outcome::Danger && !switches);
                    wrong += asks != expected || goals.ownEnd.has_value() || goals.heldAsk.has_value() == asks ||
                             goals.stopPassed == asks || (switches && goals.ownEndAsked);
                    ++rows;
                }
    }
    Check(rows == 8 * 10 * 2 * 3 && wrong == 0,
          "held ask: an own end the route goes on from (done, arrived, replaced, its time at the place) asks no plan "
          "while the near route holds an order after it, and passes its moments; a failure, danger, the bags, no "
          "ender, the last order, a far goal, an ended run, another goal, a goal awaiting its plan and a done order "
          "whose held plan switches there (an errand, a pressing need; no spare ask) ask (mutant: Time held "
          "unreached)");
    {
        // A failure that is not the order's own end asks; an own end's ask is held and spent; the next status end
        // reads no own end and asks; an end that leaves the bot busy asks and holds nothing; the spare guard is set
        // only by an own end the route could go on from
        BotGoals goals = onRoute(3, near);
        QuestOrder const first = *goals.route.running;
        FailRouteOrder(goals, first, Outcome::Stuck, nullptr, FailedWhen(LOG0, 2000));
        bool const failAsks = StatusEndAsks(goals, Outcome::Stuck, true) && !goals.ownEndAsked;
        NextOrder(goals, anyOpen, none);
        QuestOrder const second = *goals.route.running;
        EndRouteOrder(goals, second, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
        bool const held = !StatusEndAsks(goals, Outcome::Finished, true) && goals.heldAsk == QuestOrderEnd::Done;
        goals.heldAsk.reset();
        bool const againAsks = StatusEndAsks(goals, Outcome::Finished, true) && !goals.heldAsk;
        NextOrder(goals, anyOpen, none);
        QuestOrder const third = *goals.route.running;
        EndRouteOrder(goals, third, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
        bool const busy = !StatusEndAsks(goals, Outcome::Finished, false) && !goals.heldAsk && !goals.ownEnd;
        BotGoals last = onRoute(1, near);
        QuestOrder const only = *last.route.running;
        EndRouteOrder(last, only, QuestOrderEnd::Done, FailedWhen(LOG0, 2000));
        bool const guard = StatusEndAsks(last, Outcome::Finished, true) && last.ownEndAsked;
        Check(failAsks && held && againAsks && busy && guard,
              "held ask: a failure asks, a done order's ask is held, the next end asks, a busy end holds nothing, the "
              "last order's ask sets the spare guard (mutant: the own end kept past its status end)");
    }

    // The invariant search: over every sequence of order ends on routes of 1 to 3 orders (each own end, reached or
    // not, and two failures), with the route's next order remembered or refused and a job answered or not before the
    // next end, no idle step leaves the bot without an order and without a job out or due. Mutants: no ask at the idle
    // step (OwesAsk), and with it every own end held whatever the route holds
    struct Choice
    {
        bool own;
        QuestOrderEnd end;
        bool reached;
        Outcome outcome;
    };
    std::vector<Choice> choices;
    for (QuestOrderEnd const end : ends)
        for (bool const reached : {false, true})
            choices.push_back({true, end, reached, end == QuestOrderEnd::Time ? Outcome::TimedOut : Outcome::Finished});
    choices.push_back({false, QuestOrderEnd::Done, false, Outcome::Stuck});
    choices.push_back({false, QuestOrderEnd::Done, false, Outcome::Danger});
    struct Model
    {
        bool owes;           // the idle step asks a held ask whose route gave no order
        bool rule;           // the rule holds an ask only while the route holds orders
        bool errand{false};  // planner PN7: the held plan ranks an errand its switch picks up at a stop
    };
    struct Found
    {
        std::size_t steps{0};
        std::size_t bad{0};
        std::size_t held{0};
        std::size_t owed{0};
    };
    struct Node
    {
        BotGoals goals;
        bool jobDue{false};
    };
    auto const search = [&](Model const& model)
    {
        Found found;
        for (std::size_t count = 1; count <= orders.size(); ++count)
        {
            std::vector<Node> open;
            open.push_back({onRoute(count, near, model.errand ? &wanted : nullptr), false});
            while (!open.empty())
            {
                Node const node = std::move(open.back());
                open.pop_back();
                for (Choice const& choice : choices)
                    for (std::uint8_t way = 0; way < 8; ++way)
                    {
                        bool const skip = way & 1;
                        bool const refuse = way & 2;
                        bool const answered = way & 4;
                        if (answered && !node.jobDue)
                            continue;
                        Node next = node;
                        next.jobDue = next.jobDue && !answered;
                        BotGoals& goals = next.goals;
                        QuestOrder const ended = *goals.route.running;
                        if (choice.own)
                            EndRouteOrder(goals, ended, choice.end, FailedWhen(LOG0, 2000), choice.reached);
                        else
                            FailRouteOrder(goals, ended, choice.outcome, nullptr, FailedWhen(LOG0, 2000));
                        bool asks = StatusEndAsks(goals, choice.outcome, true);
                        if (!model.rule && choice.own && OwnEndGoesOn(choice.end, choice.reached))
                        {
                            asks = false;
                            goals.heldAsk = choice.end;
                        }
                        found.held += !asks;
                        next.jobDue = next.jobDue || asks;
                        // The idle step (PlannerService OnIdle): the route's next order, else the owed ask
                        std::optional<QuestOrderEnd> const heldAsk = std::exchange(goals.heldAsk, std::nullopt);
                        bool wentOn = false;
                        if (goals.run.running && RunsRoute(goals.slot.Query()))
                        {
                            NodeMemory memory;
                            if (skip && goals.plan && goals.route.next < goals.plan->route.orders.size())
                                memory.shut = {goals.plan->route.orders[goals.route.next].node};
                            if (NextOrder(goals, anyOpen, memory).step == RouteStep::Order)
                            {
                                wentOn = !refuse;
                                if (refuse)
                                    OrderNotStarted(goals);
                            }
                        }
                        bool const owes = model.owes && OwesAsk(heldAsk.has_value(), next.jobDue);
                        found.owed += owes;
                        next.jobDue = next.jobDue || owes;
                        ++found.steps;
                        found.bad += !wentOn && !next.jobDue;
                        if (wentOn)
                            open.push_back(std::move(next));
                    }
            }
        }
        return found;
    };
    Found const real = search({true, true});
    Found const noOwed = search({false, true});
    Found const holdAll = search({false, false});
    Found const errands = search({true, true, true});
    std::printf(
        "info: PN24 held asks: %zu idle steps, %zu asks held, %zu asked at the idle step, %zu stranded; "
        "mutants: no owed ask strands %zu, every own end held strands %zu; PN7 errand plan: %zu steps, %zu held, "
        "%zu stranded\n",
        real.steps, real.held, real.owed, real.bad, noOwed.bad, holdAll.bad, errands.steps, errands.held, errands.bad);
    Check(real.steps > 0 && real.bad == 0 && real.held > 0 && real.owed > 0,
          "held ask: no sequence of order ends leaves the bot without an order and without a job out or due; asks "
          "are held, and the idle step asks the ones whose route gave no order");
    Check(errands.steps > 0 && errands.bad == 0 && errands.held > 0 &&
              errands.held * real.steps < real.held * errands.steps,
          "held ask (planner PN7): a held plan with an errand to pick up asks at its done orders, so fewer asks are "
          "held, and no bot is stranded");
    Check(noOwed.bad > 0, "held ask (mutant: no ask at the idle step) strands a bot whose next order is remembered");
    Check(holdAll.bad > noOwed.bad,
          "held ask (mutant: no owed ask, every own end held) strands more, at the last order too");
}

// Questing WQ18b: the rules the service walks a bot through its route with: the order at each start of the route's
// executor (NextOrder), the executor's own end of an order (EndRouteOrder), the remembered node's row
void RouteSwitch()
{
    constexpr std::uint32_t BLOCK_MS = 10 * 60 * 1000;
    constexpr std::uint64_t LOG0 = 11;
    using Word = QuestOrderWord;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    auto const sameAs = [](RouteNext const& next, QuestOrder const& order)
    { return next.step == RouteStep::Order && next.order && SameOrder(*next.order, order); };
    QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    QuestOrder const b = OrderAt(5, 0, Word::HandIn, {{2, ORDER_HAND_IN, 1}});
    QuestOrder const c = OrderAt(9, 9, Word::Field, {{4, 0, 5}});
    NodeMemory const none;
    // A bot whose route's first order runs
    auto const running = [&](std::vector<QuestOrder> orders)
    {
        BotGoals goals;
        TakePlan(goals, RouteOf(std::move(orders)), 1000);
        NextOrder(goals, anyOpen, none);
        return goals;
    };

    {
        BotGoals goals;
        TakePlan(goals, RouteOf({a, b, c}), 1000);
        bool const first = sameAs(NextOrder(goals, anyOpen, none), a);
        bool const again = sameAs(NextOrder(goals, anyOpen, none), a);  // the bot was taken from it: no end came
        bool const ended =
            !EndRouteOrder(goals, a, QuestOrderEnd::Time, FailedWhen(LOG0, 2000)) && !goals.route.running;
        bool const second = sameAs(NextOrder(goals, anyOpen, none), b);
        EndRouteOrder(goals, b, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
        bool const third = sameAs(NextOrder(goals, anyOpen, none), c);
        EndRouteOrder(goals, c, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
        bool const done = NextOrder(goals, anyOpen, none).step == RouteStep::Done && goals.planUsed;
        Check(first && again && ended && second && third && done,
              "switch: an order its executor did not end is given again, its own end gives the next, the route's end "
              "uses the plan (mutant: NextOrder without ResumeRoute)");
    }
    {
        // Questing-4 QU37c: an order done counts for the variation's seed and ends the variation taken; another end
        // does neither, so a second variation waits for a quest order done
        BotGoals goals = running({a, b});
        goals.variationTaken = true;
        EndRouteOrder(goals, a, QuestOrderEnd::Time, FailedWhen(LOG0, 2000));
        bool const keptOnTime = goals.variationTaken && goals.ordersDone == 0;
        bool const next = sameAs(NextOrder(goals, anyOpen, none), b);
        EndRouteOrder(goals, b, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
        Check(keptOnTime && next && !goals.variationTaken && goals.ordersDone == 1 && goals.checkpoint,
              "switch: an order done counts one and ends the variation taken, a timed-out order neither (mutant: the "
              "flag cleared at every order end)");
    }
    {
        BotGoals goals = running({a, b});
        QuestOrder const way = OrderAt(0, 0, Word::Way, {});
        bool const elsewhere = !EndRouteOrder(goals, c, QuestOrderEnd::Dry, FailedWhen(LOG0, 2000));
        bool const otherWord = !EndRouteOrder(goals, way, QuestOrderEnd::Dry, FailedWhen(LOG0, 2000));
        BotGoals idle;
        TakePlan(idle, RouteOf({a, b}), 1000);
        bool const noneRunning = !EndRouteOrder(idle, a, QuestOrderEnd::Dry, FailedWhen(LOG0, 2000));
        Check(elsewhere && otherWord && noneRunning && goals.route.running && SameOrder(*goals.route.running, a) &&
                  !Stalls(goals) && !goals.stallRow && !Stalls(idle),
              "switch: the end of an order that is not the route's running one (a test's order elsewhere, another "
              "word, none running) ends nothing and blocks nothing (mutant: EndRouteOrder without SameOrder)");
    }
    {
        std::size_t quiet = 0;
        for (QuestOrderEnd const end :
             {QuestOrderEnd::Done, QuestOrderEnd::Arrived, QuestOrderEnd::Time, QuestOrderEnd::Replaced,
              QuestOrderEnd::NoEnder, QuestOrderEnd::Bags, QuestOrderEnd::EnderAway})
        {
            BotGoals goals = running({a, b});
            quiet += !EndRouteOrder(goals, a, end, FailedWhen(LOG0, 2000)) && !goals.route.running && !Stalls(goals) &&
                     !goals.stallRow && NodesAt(goals, 2000) == NodeMemory{};
        }
        BotGoals goals = running({a, b});
        bool const blocked = EndRouteOrder(goals, a, QuestOrderEnd::Dry, FailedWhen(LOG0, 2000));
        bool const row = goals.stallRow && goals.stallRow->kind == Goals::GoalKind::Quest && goals.stallRow->judged &&
                         !goals.stallRow->refused && goals.stallRow->outcome == StatusEnd::Outcome::TimedOut &&
                         std::string(goals.stallRow->note) == "dry" && goals.stallRow->node == a.node;
        NodeMemory const memory = NodesAt(goals, 2000);
        bool const node = memory.dry == std::vector<std::uint32_t>{a.node} && memory.shut.empty();
        goals.stallRow.reset();
        TakePlan(goals, RouteOf({a, b}), 3000);
        bool const given = sameAs(NextOrder(goals, anyOpen, none), a);
        bool const renewed = !EndRouteOrder(goals, a, QuestOrderEnd::Dry, FailedWhen(LOG0, 4000)) && !goals.stallRow;
        TakePlan(goals, RouteOf({a, b}), 5000);
        bool const passedOver = sameAs(NextOrder(goals, anyOpen, NodesAt(goals, 5000)), b);
        Check(quiet == 7 && blocked && row && node && given && renewed && passedOver,
              "switch: only a dry end remembers the order's node, with one row (quest, timed_out/dry, the node); the "
              "node dry again within the block time gets no second row, and the route passes its field order over "
              "(mutant: EndOrder without the row)");
    }
    {
        // questing-2 QS16a: an order whose every target awareness left ends danger, which keeps a lone bot's field
        // work from its node (else the same order returns), with its own word in the row, reached or not. CN.26: a
        // hand-in there stays open, CN.40: a party's field work too
        BotGoals goals = running({a, b});
        bool const blocked = EndRouteOrder(goals, a, QuestOrderEnd::Danger, FailedWhen(LOG0, 2000), false);
        bool const row = goals.stallRow && goals.stallRow->outcome == StatusEnd::Outcome::TimedOut &&
                         std::string(goals.stallRow->note) == "danger" && goals.stallRow->node == a.node;
        NodeMemory const memory = NodesAt(goals, 2000);
        QuestOrder const aHandIn = OrderAt(0, 0, Word::HandIn, {{6, ORDER_HAND_IN, 1}});
        BotGoals field = goals;
        TakePlan(field, RouteOf({a, b}), 3000);
        BotGoals party = field;
        bool const passedOver = sameAs(NextOrder(field, anyOpen, HeldPlanMemory(field, memory, true)), b) &&
                                sameAs(NextOrder(party, anyOpen, HeldPlanMemory(party, memory, false)), a);
        TakePlan(goals, RouteOf({aHandIn, b}), 3000);
        bool const handsIn = sameAs(NextOrder(goals, anyOpen, HeldPlanMemory(goals, memory, true)), aHandIn);
        Check(blocked && row && memory.lone == std::vector<std::uint32_t>{a.node} && memory.dry.empty() &&
                  memory.shut.empty() && passedOver && handsIn &&
                  FailOfEnd(QuestOrderEnd::Danger, true) == OrderFail::Danger,
              "danger: the order's node is remembered with one row (quest, timed_out/danger) for a lone bot's field "
              "work; a party's and a hand-in there stay open (mutants: danger read as dry, danger read as unreached)");
    }
    {
        BotGoals goals = running({a, b});
        bool const unmarked = !OrderReplaced(goals);
        TakePlan(goals, RouteOf({c, b}), 2000, LeftLog(a));
        bool const marked = OrderReplaced(goals);
        EndRouteOrder(goals, a, QuestOrderEnd::Replaced, FailedWhen(LOG0, 3000));
        bool const newFirst = sameAs(NextOrder(goals, anyOpen, none), c) && !OrderReplaced(goals);
        BotGoals taken = running({a, b});  // an interlude holds the bot while the new route comes: no end
        TakePlan(taken, RouteOf({c, b}), 2000, LeftLog(a));
        bool const takenFirst = sameAs(NextOrder(taken, anyOpen, none), c);
        BotGoals same = running({a, b});
        TakePlan(same, RouteOf({a, c}), 2000);
        bool const goesOn = !OrderReplaced(same);
        BotGoals sameTaken = same;
        EndRouteOrder(same, a, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
        bool const onward = sameAs(NextOrder(same, anyOpen, none), c);
        bool const sameAgain = sameAs(NextOrder(sameTaken, anyOpen, none), a);
        BotGoals back = running({a, b});  // replaced, then a plan that begins with the running order again
        TakePlan(back, RouteOf({c, b}), 2000, LeftLog(a));
        TakePlan(back, RouteOf({a, b}), 3000);
        bool const unmarkedAgain = !OrderReplaced(back);
        Check(unmarked && marked && newFirst && takenFirst && goesOn && onward && sameAgain && unmarkedAgain,
              "switch: a route that begins elsewhere marks an order with nothing left replaced, and its end or an "
              "interlude's end gives the new first order; a route that begins with the running order lets it go on "
              "and follows with its second");
    }
    {
        // Questing-4 QU34 (rule 1, QU.20): an order under way runs to its own end. A route planned meanwhile that
        // begins elsewhere takes over at that end; a breaking moment, the order's quests gone from the log or an
        // order begun while the plan was asked end it earlier
        QuestOrder const d = OrderAt(3, 7, Word::Field, {{5, 0, 2}});
        QuestOrder const a2 = OrderAt(6, 6, Word::Field, {{1, 0, 2}});  // the running order's quest elsewhere
        BotGoals goals = running({a, b});
        TakePlan(goals, RouteOf({c, a2}), 2000);
        bool const kept = !OrderReplaced(goals) && IsRouteOrder(goals, a);
        bool const noMemory = !EndRouteOrder(goals, a, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
        bool const takesOver = sameAs(NextOrder(goals, anyOpen, none), c) && !OrderReplaced(goals);
        EndRouteOrder(goals, c, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
        bool const walksOn = sameAs(NextOrder(goals, anyOpen, none), a2);
        Check(kept && noMemory && takesOver && walksOn,
              "hold: a route with another first stop that still works the order's quest leaves the order running; at "
              "its own end the new route's first order follows, then its second (mutant: every newer route ends the "
              "running order, the rule before QU34)");

        // Questing-3 QT37 (QT.25): the stop under way the route's ask reads is the running order's word and node while
        // its executor runs it, has not arrived and is not working; none otherwise
        QuestOrder walked = b;
        walked.node = 41;
        BotGoals walking = running({walked, c});
        UnderWay const toIt = UnderWayOf(walking, {true, false, false});
        BotGoals routeOnly;
        TakePlan(routeOnly, RouteOf({walked, c}), 1000);  // a route held, no order running yet
        Check(toIt == UnderWay{Word::HandIn, 41} && UnderWayOf(walking, {false, false, false}) == UnderWay{} &&
                  UnderWayOf(walking, {true, true, false}) == UnderWay{} &&
                  UnderWayOf(walking, {true, false, true}) == UnderWay{} &&
                  UnderWayOf(routeOnly, {true, false, false}) == UnderWay{},
              "kept: the stop under way is the running order's word and node while its executor runs it, short of its "
              "aim and not working; none in an interlude (no executor runs it), at the place, working, or with no "
              "order running (mutant: the arrival not read)");

        // The breaking moments: each ends the order when the route begins elsewhere, none when it begins with it
        std::size_t breaks = 0;
        for (OrderAtPlan const& at :
             {OrderAtPlan{.died = true}, OrderAtPlan{.emptied = true}, OrderAtPlan{.stalled = true}})
        {
            BotGoals broken = running({a, b});
            TakePlan(broken, RouteOf({c, a2}), 2000, at);
            BotGoals first = running({a, b});
            PlanLook const look = TakePlan(first, RouteOf({a, c}), 2000, at);
            breaks += OrderReplaced(broken) && !OrderReplaced(first) && KeptBy(first, look) == OrderKept::First;
        }
        BotGoals gone = running({a, b});
        OrderAtPlan left;
        left.inLog = [](std::uint32_t) { return false; };
        left.open = [&a](QuestOrderNeed const& need) { return need.quest != a.expected.front().quest; };
        TakePlan(gone, RouteOf({c, b}), 2000, left);
        BotGoals leftOut = running({a, b});
        TakePlan(leftOut, RouteOf({c, b}), 2000);
        bool const marked = OrderReplaced(gone);
        EndRouteOrder(gone, a, QuestOrderEnd::Replaced, FailedWhen(LOG0, 3000));
        bool const atOnce = sameAs(NextOrder(gone, anyOpen, none), c);
        Check(breaks == 3 && marked && atOnce && !OrderReplaced(leftOut) && HeldBehind(leftOut),
              "hold: a death, a node seen empty or the stall net since the last plan end the order when the new route "
              "begins elsewhere and keep it as the first stop when it begins with it; an order with no quest left in "
              "the log ends at once, one the route merely leaves out goes on (mutant: a breaking moment waits too)");

        {
            // CN.73: back from an errand only the place decides, whatever took the bot away and whatever a plan listed
            // meanwhile
            BotSpot const there{0, 100.0f, 100.0f};
            BotSpot const beside{0, 105.0f, 100.0f};
            BotSpot const away{0, 300.0f, 100.0f};
            BotSpot const otherMap{1, 100.0f, 100.0f};
            // The bot is taken from `order`, the plan `fresh` (none: no plan) is taken, and it comes back at `at`
            auto const back = [&](BotGoals& goals, QuestOrder const& order,
                                  std::optional<std::vector<QuestOrder>> fresh, BotSpot const& at,
                                  OrderAtPlan const& meanwhile = {})
            {
                NoteOrderLeft(goals, order, StatusEnd::Outcome::Ordered, there);
                if (fresh)
                    TakePlan(goals, RouteOf(*fresh), 2000, meanwhile);
                RouteNext const next = NextOrder(goals, anyOpen, none, MovedFrom(goals.route.left, at));
                std::optional<QuestOrder> const given =
                    next.step == RouteStep::Order ? std::optional(*next.order) : std::nullopt;
                NoteOrderBegun(goals);
                return given;
            };
            auto const gives = [](std::optional<QuestOrder> const& given, QuestOrder const& order)
            { return given && SameOrder(*given, order); };

            BotGoals rested = running({a, b});
            bool const goesOn = gives(back(rested, a, std::nullopt, beside), a) && !rested.route.left;
            BotGoals held = running({a, b});
            bool const heldGoesOn = gives(back(held, a, std::vector{c, a2}, beside), a) && HeldBehind(held);
            EndRouteOrder(held, a, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
            bool const thenFirst = sameAs(NextOrder(held, anyOpen, none), c);
            Check(goesOn && heldGoesOn && thenFirst,
                  "return (CN.73): within 10 yd of where the bot left it the same order goes on, also when the newest "
                  "plan begins elsewhere, whose first order follows (mutant: the newest first order in place)");

            BotGoals moved = running({a, b});
            bool const newest = gives(back(moved, a, std::vector{c, a}, away), c);
            EndRouteOrder(moved, c, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
            bool const laterAgain = sameAs(NextOrder(moved, anyOpen, none), a);  // no order kept, so none passed over
            BotGoals onMap = running({a, b});
            bool const newestOnMap = gives(back(onMap, a, std::vector{c, a2}, otherMap), c);
            BotGoals same = running({a, b});
            bool const again = gives(back(same, a, std::vector{a, c}, away), a) && same.route.next == 1;
            BotGoals second = running({a, b});
            EndRouteOrder(second, a, QuestOrderEnd::Done, FailedWhen(LOG0, 1500));
            NextOrder(second, anyOpen, none);
            bool const fromFront = gives(back(second, b, std::vector{c, b}, away), c);
            Check(newest && laterAgain && newestOnMap && again && fromFront,
                  "return (CN.73): farther away or on another map the newest plan's first order is given, also when "
                  "it is the order the bot left (mutants: the order goes on anywhere; the held place still passed "
                  "over)");

            BotGoals behind = running({a, b, c});
            EndRouteOrder(behind, a, QuestOrderEnd::Time, FailedWhen(LOG0, 1500));
            NextOrder(behind, anyOpen, none);
            bool const noRepeat = gives(back(behind, b, std::nullopt, away), b) && behind.route.next == 2;
            EndRouteOrder(behind, b, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
            bool const goesAhead = sameAs(NextOrder(behind, anyOpen, none), c);
            BotGoals nothing = running({a, b});
            bool const keepsOrder = gives(back(nothing, a, std::vector<QuestOrder>{}, away), a) && !nothing.planUsed;
            Check(noRepeat && goesAhead && keepsOrder && behind.unfitEvents.empty() && nothing.unfitEvents.empty(),
                  "return (CN.73): with no newer plan an order that ended is not given again, and a newest plan that "
                  "gives nothing leaves the bot its order (mutants: the held route starts at its front; the goal ends "
                  "without an order)");

            BotGoals unknown = running({a, b});
            TakePlan(unknown, RouteOf({c, a2}), 2000);
            bool const unknownGoesOn =
                sameAs(NextOrder(unknown, anyOpen, none, MovedFrom(unknown.route.left, away)), a);
            BotGoals stuck = running({a, b});
            NoteOrderLeft(stuck, a, StatusEnd::Outcome::Stuck, there);  // a failure is no take-over
            BotGoals other = running({a, b});
            NoteOrderLeft(other, c, StatusEnd::Outcome::Ordered, there);  // not the route's order
            BotGoals broke = running({a, b});
            bool const brokenDropped =
                gives(back(broke, a, std::vector{c, a}, beside, OrderAtPlan{.emptied = true}), c);
            BotGoals brokeAway = running({a, b});
            bool const brokenAway = gives(back(brokeAway, a, std::vector{c, a}, away, OrderAtPlan{.emptied = true}), c);
            bool const fits = rested.unfitEvents.empty() && held.unfitEvents.empty() && moved.unfitEvents.empty() &&
                              broke.unfitEvents.empty() && brokeAway.unfitEvents.empty();
            Check(unknownGoesOn && !stuck.route.left && !other.route.left && brokenDropped && brokenAway && fits,
                  "return (CN.76): an unknown place counts as not moved, only a take-over of the route's order is "
                  "noted, and a broken order is dropped even in place (mutant: the place goes before CN.70)");

            // Questing-4 QU35: the stall net's end is the order's own, failed: its node is remembered, dry at the
            // place and unreached before it
            BotGoals stalledThere = running({a, b});
            bool const dry = EndRouteOrder(stalledThere, a, QuestOrderEnd::Stall, FailedWhen(LOG0, 3000), true);
            BotGoals stalledOnWay = running({a, b});
            bool const unreached = EndRouteOrder(stalledOnWay, a, QuestOrderEnd::Stall, FailedWhen(LOG0, 3000), false);
            Check(dry && unreached && FailOfEnd(QuestOrderEnd::Stall, true) == OrderFail::Dry &&
                      FailOfEnd(QuestOrderEnd::Stall, false) == OrderFail::Unreached &&
                      std::string(QuestOrderEndName(QuestOrderEnd::Stall)) == "stall_net",
                  "stall: the stall net ends the order by its own end stall_net and remembers its node, dry at the "
                  "place and unreached before it (mutant: a stall remembers nothing)");
        }

        BotGoals later = running({a, b});
        TakePlan(later, RouteOf({c, a2}), 2000);
        TakePlan(later, RouteOf({c, b}), 3000, LeftLog(a));
        bool const replacedLater = OrderReplaced(later);
        BotGoals again = running({a, b});
        TakePlan(again, RouteOf({c, a2}), 2000);
        TakePlan(again, RouteOf({a, d}), 3000);
        EndRouteOrder(again, a, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
        bool const second = sameAs(NextOrder(again, anyOpen, none), d);
        BotGoals back = running({a, b});
        TakePlan(back, RouteOf({c, b}), 2000, LeftLog(a));
        bool const wasMarked = OrderReplaced(back);
        TakePlan(back, RouteOf({c, a2}), 3000);  // marked, not yet ended, and its quest is in the log again
        Check(replacedLater && second && wasMarked && !OrderReplaced(back),
              "hold: each plan taken judges anew: a later plan that finds nothing left of the order replaces it, a "
              "later route "
              "that begins with the held order follows with its second, and an order marked replaced whose "
              "quest is back goes on");

        BotGoals taken = running({a, b});  // an interlude takes the bot from the held order
        TakePlan(taken, RouteOf({c, a2}), 2000);
        bool const resumes = sameAs(NextOrder(taken, anyOpen, none), a) && IsRouteOrder(taken, a);
        EndRouteOrder(taken, a, QuestOrderEnd::Done, FailedWhen(LOG0, 3000));
        bool const thenFirst = sameAs(NextOrder(taken, anyOpen, none), c);
        OrderAtPlan dropped;  // planner-5 PY17a: the order's quest left the log
        dropped.open = [](QuestOrderNeed const&) { return false; };
        dropped.inLog = [](std::uint32_t) { return false; };
        BotGoals emptied = running({a, b});
        TakePlan(emptied, RouteOf({}), 2000, dropped);
        BotGoals nothingNow = running({a, b});
        TakePlan(nothingNow, RouteOf({}), 2000);
        BotGoals dry = running({a, b});
        TakePlan(dry, RouteOf({c, a}), 2000);
        bool const remembered = EndRouteOrder(dry, a, QuestOrderEnd::Dry, FailedWhen(LOG0, 3000));
        bool const first = sameAs(NextOrder(dry, anyOpen, NodesAt(dry, 3000)), c);
        EndRouteOrder(dry, c, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
        bool const passedOver = NextOrder(dry, anyOpen, NodesAt(dry, 4000)).step == RouteStep::Done;
        BotGoals timed = running({a, b});
        TakePlan(timed, RouteOf({c, a}), 2000);
        EndRouteOrder(timed, a, QuestOrderEnd::Time, FailedWhen(LOG0, 3000));
        NextOrder(timed, anyOpen, none);
        EndRouteOrder(timed, c, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
        bool const notAgain = NextOrder(timed, anyOpen, none).step == RouteStep::Done;
        BotGoals idle;
        TakePlan(idle, RouteOf({a, b}), 1000);
        Check(resumes && thenFirst && OrderReplaced(emptied) && !OrderReplaced(nothingNow) && remembered && first &&
                  passedOver && notAgain && !OrderReplaced(idle) && sameAs(NextOrder(idle, anyOpen, none), a),
              "hold: a held order an interlude took the bot from is given again, and the new route's first order "
              "follows its end; a route with no order replaces it only when its quest left the log (PY17a); a held "
              "order's dry end remembers its node, and its "
              "own place later in the route is passed over at any end; no order running, nothing is held (mutant: "
              "ResumeRoute without the held order)");

        // Groups-guilds WS16d-3 (WS.40): a held order whose node got the bot's danger entry while it ran is not
        // given again after the interlude, the new route's first order follows; marked for the party it goes on
        BotGoals markedHeld = running({a, b});
        TakePlan(markedHeld, RouteOf({c, a2}), 2000);
        NoteDanger(markedHeld, a, {a.node, 2000, 10}, FailedWhen(LOG0, 2500));
        bool const leftAfter = sameAs(NextOrder(markedHeld, anyOpen, NodesAt(markedHeld, 2500)), c);
        QuestOrder partyA = a;
        partyA.party = true;
        BotGoals party = running({partyA, b});
        TakePlan(party, RouteOf({c, a2}), 2000);
        NoteDanger(party, a, {a.node, 2000, 10}, FailedWhen(LOG0, 2500));
        bool const partyResumes = sameAs(NextOrder(party, anyOpen, NodesAt(party, 2500)), partyA);
        Check(leftAfter && partyResumes,
              "hold: a held order at a node the bot's danger entry marks is not given again after an interlude; "
              "one marked for the party is (mutant: the resume without the danger check)");
        // Groups-guilds WS20e (WS.83): nor is the far arrival's order (QT5a, awaits); marked for the party it is
        BotGoals farMarked;
        SetRunning(farMarked, a, OrderPhase::WaitingForPlan);
        NoteDanger(farMarked, a, {a.node, 2000, 10}, FailedWhen(LOG0, 2500));
        bool const farLeft = NextOrder(farMarked, anyOpen, NodesAt(farMarked, 2500)).step != RouteStep::Order &&
                             !farMarked.route.running;
        BotGoals farParty;
        SetRunning(farParty, partyA, OrderPhase::WaitingForPlan);
        NoteDanger(farParty, a, {a.node, 2000, 10}, FailedWhen(LOG0, 2500));
        bool const farPartyGoes = sameAs(NextOrder(farParty, anyOpen, NodesAt(farParty, 2500)), partyA);
        Check(farLeft && farPartyGoes,
              "hold: the far arrival's order at a node the bot's danger entry marks is not given again; one marked "
              "for the party is (mutant: the awaits branch without the danger check)");

        // Questing-3 QT13: one plan taken writes at most one goal row, and it names the slot's goal. The route's row
        // for a replaced order is due only where the plan's switch left the route goal in the slot; a kept order
        // writes no goal row and says how it was kept
        Active const routeGoal = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0);
        // The route goal in the slot and its first order running; a plan replaces it: nothing of it is left
        auto const replacedOrder = [&]()
        {
            BotGoals goals = running({a, b});
            goals.slot.Set(routeGoal);
            bool const was = OrderReplaced(goals);
            TakePlan(goals, RouteOf({c, b}), 2000, LeftLog(a));
            return std::make_pair(std::move(goals), was);
        };
        auto [toRest, wasRest] = replacedOrder();
        std::uint32_t changes = toRest.slot.Changes();
        toRest.slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));  // the switch starts an interlude
        bool const restOverrules = !RouteRowDue(OrderReplaced(toRest), wasRest, changes, toRest.slot);
        auto [toGather, wasGather] = replacedOrder();
        changes = toGather.slot.Changes();
        toGather.slot.Set(GoalOf(Goals::GoalKind::Gather, 7, Source::Planner));  // the switch starts a goal
        bool const gatherOverrules = !RouteRowDue(OrderReplaced(toGather), wasGather, changes, toGather.slot);
        auto [refused, wasRefused] = replacedOrder();  // the switch's start was refused: the slot is as it was
        bool const routeRow = RouteRowDue(OrderReplaced(refused), wasRefused, refused.slot.Changes(), refused.slot);
        bool const once = !RouteRowDue(true, true, refused.slot.Changes(), refused.slot);
        BotGoals resting = running({a, b});  // an interlude holds the slot while the plan replaces the order
        resting.slot.Set(routeGoal);
        resting.slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        TakePlan(resting, RouteOf({c, b}), 2000, LeftLog(a));
        bool const restHolds =
            OrderReplaced(resting) && !RouteRowDue(true, false, resting.slot.Changes(), resting.slot);
        Check(restOverrules && gatherOverrules && routeRow && once && restHolds,
              "one goal row: a plan that replaces the running order writes the route's row again only when its switch "
              "started nothing (an interlude or a goal writes its own) and the slot runs the route goal, not an "
              "interlude in front of it; once per replacement (mutant: the row by the replacement alone, the rule "
              "before QT13)");

        // Planner-2 PT9: the route's row is written where the new route's first order starts, not at the take. The
        // plan's take sets the flag (TakeGoals, the rule RouteRowDue), a start writes at most one row (TakeRouteRow);
        // `rows` counts the rows written: one per option's own start (StartOption) and per TakeRouteRow
        auto const takenPlan = [&]()
        {
            auto [goals, was] = replacedOrder();
            goals.run.running = true;
            if (RouteRowDue(OrderReplaced(goals), was, goals.slot.Changes(), goals.slot))
                goals.routeDues.rowDue = true;
            return goals;
        };
        std::size_t rows = 0;
        BotGoals ends = takenPlan();  // the order ends replaced and the route goal ends in the same update
        bool const flagged = ends.routeDues.rowDue;
        EndRun(ends, 5);
        BeginRun(ends, 99, 5);  // the idle step starts the plan's next option: its own row
        ends.slot.Set(GoalOf(Goals::GoalKind::Gather, 7, Source::Planner));
        ++rows;
        rows += TakeRouteRow(ends) ? 1 : 0;
        BotGoals ended = takenPlan();  // the goal ends and another holds the slot, nothing reset the flag
        EndRun(ended, 5);
        ended.slot.Set(GoalOf(Goals::GoalKind::Gather, 7, Source::Planner));
        rows += TakeRouteRow(ended) ? 1 : 0;
        bool const endedOnce = rows == 1 && flagged;
        BotGoals goesOn = takenPlan();  // the route goal goes on: its new first order starts
        bool const startsNext = sameAs(NextOrder(goesOn, anyOpen, none), c);
        std::size_t routeRows = 0;
        routeRows += TakeRouteRow(goesOn) ? 1 : 0;
        routeRows += TakeRouteRow(goesOn) ? 1 : 0;  // a second start writes none
        // an interlude holds the slot when the first order starts
        BotGoals interlude = takenPlan();
        interlude.slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        bool const interludeNone = !TakeRouteRow(interlude) && !interlude.routeDues.rowDue;
        BotGoals keptRow = running({a, b});  // a kept order: no flag, no row
        keptRow.slot.Set(routeGoal);
        keptRow.run.running = true;
        TakePlan(keptRow, RouteOf({a, c}), 2000);
        BotGoals laterPlan = takenPlan();  // a laterPlan plan before the order starts: that plan's take decides
        TakePlan(laterPlan, RouteOf({a, c}), 3000);
        Check(endedOnce && startsNext && routeRows == 1 && interludeNone && !TakeRouteRow(keptRow) &&
                  !laterPlan.routeDues.rowDue && !TakeRouteRow(laterPlan),
              "one goal row (PT9): a replaced order whose route goal ends in the same update gives one row, the "
              "started option's; one that goes on gives the route's row once, at its first order's start; an "
              "interlude, a kept order or a laterPlan plan writes none (mutant: the row written at the take, the rule "
              "before PT9, or a flag that outlives its goal)");

        // Planner-4 PW8: an order that ends by danger at its spot is given again in the same update, and each start
        // wrote the goal row: one row per bot and log ms (TakeGoalRow); the next ms writes again
        BotGoals twice;
        std::size_t goalRows = 0;
        goalRows += TakeGoalRow(twice, 5000) ? 1 : 0;  // the first start
        goalRows += TakeGoalRow(twice, 5000) ? 1 : 0;  // the order's restart in the same ms
        goalRows += TakeGoalRow(twice, 5000) ? 1 : 0;  // a third writer in the same ms
        bool const sameMs = goalRows == 1;
        bool const nextMs = TakeGoalRow(twice, 5001) && !TakeGoalRow(twice, 5001);
        Check(sameMs && nextMs,
              "one goal row (PW8): a danger end's restart or any second writer in the same log ms writes no goal row; "
              "the next ms writes again (mutant: TakeGoalRow always true, two rows in one ms)");

        BotGoals keptSame = running({a, b});
        PlanLook const sameLook = TakePlan(keptSame, RouteOf({a, c}), 2000);
        BotGoals keptBehind = running({a, b});
        PlanLook const behindLook = TakePlan(keptBehind, RouteOf({c, a2}), 2000);
        BotGoals replacedNow = replacedOrder().first;
        BotGoals noOrder;
        PlanLook const noLook = TakePlan(noOrder, RouteOf({a, b}), 1000);
        Check(KeptBy(keptSame, sameLook) == OrderKept::First && KeptBy(keptBehind, behindLook) == OrderKept::Working &&
                  KeptBy(replacedNow, {}) == OrderKept::None && KeptBy(noOrder, noLook) == OrderKept::None &&
                  !RouteRowDue(OrderReplaced(keptSame), false, keptSame.slot.Changes(), keptSame.slot),
              "kept: a plan that begins with the running order keeps it as the first stop, an order outlasting "
              "another first stop is kept behind it (kept_working), a replaced or absent order is not kept; a kept "
              "order writes no goal row (mutant: KeptBy by the replaced flag alone, every kept order First)");

        // Every pair of a held and a refreshed route over three field orders, two of them one quest's, in each state
        // of the breaking moments
        std::vector<QuestOrder> const all = {a, c, a2};
        std::size_t pairs = 0;
        std::size_t wrong = 0;
        for (std::uint32_t held = 1; held < 27; ++held)
            for (std::uint32_t fresh = 0; fresh < 27; ++fresh)
                for (std::uint32_t state = 0; state < 8; ++state)
                {
                    auto const routeFrom = [&all](std::uint32_t code)
                    {
                        std::vector<QuestOrder> orders;
                        for (; code; code /= 3)
                            if (std::none_of(orders.begin(), orders.end(),
                                             [&](QuestOrder const& order) { return SameOrder(order, all[code % 3]); }))
                                orders.push_back(all[code % 3]);
                        return orders;
                    };
                    std::vector<QuestOrder> const before = routeFrom(held);
                    std::vector<QuestOrder> const after = routeFrom(fresh);
                    OrderAtPlan const at{
                        .died = (state & 1) != 0, .emptied = (state & 2) != 0, .stalled = (state & 4) != 0};
                    BotGoals pair = running(before);
                    TakePlan(pair, RouteOf(after), 2000, at);
                    bool const same = !after.empty() && SameOrder(after.front(), before.front());
                    bool const replaced = !same && at.Breaks();
                    ++pairs;
                    wrong += OrderReplaced(pair) != replaced;
                    // the order's end, its own or as replaced, gives the new route's orders behind it, or from its
                    // first; a held order's own place in it is passed over
                    EndRouteOrder(pair, before.front(), replaced ? QuestOrderEnd::Replaced : QuestOrderEnd::Done,
                                  FailedWhen(LOG0, 3000));
                    for (std::size_t index = same ? 1 : 0; index < after.size(); ++index)
                    {
                        if (!replaced && SameOrder(after[index], before.front()))
                            continue;
                        wrong += !sameAs(NextOrder(pair, anyOpen, none), after[index]);
                        EndRouteOrder(pair, after[index], QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
                    }
                    wrong += NextOrder(pair, anyOpen, none).step != RouteStep::Done;
                }
        Check(pairs > 5000 && wrong == 0,
              "hold: over every pair of a held and a refreshed route and every state of the breaking moments, the "
              "running order is replaced exactly when the new route begins elsewhere and a moment came; "
              "its end gives the new route's orders and a held order is never given again");
    }
    {
        // WQ18b part 3 (fault F3): the place could not be reached. `time` before the arrival and a failed walk
        // remember the node whole (unreached; a walk given up for danger: danger); the order is over, and every later
        // plan that still names it passes it over
        BotGoals late = running({a, b});
        bool const unreached = EndRouteOrder(late, a, QuestOrderEnd::Time, FailedWhen(LOG0, 2000), false) &&
                               !late.route.running && late.stallRow &&
                               late.stallRow->outcome == StatusEnd::Outcome::TimedOut &&
                               std::string(late.stallRow->note) == "time" &&
                               NodesAt(late, 2000).shut == std::vector<std::uint32_t>{a.node};
        std::size_t failed = 0;
        for (StatusEnd::Outcome const outcome : {StatusEnd::Outcome::Stuck, StatusEnd::Outcome::Abandoned,
                                                 StatusEnd::Outcome::TimedOut, StatusEnd::Outcome::Danger})
        {
            BotGoals goals = running({a});
            OrderFail const cause = outcome == StatusEnd::Outcome::Danger ? OrderFail::Danger : OrderFail::Unreached;
            bool const closed = FailsOrder(outcome) && FailOfOutcome(outcome) == cause &&
                                FailRouteOrder(goals, a, outcome, "no_walk", FailedWhen(LOG0, 2000)) &&
                                !goals.route.running && !OrderReplaced(goals);
            bool const row = goals.stallRow && goals.stallRow->kind == Goals::GoalKind::Quest &&
                             goals.stallRow->judged && !goals.stallRow->refused && goals.stallRow->outcome == outcome &&
                             std::string(goals.stallRow->note) == "no_walk";
            goals.stallRow.reset();
            NodeMemory const memory = NodesAt(goals, 2000);
            bool const done = NextOrder(goals, anyOpen, AloneAt(goals, 2000)).step == RouteStep::Done && goals.planUsed;
            // The live loop: a plan every 5 s that names the unreachable order again (lab13: 36 and 62 times)
            std::size_t given = 0;
            for (std::uint32_t at = 7000; at < BLOCK_MS; at += 5000)
            {
                TakePlan(goals, RouteOf({a}), at);
                given += NextOrder(goals, anyOpen, AloneAt(goals, at)).step == RouteStep::Order;
            }
            // After the block time the place is tried again, once
            TakePlan(goals, RouteOf({a}), 2000 + BLOCK_MS);
            bool const later = sameAs(NextOrder(goals, anyOpen, NodesAt(goals, 2000 + BLOCK_MS)), a);
            std::vector<std::uint32_t> const& left = cause == OrderFail::Danger ? memory.lone : memory.shut;
            failed += closed && row && left == std::vector<std::uint32_t>{a.node} && memory.dry.empty() && done &&
                      given == 0 && later;
        }
        std::size_t takenOver = 0;
        for (StatusEnd::Outcome const outcome :
             {StatusEnd::Outcome::Interrupted, StatusEnd::Outcome::Ordered, StatusEnd::Outcome::Sick,
              StatusEnd::Outcome::Arrived, StatusEnd::Outcome::Finished})
            takenOver += !FailsOrder(outcome) && FailOfOutcome(outcome) == OrderFail::None;
        BotGoals other = running({a, b});
        bool const notItsOrder =
            !FailRouteOrder(other, c, StatusEnd::Outcome::Stuck, "no_walk", FailedWhen(LOG0, 2000)) &&
            other.route.running && !Stalls(other) && !other.stallRow;
        BotGoals stayed = running({a, b});
        bool const stayPassed = !EndRouteOrder(stayed, a, QuestOrderEnd::Time, FailedWhen(LOG0, 2000), true) &&
                                !Stalls(stayed) && sameAs(NextOrder(stayed, anyOpen, none), b);
        Check(unreached && failed == 4 && takenOver == 5 && notItsOrder && stayPassed,
              "switch: an order whose place could not be reached (time before the arrival; its status stuck, "
              "abandoned, timed out by a walk or given up for danger, AW38b) remembers its node whole (unreached, "
              "danger) with one row and is over: a route of that order alone is done, 119 further plans naming it "
              "start none, and it is tried again after the block time; a stay that passed at the place and a "
              "take-over remember nothing (mutants: FailOrder without the block, FailOfEnd for dry only)");
    }
    {
        BotGoals goals = running({a, b});
        OrderNotStarted(goals);
        Check(!goals.route.running && sameAs(NextOrder(goals, anyOpen, none), a),
              "switch: an order its executor refused to start is given again");
    }
}

// One tick's inputs to upstream's grind pick "attack anything" (NewRpgGrindMultiplier)
struct GrindTick
{
    bool led{false};
    bool openWorld{false};
    Active goal;
    bool startsFights{false};
    bool sick{false};
    bool travelling{false};
    bool giverNear{false};    // a giver the bot's status would visit is near
    bool questTarget{false};  // the quest executor holds a target
};

// The multiplier: the pure rule, then upstream's two terms where it leaves the pick to them
bool GrindRuns(GrindTick const& t)
{
    GrindPick const pick = GrindPickOf(t.led, t.openWorld, t.goal, t.startsFights, t.sick, t.travelling);
    return pick == GrindPick::Allow || (pick == GrindPick::Upstream && !t.questTarget && !t.giverNear);
}

// The three multipliers before WQ39 (giver visit with nofight and trip, sickness, quest target), every bot alike
bool GrindRunsBefore(GrindTick const& t)
{
    return t.startsFights && !t.travelling && !t.giverNear && !t.sick && !t.questTarget;
}

// WQ.45's invariant, the count of ticks that break it: a bot the planner leads in the open world picks a mob only
// while its goal is a chosen grind (and never under nofight, sick or on a trip); every other bot picks as before
template <typename Rule>
std::size_t GrindBreaks(Rule rule, std::vector<Active> const& goals)
{
    std::size_t breaks = 0;
    for (int bits = 0; bits < 128; ++bits)
        for (Active const& goal : goals)
        {
            GrindTick t;
            t.led = (bits & 1) != 0;
            t.openWorld = (bits & 2) != 0;
            t.startsFights = (bits & 4) != 0;
            t.sick = (bits & 8) != 0;
            t.travelling = (bits & 16) != 0;
            t.giverNear = (bits & 32) != 0;
            t.questTarget = (bits & 64) != 0;
            t.goal = goal;
            bool const runs = rule(t);
            if (t.led && t.openWorld)
                breaks += runs != (GrindChosen(goal) && t.startsFights && !t.sick && !t.travelling);
            else
                breaks += runs != GrindRunsBefore(t);
        }
    return breaks;
}

// Questing-4 QU34 (items 2 and 4, P1, P3): the plan's switch over a walk under way. A due errand breaks it, and the
// goal resumed after the errand takes the fresh route's first order; at 1 of 8 credits left the walk finishes first
// and the errand follows at its end; a clearly better goal waits for that end too; a pick-up gives the order again
void OrderToItsEnd()
{
    constexpr std::uint64_t LOG0 = 11;
    using Word = QuestOrderWord;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    auto const sameAs = [](RouteNext const& next, QuestOrder const& order)
    { return next.step == RouteStep::Order && next.order && SameOrder(*next.order, order); };
    QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    QuestOrder const c = OrderAt(9, 9, Word::Field, {{4, 0, 5}});
    QuestOrder const a2 = OrderAt(6, 6, Word::Field, {{1, 0, 2}});
    QuestOrder const handIn = OrderAt(5, 0, Word::HandIn, {{1, ORDER_HAND_IN, 1}});
    NodeMemory const none;
    auto const option = [](Goals::GoalKind kind, std::uint32_t target, float rate)
    {
        Goals::Option made;
        made.kind = kind;
        made.target = target;
        made.minutes = 10.0f;
        made.valuePerMinute = rate;
        made.value = rate * made.minutes;
        made.reason = "made";
        return made;
    };
    Goals::Option route = option(Goals::GoalKind::Quest, 0, 100.0f);
    route.targetType = Goals::TargetType::Route;
    Goals::Option errand = option(Goals::GoalKind::Errand, 7, 50.0f);
    errand.level = Goals::NeedLevel::Pressing;
    errand.reason = "repair_due";
    Goals::Ranked due;
    due.ok = true;
    due.options = {errand, route};
    Goals::Ranked better;
    better.ok = true;
    Goals::Option farRoute = option(Goals::GoalKind::Quest, 30, 400.0f);
    farRoute.targetType = Goals::TargetType::Route;  // QU37: a far route, better by the margin inside the quest goal
    better.options = {farRoute, route};
    // the bot walks to its first order, and a fresh route begins elsewhere but works the order's quest
    auto const walking = [&](QuestOrder const& first)
    {
        BotGoals goals;
        TakePlan(goals, RouteOf({first, c}), 1000);
        NextOrder(goals, anyOpen, none);
        TakePlan(goals, RouteOf({c, a2}), 2000);
        return goals;
    };
    // the plan's switch as the service asks it, the order's quests at `left` of their work
    auto const decide = [&](BotGoals& goals, Goals::Ranked const& fresh, float left)
    {
        Goals::ReplanInput in;
        in.current = {Goals::GoalKind::Quest, 0, 100.0f, false, false, Goals::TargetType::Route};
        in.fresh = &fresh;
        in.delta.orderEnd = std::exchange(goals.orderEnded, false);
        in.delta.situation = !in.delta.orderEnd;
        in.orderRuns = OrderUnderWay(goals);
        in.finishFirst = in.orderRuns && FinishesFirst(*goals.route.running, [left](std::uint32_t) { return left; });
        Goals::Replan const replan = Goals::ReplanDecision(in);
        NoteReplan(goals, replan);
        return replan;
    };

    // Groups and guilds WS19b (WS.72), PX2b: the way to its party's meeting place against the running order, ranked
    // first and second
    Goals::Option const join = option(Goals::GoalKind::Join, 42, 200.0f);
    Goals::Ranked offered;
    offered.ok = true;
    offered.options = {join, route};
    Goals::Ranked second = offered;
    second.options = {errand, join, route};
    auto const joined = [&](Goals::Ranked const& fresh, bool targetInHand, BotGoals& goals)
    {
        goals = walking(a);
        Goals::ReplanInput in;
        in.current = {Goals::GoalKind::Quest, 0, 100.0f, false, false, Goals::TargetType::Route};
        in.fresh = &fresh;
        in.delta.situation = true;
        in.orderRuns = OrderUnderWay(goals);
        in.targetInHand = targetInHand;
        Goals::Replan const replan = Goals::ReplanDecision(in);
        NoteReplan(goals, replan);
        return replan;
    };
    BotGoals free;
    Goals::Replan const takes = joined(offered, false, free);
    BotGoals held;
    Goals::Replan const holds = joined(offered, true, held);
    BotGoals behind;
    Goals::Replan const ranksSecond = joined(second, false, behind);
    Check(takes.verdict == Goals::ReplanVerdict::Switch && takes.chosen && takes.chosen->target == 42 &&
              !free.routeDues.switchWaits && holds.verdict == Goals::ReplanVerdict::Stay && holds.deferred &&
              !OrderReplaced(held) && held.routeDues.switchWaits && ranksSecond.chosen &&
              ranksSecond.chosen->kind == Goals::GoalKind::Errand,
          "order: a Join ranked first takes the bot from the running order; with its target in hand it waits for the "
          "order's end; ranked behind a due errand it is not taken (mutant: the Join always waits)");

    // Guilds WGU3b: the guild's meeting does the same
    Goals::Ranked meeting = offered;
    meeting.options.front().kind = Goals::GoalKind::GuildMeet;
    BotGoals leaves;
    Goals::Replan const sets = joined(meeting, false, leaves);
    BotGoals fights;
    Goals::Replan const inFight = joined(meeting, true, fights);
    Check(sets.verdict == Goals::ReplanVerdict::Switch && sets.chosen &&
              sets.chosen->kind == Goals::GoalKind::GuildMeet && !leaves.routeDues.switchWaits &&
              inFight.verdict == Goals::ReplanVerdict::Stay && inFight.deferred && !OrderReplaced(fights),
          "order: the guild's meeting takes the bot from the running order too, and waits while its target is in hand");

    BotGoals goes = walking(a);
    bool const goesOn = !OrderReplaced(goes) && IsRouteOrder(goes, a);
    BotGoals broken = walking(a);
    Goals::Replan const breaks = decide(broken, due, 5.0f / 8.0f);
    // CN.73: the errand takes the bot from the order, and the place decides at the return
    BotSpot const left{0, 100.0f, 100.0f};
    NoteOrderLeft(broken, a, StatusEnd::Outcome::Interrupted, left);
    bool const aside = !OrderReplaced(broken) && broken.route.state.aside;
    BotGoals besides = broken;
    bool const inPlace = sameAs(NextOrder(besides, anyOpen, none, MovedFrom(besides.route.left, left)), a);
    BotSpot const town{0, 400.0f, 100.0f};
    bool const afterErrand = sameAs(NextOrder(broken, anyOpen, none, MovedFrom(broken.route.left, town)), c);
    Check(goesOn && breaks.verdict == Goals::ReplanVerdict::Switch && breaks.reason == "repair_due" && aside &&
              inPlace && afterErrand,
          "order: a walk under way goes on under a fresh route with another first stop; a due errand takes the bot "
          "from it at once and ends nothing: back in place the walk goes on, back from town the fresh route's first "
          "order is given (mutant: a pressing need ends the order)");

    BotGoals finishing = walking(a);
    Goals::Replan const waits = decide(finishing, due, 1.0f / 8.0f);
    bool const stillRuns = !OrderReplaced(finishing) && IsRouteOrder(finishing, a);
    EndRouteOrder(finishing, a, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
    bool const ended = finishing.orderEnded;
    bool const next = sameAs(NextOrder(finishing, anyOpen, none), c);
    Goals::Replan const follows = decide(finishing, due, 1.0f / 8.0f);
    BotGoals handing = walking(handIn);
    Goals::Replan const handInWaits = decide(handing, due, 1.0f);
    errand.level = Goals::NeedLevel::None;
    errand.forced = true;
    Goals::Ranked forced;
    forced.ok = true;
    forced.options = {errand, route};
    BotGoals sick = walking(a);
    Goals::Replan const forcedBreaks = decide(sick, forced, 1.0f / 8.0f);
    Check(waits.verdict == Goals::ReplanVerdict::Stay && waits.reason == "finish_first" && stillRuns && ended && next &&
              follows.verdict == Goals::ReplanVerdict::Switch && follows.chosen && follows.chosen->target == 7 &&
              handInWaits.reason == "finish_first" && forcedBreaks.verdict == Goals::ReplanVerdict::Switch &&
              !OrderReplaced(sick) && !sick.routeDues.switchWaits,
          "order: at 1 of 8 credits left the walk finishes first and the errand starts at the first plan after its "
          "own end; a hand-in has no work left; a forced option never waits (mutant: a due errand breaks every "
          "order)");
    {
        // Questing-4 QU35: a route order done is a checkpoint, which ranks the goal, and the next order under way
        // holds no switch back; a moment a Keep met stays for the plan that decides, which reads and spends it (review
        // note 2: no clock ranks the goal again)
        BotGoals doneAt = walking(a);
        bool const none0 = !doneAt.checkpoint;
        EndRouteOrder(doneAt, a, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
        bool const set = doneAt.checkpoint;
        NextOrder(doneAt, anyOpen, none);
        Goals::Delta const atKeep = MomentsOf(doneAt);  // a fresh plan the bot kept: nothing spent
        Goals::ReplanInput in;
        in.current = {Goals::GoalKind::Quest, 0, 100.0f, false, false, Goals::TargetType::Route};
        in.fresh = &better;
        in.delta = MomentsOf(doneAt);
        in.orderRuns = OrderUnderWay(doneAt);
        Goals::Replan const ranked = Goals::ReplanDecision(in);
        SpendMoments(doneAt);
        BotGoals crossed = walking(a);
        crossed.situationChanged = true;
        crossed.stall = true;
        Goals::Delta const kept = MomentsOf(crossed);
        SpendMoments(crossed);
        Goals::Delta const spent = MomentsOf(crossed);
        Check(none0 && set && atKeep.checkpoint && in.orderRuns && ranked.verdict == Goals::ReplanVerdict::Switch &&
                  ranked.reason == "checkpoint" && !doneAt.checkpoint && kept.situation && kept.stall &&
                  !spent.situation && !spent.stall && !crossed.situationChanged,
              "moments: a route order done is a checkpoint that ranks the goal, and the next order under way holds "
              "no switch back; a moment survives a Keep, and the plan that decides reads and spends it (mutant: a "
              "Keep spends the moment)");
    }

    BotGoals margin = walking(a);
    Goals::Replan const later = decide(margin, better, 1.0f);
    bool const marginRuns = !OrderReplaced(margin) && margin.routeDues.switchWaits;
    EndRouteOrder(margin, a, QuestOrderEnd::Time, FailedWhen(LOG0, 4000));
    NextOrder(margin, anyOpen, none);
    Goals::Replan const atEnd = decide(margin, better, 1.0f);
    Check(later.verdict == Goals::ReplanVerdict::Stay && later.reason == "order_first" && marginRuns &&
              atEnd.verdict == Goals::ReplanVerdict::Switch && atEnd.reason == "order_end",
          "order: a clearly better goal waits for the walk's own end and starts at the plan after it (order_end) "
          "(mutant: a margin switch ends the walk)");

    // Planner PN7 (PN6's diagnosis, lab27 mark #130): a wanted errand at hand (wanted training) rides on a stop, since
    // the at-hand radius has no direction. Over a walk under way it waits for the walk's end. A fresh route that no
    // longer serves the walk replaces its order, which the bot still walks: the plan that replaced it stays and sets
    // no wait, the replaced end is no stop (a wait from before outlives it), and the new order's own end picks the
    // errand up, though the route's next order walks. A checkpoint a held ask passed is no stop
    Goals::Option wanted = option(Goals::GoalKind::Errand, 911, 4.68f);
    wanted.level = Goals::NeedLevel::Wanted;
    wanted.SetErrand(Goals::ErrandPurpose::Training);
    Goals::Ranked atHand;
    atHand.ok = true;
    atHand.options = {wanted, route};
    // the plan's switch as the service asks it (ConsiderSwitch: TakeGoals' replaced and wasReplaced)
    auto const pickUpAt = [&](BotGoals& goals, bool wasReplaced)
    {
        Goals::ReplanInput in;
        in.current = {Goals::GoalKind::Quest, 0, 100.0f, false, false, Goals::TargetType::Route};
        in.fresh = &atHand;
        in.delta = MomentsOf(goals);
        in.delta.situation = true;  // the mark's moment: a quest pick-up round's plan
        in.delta.needAtHand = true;
        in.orderRuns = OrderUnderWay(goals);
        in.orderReplacedNow = OrderReplaced(goals) && !wasReplaced;
        Goals::Replan const replan = Goals::ReplanDecision(in);
        SpendMoments(goals);
        NoteReplan(goals, replan);
        return replan;
    };
    auto const picks = [](Goals::Replan const& replan)
    {
        return replan.verdict == Goals::ReplanVerdict::PickUp && replan.chosen && replan.chosen->target == 911 &&
               replan.reason == "opportunity_at_hand";
    };
    BotGoals keeps = walking(a);
    Goals::Replan const waitsForWalk = pickUpAt(keeps, false);
    BotGoals replacing;
    TakePlan(replacing, RouteOf({a, c}), 1000);
    NextOrder(replacing, anyOpen, none);
    bool const wasReplaced = OrderReplaced(replacing);
    QuestOrder const d = OrderAt(3, 3, Word::Field, {{6, 0, 2}});
    TakePlan(replacing, RouteOf({c, d}), 2000, LeftLog(a));
    bool const replacedWalks = OrderReplaced(replacing) && !OrderUnderWay(replacing);
    Goals::Replan const stays = pickUpAt(replacing, wasReplaced);
    bool const noWait = !replacing.routeDues.switchWaits;
    replacing.routeDues.switchWaits = true;  // a margin switch an earlier plan deferred (`margin` above)
    EndRouteOrder(replacing, a, QuestOrderEnd::Replaced, FailedWhen(LOG0, 3000));
    bool const noStop = !replacing.orderEnded && !replacing.checkpoint && replacing.routeDues.switchWaits;
    bool const nextIsC = sameAs(NextOrder(replacing, anyOpen, none), c);
    EndRouteOrder(replacing, c, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
    bool const stopAt = replacing.orderEnded && replacing.checkpoint;
    NextOrder(replacing, anyOpen, none);
    bool const nextWalks = OrderUnderWay(replacing);
    Goals::Replan const atNewEnd = pickUpAt(replacing, OrderReplaced(replacing));
    BotGoals passedBy = walking(a);
    EndRouteOrder(passedBy, a, QuestOrderEnd::Done, FailedWhen(LOG0, 4000));
    NextOrder(passedBy, anyOpen, none);
    passedBy.stopPassed = true;  // its status end held the ask (StatusEndAsks, HeldAsk)
    Goals::Replan const passedStays = pickUpAt(passedBy, false);
    Check(
        !OrderReplaced(keeps) && waitsForWalk.verdict == Goals::ReplanVerdict::Stay && waitsForWalk.deferred &&
            replacedWalks && stays.verdict == Goals::ReplanVerdict::Stay && !stays.deferred &&
            stays.reason == "order_first" && noWait && noStop && nextIsC && stopAt && nextWalks && picks(atNewEnd) &&
            OrderUnderWay(passedBy) && passedStays.verdict == Goals::ReplanVerdict::Stay && passedStays.deferred,
        "PN7: a wanted errand at hand waits for a walk under way, and for a walk a fresh route replaced (no wait set, "
        "its end no stop); the new order's own end picks it up (opportunity_at_hand) while the next order walks; a "
        "checkpoint a held ask passed waits (mutant: the replaced walk counted as no order)");
}

void GrindRules()
{
    Active const none;
    Active const grind = GoalOf(Goals::GoalKind::Grind, 12, Source::Planner);
    Active const bridgeGrind = GoalOf(Goals::GoalKind::Grind, 12, Source::Bridge);
    Active const moneySpot = Typed(Goals::GoalKind::Money, Goals::TargetType::Spot, "money");
    Active const moneyNode = Typed(Goals::GoalKind::Money, Goals::TargetType::Node, "money");
    Active const classTrip = Typed(Goals::GoalKind::Quest, Goals::TargetType::Camp, "class_quest");
    Active const route = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, "route", 0);
    std::vector<Active> others = {none, moneyNode, classTrip, route};
    for (Goals::GoalKind const kind :
         {Goals::GoalKind::MoveZone, Goals::GoalKind::Errand, Goals::GoalKind::BuyBag, Goals::GoalKind::SickWait,
          Goals::GoalKind::Gather, Goals::GoalKind::Hearth, Goals::GoalKind::TravelElsewhere, Goals::GoalKind::Fish,
          Goals::GoalKind::Join, Goals::GoalKind::Dungeon, Goals::GoalKind::Objective, Goals::GoalKind::GuildMeet})
        others.push_back(GoalOf(kind, 7, Source::Planner));

    bool chosen = GrindChosen(grind) && GrindChosen(bridgeGrind) && GrindChosen(moneySpot);
    bool otherChosen = false;
    for (Active const& goal : others)
        otherChosen = otherChosen || GrindChosen(goal);
    Check(chosen && !otherChosen,
          "grind chosen (WQ.45): a grind goal (planner or bridge) and a money goal at a spot; no goal, a money goal at "
          "a node, every quest goal and every other kind are none");

    // An interlude in front of a grind goal: the goal waits behind it and picks no mob meanwhile
    BotGoals goals;
    goals.slot.Set(grind);
    goals.slot.Set(GoalOf(Goals::GoalKind::Errand, 3, Source::Planner));
    Check(goals.slot.Holds(Goals::GoalKind::Grind) && !GrindChosen(goals.slot.Query()),
          "grind chosen: an errand in front of a grind goal is none while it runs");

    std::vector<Active> all = others;
    all.insert(all.end(), {grind, bridgeGrind, moneySpot});
    std::size_t const breaks = GrindBreaks(GrindRuns, all);
    std::size_t const before = GrindBreaks(GrindRunsBefore, all);
    // Economy EC9b: the named pick's gate opens only with every term, and opens nothing for "attack anything"
    int named = 0;
    for (int bits = 0; bits < 16; ++bits)
        named += WayPickAllowed((bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0) != (bits == 7);
    Check(named == 0, "grind gate: the kill on the way needs a led bot, the open world, no nofight and no sickness");
    std::printf("  grind ticks: %zu breaks now, %zu with the three old multipliers\n", breaks, before);
    Check(breaks == 0 && before > 0,
          "grind pick (WQ.45): a planner-led open-world bot picks a mob only under a chosen grind, not under "
          "nofight, sick or on a trip; upstream's bots and instances pick as before (mutant: the three old "
          "multipliers break it)");

    // The ticks of the two cases kill-q7 and kill-among-others: a released bot on a test order, no goal, seeking
    GrindTick seeking;
    seeking.led = true;
    seeking.openWorld = true;
    seeking.startsFights = true;
    GrindTick held = seeking;
    held.led = false;
    Check(!GrindRuns(seeking) && GrindRunsBefore(seeking) && GrindRuns(held),
          "grind pick: a led bot seeking its order's next target picks no mob between two targets; a held bot still "
          "does (upstream's kinds keep their pick)");
}

// Questing WQ42 (3.11 part 5): route orders that end one after another where the first of them began, without a
// credit, an accept or a hand-in, end the route's goal as failed at the third such end, and its key is blocked as a
// goal's without progress is (WQ6b's block); any progress or a move counts anew. An end the book holds is not counted
// (CN.69)
void RouteInPlace()
{
    constexpr std::uint32_t BLOCK_MS = 10 * 60 * 1000;
    constexpr std::uint64_t LOG0 = 11;
    constexpr std::uint64_t LOG1 = 12;
    constexpr std::uint64_t HUB_KEY = 40;
    using Word = QuestOrderWord;
    Active const routeGoal = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0);
    std::uint64_t const routeKey = GoalKey(routeGoal, Executor::Route);
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    NodeMemory const none;
    BotSpot const spot{0, 100.0f, 100.0f};
    BotSpot const near{0, 107.0f, 100.0f};  // 7 yd from spot
    BotSpot const away{0, 115.0f, 100.0f};  // 15 yd from spot
    BotSpot const otherMap{1, 100.0f, 100.0f};
    std::vector<QuestOrder> orders;
    for (std::int32_t cell = 0; cell < 8; ++cell)
        orders.push_back(OrderAt(cell * 3, 0, Word::Field, {{static_cast<std::uint32_t>(cell + 1), 0, 3}}));
    // A bot on its route's goal as the service walks it: each order starts where the bot stands (StartRoute) and ends
    // by its own end (replaced) or a failed walk (no_walk), whose node the book holds
    struct Bot
    {
        BotGoals goals;
        std::uint64_t log{LOG0};
        std::uint32_t nowMs{2000};
        std::vector<StallRow> rows;
    };
    auto const begin = [&]()
    {
        Bot bot;
        TakePlan(bot.goals, RouteOf(orders), 1000);
        BeginRun(bot.goals, routeKey, LOG0);
        return bot;
    };
    auto const order = [&](Bot& bot, BotSpot const& start, BotSpot const& end, bool fails, std::uint64_t endLog)
    {
        RouteNext const next = NextOrder(bot.goals, anyOpen, none);
        if (next.step != RouteStep::Order)
            return;
        QuestOrder const ended = *next.order;
        NoteRouteStart(bot.goals, start, bot.log);
        bot.nowMs += 10000;
        bool const route = IsRouteOrder(bot.goals, ended);
        bool const node = fails
                              ? FailRouteOrder(bot.goals, ended, StatusEnd::Outcome::Abandoned, "no_walk",
                                               FailedWhen(endLog, bot.nowMs))
                              : EndRouteOrder(bot.goals, ended, QuestOrderEnd::Replaced, FailedWhen(endLog, bot.nowMs));
        if (node)
            bot.rows.push_back(*std::exchange(bot.goals.stallRow, std::nullopt));
        if (route && EndInPlace(bot.goals, ended, NodesAt(bot.goals, bot.nowMs), end, endLog, bot.nowMs, 0))
            bot.rows.push_back(*std::exchange(bot.goals.stallRow, std::nullopt));
        bot.log = endLog;
    };
    auto const going = [&](Bot const& bot)
    { return bot.goals.run.running && GoalApply::MayStart(bot.goals, routeKey, bot.nowMs, 0); };

    {
        Bot bot = begin();
        order(bot, spot, spot, false, LOG0);
        order(bot, spot, near, false, LOG0);
        order(bot, spot, spot, true, LOG0);
        bool const afterTwo = going(bot) && bot.rows.size() == 1;
        order(bot, spot, spot, false, LOG0);
        StallRow const last = bot.rows.empty() ? StallRow{} : bot.rows.back();
        Check(afterTwo && !bot.goals.run.running && !GoalApply::MayStart(bot.goals, routeKey, bot.nowMs, 0) &&
                  bot.rows.size() == 2 && std::string(bot.rows[0].note) == "no_walk" &&
                  last.kind == Goals::GoalKind::Quest && last.judged && last.outcome == StatusEnd::Outcome::Abandoned &&
                  std::string(last.note) == IN_PLACE_WORD,
              "route in place: the third order that ends within 10 yd of where the first began, without progress and "
              "with nothing in the book (replaced), ends the route's run and blocks its key, with the row "
              "abandoned/in_place; a failed walk between them, whose node the book holds, is not counted (mutants: no "
              "bound, EndInPlace ends nothing; every end counts)");
        TakePlan(bot.goals, RouteOf(orders), 60000);
        StartFacts facts;
        facts.key = routeKey;
        facts.log = LOG0;
        facts.gameMs = bot.nowMs + 1000;
        int starts = 0;
        StartResult const again = StartActive(bot.goals, Goals::GoalKind::Quest, Executor::Route, facts,
                                              [&]()
                                              {
                                                  ++starts;
                                                  return true;
                                              });
        Check(!bot.goals.run.running && again == StartResult::Stalled && starts == 0 &&
                  GoalApply::MayStart(bot.goals, HUB_KEY, facts.gameMs, 0) &&
                  GoalApply::MayStart(bot.goals, routeKey, bot.nowMs + BLOCK_MS + 1, 0),
              "route in place: a fresh plan then starts no route order (the run no longer goes on, a new route goal "
              "stalls) while the bot's other goals may start; the stall ends with its pause (mutant: no bound)");
    }
    {
        Bot moved = begin();
        order(moved, spot, spot, false, LOG0);
        order(moved, spot, spot, false, LOG0);
        order(moved, spot, away, false, LOG0);
        bool const reset = going(moved);
        order(moved, away, away, false, LOG0);
        order(moved, away, away, false, LOG0);
        bool const counting = going(moved);
        order(moved, away, away, false, LOG0);
        Check(reset && counting && !going(moved),
              "route in place: an end 15 yd from where the first began counts anew, and three ends at the new spot "
              "fail the route (mutant: the distance is not checked, or the anchor stays at the first spot)");
    }
    {
        Bot progress = begin();
        order(progress, spot, spot, false, LOG0);
        order(progress, spot, spot, false, LOG0);
        order(progress, spot, spot, false, LOG1);
        bool const credit = going(progress) && progress.rows.empty();
        order(progress, spot, spot, false, LOG1);
        order(progress, spot, spot, false, LOG1);
        order(progress, spot, otherMap, false, LOG1);
        bool const map = going(progress);
        Bot released = begin();
        order(released, spot, spot, false, LOG0);
        order(released, spot, spot, false, LOG0);
        Release(released.goals);
        BeginRun(released.goals, routeKey, LOG0);
        order(released, spot, spot, false, LOG0);
        Check(credit && map && going(released) && released.goals.inPlace.count == 1,
              "route in place: an end at another log (a credit, an accept, a hand-in) or on another map counts anew, "
              "and a test's release clears the count (mutant: the log or the map is not checked)");
    }
    {
        BotGoals goals;
        TakePlan(goals, RouteOf(orders), 1000);
        BeginRun(goals, routeKey, LOG0);
        std::uint32_t nowMs = 2000;
        for (int end = 0; end < 4; ++end)
        {
            NextOrder(goals, anyOpen, none);
            QuestOrder const ended = *goals.route.running;
            FailRouteOrder(goals, ended, StatusEnd::Outcome::Abandoned, "no_walk", FailedWhen(LOG0, nowMs += 1000));
        }
        Check(goals.run.running && GoalApply::MayStart(goals, routeKey, nowMs, 0) && goals.inPlace.count == 0,
              "route in place: an order's end without the bot's spot (a test's order, EndRouteOrder alone) counts "
              "nothing");
    }
}

// CN24d1 (CN.69): no order loops where the bot stands. Every route of one or two orders that each end at once at the
// bot's spot, with an unchanged log and a new plan of the same orders after each end, over the real walk (NextOrder,
// EndRouteOrder): an order the book keeps the bot from is given once, and the ends of those it does not and of field
// orders at a dry node come together to IN_PLACE_ENDS, also when the dry hold is over before the next plan.
// `guarded` false is the mutant without the guard (EndInPlace)
void RouteNoLoop()
{
    constexpr std::uint64_t LOG = 11;
    constexpr int ROUNDS = 50;  // 10 s each: within the first pause, which lasts 10 min
    using Word = QuestOrderWord;
    struct Shape
    {
        QuestOrder order;
        QuestOrderEnd end;
        bool reached;
        bool booked;      // the book keeps the bot from the same order
        bool dry{false};  // as a dry node, which still counts
    };
    auto const field = [](std::int32_t cell) { return OrderAt(cell * 3, 0, Word::Field, {{1, 0, 3}}); };
    auto const handIn = [](std::int32_t cell) { return OrderAt(cell * 3, 1, Word::HandIn, {{2, 0, 1}}); };
    auto const goThere = [](std::int32_t cell, std::uint32_t node)
    {
        QuestOrder order = OrderAt(cell * 3, 2, Word::Way, {});  // as GroupRoute's FarShare
        order.end = QuestOrderEnd::Arrived;
        order.stop = QuestStopKind::Far;
        order.node = node;
        return order;
    };
    auto const waits = [](std::int32_t cell)
    {
        QuestOrder order = OrderAt(cell * 3, 3, Word::Way, {});  // a member that waits at the group's shop
        order.stop = QuestStopKind::Service;
        order.node = 0;
        order.serviceEntry = 70 + static_cast<std::uint32_t>(cell);
        return order;
    };
    std::vector<Shape> const shapes = {
        {goThere(0, 9), QuestOrderEnd::Arrived, true, false},  // the group's far stop, a mate still on its way
        {goThere(1, 0), QuestOrderEnd::Arrived, true, false},  // a person's place without a node
        {handIn(2), QuestOrderEnd::Bags, true, false},
        {handIn(3), QuestOrderEnd::NoEnder, true, false},
        {handIn(4), QuestOrderEnd::EnderAway, true, false},
        {handIn(5), QuestOrderEnd::Dry, true, false},  // the node is dry, which leaves a hand-in there open
        {handIn(6), QuestOrderEnd::Time, false, true},
        {field(7), QuestOrderEnd::Time, true, false},
        {field(8), QuestOrderEnd::Replaced, true, false},
        {field(9), QuestOrderEnd::Done, true, false},
        {field(10), QuestOrderEnd::Dry, true, true, true},
        {field(11), QuestOrderEnd::Stall, true, true, true},
        {field(12), QuestOrderEnd::Time, false, true},
        {goThere(13, 0), QuestOrderEnd::Time, false, true},
        {waits(14), QuestOrderEnd::Time, true, false},
        {waits(15), QuestOrderEnd::Dry, true, false},  // the bot's book never holds a group's shop stop (CN.67)
    };
    BotSpot const spot{0, 100.0f, 100.0f};
    std::uint64_t const routeKey =
        GoalKey(Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0), Executor::Route);
    // How often each order of the route was given
    auto const walk = [&](std::vector<Shape> const& route, bool guarded, std::uint32_t holdMs = 0)
    {
        std::vector<int> given(route.size(), 0);
        std::vector<QuestOrder> orders;
        for (Shape const& shape : route)
            orders.push_back(shape.order);
        BotGoals goals;
        std::uint32_t nowMs = 1000;
        for (int round = 0; round < ROUNDS; ++round, nowMs += 10000)
        {
            TakePlan(goals, RouteOf(orders), nowMs);
            if (!goals.run.running && !GoalApply::MayStart(goals, routeKey, nowMs, 0))
                break;
            if (!goals.run.running)
                BeginRun(goals, routeKey, LOG);
            while (NextOrder(
                       goals, [](QuestOrderNeed const&) { return true; }, AloneAt(goals, nowMs))
                       .step == RouteStep::Order)
            {
                QuestOrder const order = *goals.route.running;
                std::size_t const at = SameOrder(order, orders.front()) ? 0 : 1;
                ++given[at];
                NoteRouteStart(goals, spot, LOG);
                FailedAt when = FailedWhen(LOG, nowMs);
                if (holdMs)
                    when.endsMs = nowMs + holdMs;  // the node's first respawn
                EndRouteOrder(goals, order, route[at].end, when, route[at].reached);
                if (guarded)
                    EndInPlace(goals, order, NodesAt(goals, nowMs), spot, LOG, nowMs, 0);
                if (!goals.run.running)
                    break;
            }
        }
        return given;
    };
    int wrong = 0;
    int unguarded = 0;
    int open = 0;
    auto const judge = [&](std::vector<Shape> const& route)
    {
        std::vector<int> const given = walk(route, true);
        std::vector<int> const free = walk(route, false);
        int counted = 0;
        bool anyOpen = false;
        bool right = true;
        for (std::size_t i = 0; i < route.size(); ++i)
        {
            anyOpen = anyOpen || !route[i].booked;
            counted += route[i].booked && !route[i].dry ? 0 : given[i];
            right = right && (!route[i].booked || given[i] <= 1);
            open += !route[i].booked;
            unguarded += !route[i].booked && free[i] >= ROUNDS;
        }
        int dryOnce = 0;
        for (Shape const& shape : route)
            dryOnce += shape.dry;
        right = right && counted == (anyOpen ? IN_PLACE_ENDS : dryOnce);
        if (!right && wrong++ < 5)
            std::printf("  no loop: ends %s and %s, given %d and %d times\n", QuestOrderEndName(route.front().end),
                        QuestOrderEndName(route.back().end), given.front(), given.back());
    };
    for (Shape const& first : shapes)
    {
        judge({first});
        for (Shape const& second : shapes)
            if (!SameOrder(first.order, second.order))
                judge({first, second});
    }
    Check(wrong == 0,
          "no loop: orders that end where the bot stands, one or two on a route planned anew after each end, are "
          "given once where the book holds them, and end three times together where it does not or holds a dry node "
          "(mutants: EndInPlace ends nothing; it counts only ends without a cause)");
    // A dry hold shorter than the time to the next plan: the order is given again, and only the count stops it
    std::vector<Shape> dry;
    std::copy_if(shapes.begin(), shapes.end(), std::back_inserter(dry), [](Shape const& shape) { return shape.dry; });
    std::vector<int> const alone = walk({dry.front()}, true, 5000);
    std::vector<int> const both = walk(dry, true, 5000);
    Check(dry.size() == 2 && alone[0] == IN_PLACE_ENDS && both[0] + both[1] == IN_PLACE_ENDS &&
              walk({dry.front()}, false, 5000)[0] == ROUNDS,
          "no loop: a field order whose dry node is free again before each new plan is given three times (mutant: "
          "EndInPlace leaves out the orders at a dry node)");
    Check(open > 0 && unguarded == open,
          "no loop: without the guard every order the book does not hold is given at each plan (the check meets the "
          "ends the guard is for)");
}

// A far goal's step as StartFar gives it: its order taken at the first one
RouteNext StepAlone(BotGoals& goals, std::uint32_t node, NodeMemory const& memory,
                    std::function<bool(QuestOrder const&)> const& arrived, FailedAt const& at)
{
    if (!goals.route.trip.alone && !TakeFarOrder(goals, node, memory))
        return {};
    return NextFar(goals, memory, arrived(*goals.route.trip.order), at);
}

// A member's step to its group's far stop as StartFarStop gives it
RouteNext StepToStop(BotGoals& goals, QuestOrder const& order, bool arrived)
{
    TakeFarStop(goals, order);
    return NextFar(goals, {}, arrived, {});
}

// Questing-3 QT3b (PLAN 4 point 2, design 6): the far goal's walk (NextFar): a trip to its order's place first, the
// order once on arrival and never from another map, then done; a trip that ended short is remembered and not given
// again; newer plans leave its order alone; the near route passes over an order of another map; the keys, the goal
// row's option and the replan tell near and far apart
void FarRoute()
{
    constexpr std::uint64_t LOG0 = 11;
    constexpr std::uint32_t NOW = 5000;
    using Word = QuestOrderWord;
    NodeMemory const none;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    QuestOrder const b = OrderAt(5, 0, Word::HandIn, {{2, ORDER_HAND_IN, 1}});
    QuestOrder const f = OrderAt(3, 3, Word::Field, {{7, 0, 2}}, 1);                // the far stop, another map
    QuestOrder const f2 = OrderAt(4, 3, Word::HandIn, {{8, ORDER_HAND_IN, 1}}, 1);  // the far route's later stop
    QuestOrder const g = OrderAt(-20, 9, Word::Field, {{9, 0, 2}}, 1);              // another far place's stop
    auto const farPlan = [&](std::vector<QuestOrder> near)
    {
        auto plan = std::make_shared<Goals::GoalPlan>();
        plan->route.orders = std::move(near);
        plan->route.farRoutes.resize(2);
        plan->route.farRoutes[0].orders = {f, f2};
        plan->route.farRoutes[1].orders = {g};
        return std::shared_ptr<Goals::GoalPlan const>(std::move(plan));
    };
    struct Spot
    {
        std::uint32_t map;
        float x;
        float y;
    };
    Spot bot{0, 0.0f, 0.0f};
    auto const arrived = [&bot](QuestOrder const& order)
    {
        float const dx = order.x - bot.x;
        float const dy = order.y - bot.y;
        return order.mapId == bot.map && dx * dx + dy * dy <= FAR_ARRIVED_YARDS * FAR_ARRIVED_YARDS;
    };
    auto const step = [&](BotGoals& goals, std::uint32_t node, NodeMemory const& memory)
    { return StepAlone(goals, node, memory, arrived, FailedWhen(LOG0, NOW)); };
    auto const is = [](RouteNext const& next, RouteStep kind, QuestOrder const& order)
    { return next.step == kind && next.order && SameOrder(*next.order, order); };
    auto const shut = [](NodeMemory const& memory, std::uint32_t node)
    { return std::binary_search(memory.shut.begin(), memory.shut.end(), node); };

    Active farGoal = GoalOf(Goals::GoalKind::Quest, f.node, Source::Planner);
    farGoal.targetType = Goals::TargetType::Route;
    farGoal.reason = Goals::ROUTE_FAR_REASON;
    Active nearGoal = farGoal;
    nearGoal.target = 0;
    nearGoal.reason = Goals::ROUTE_REASON;
    auto const holdFar = [&farGoal](BotGoals& goals)
    {
        goals.slot.Set(farGoal);
        goals.run.key = GoalKey(farGoal, Executor::Route);
        goals.run.running = true;
    };
    {
        BotGoals goals;
        TakePlan(goals, farPlan({a, b}), 1000);
        holdFar(goals);
        bot = {0, 0.0f, 0.0f};
        bool const trip = is(step(goals, f.node, none), RouteStep::Trip, f) && !goals.route.running &&
                          goals.slot.Query().target == f.node;
        bot = {1, f.x + 30.0f, f.y};  // the trip's own end, short of the point by less than the arrival's yards
        bool const order = is(step(goals, f.node, none), RouteStep::Order, f) && goals.route.running &&
                           SameOrder(*goals.route.running, f);
        // Questing-3 QT5a: the arrival makes the goal the near route's: slot and run under route_0's key, the far
        // order its running order, given again after an interlude, never the held route's orders (the zone left's);
        // once it ended, nothing until the plan the arrival asked for, whose route then gives the next order
        Active const& held = goals.slot.Query();
        bool const rekeyed = held.target == 0 && held.reason == Goals::ROUTE_REASON && !IsFarRoute(held) &&
                             RunsRoute(held) && goals.run.key == GoalKey(nearGoal, Executor::Route) &&
                             !goals.route.trip.alone && goals.route.state.AwaitsPlan() && !AwaitsPlan(goals);
        bool const again = is(NextOrderOnMap(goals, anyOpen, none, 1, true), RouteStep::Order, f);
        goals.slot.Set(GoalOf(Goals::GoalKind::Hearth, 6791, Source::Planner));  // the bind's interlude
        bool const resumed = goals.slot.End(NOW) && goals.slot.Query().target == 0 && RunsRoute(goals.slot.Query());
        OrderNotStarted(goals);  // its executor refused once: given again, still not the held route's
        bool const resumedOrder = is(NextOrderOnMap(goals, anyOpen, none, 1, true), RouteStep::Order, f);
        EndRouteOrder(goals, f, QuestOrderEnd::Time, FailedWhen(LOG0, NOW));
        bool const waits = AwaitsPlan(goals) && NextOrderOnMap(goals, anyOpen, none, 1, true).step == RouteStep::Done &&
                           goals.planUsed && !goals.route.running;
        TakePlan(goals, RouteOf({b, a}), 2000);  // the plan the arrival asked for, the new zone's route
        bool const next =
            !goals.route.state.AwaitsPlan() && is(NextOrderOnMap(goals, anyOpen, none, 0, true), RouteStep::Order, b);
        Check(rekeyed && again && resumed && resumedOrder && waits && next,
              "far (QT5a): on arrival the far goal is the near route's (slot and run keyed route_0) and runs the far "
              "order, given again after an interlude and a refusal; ended, it waits for the asked plan and never "
              "gives the held route's orders of the zone left; the asked plan's route gives the next (mutants: no "
              "re-key, the held route's next order, the goal ended at once)");
        BotGoals there;
        TakePlan(there, farPlan({a}), 1000);
        bot = {1, f.x, f.y};
        bool const atOnce = is(step(there, f.node, none), RouteStep::Order, f) && there.route.state.AwaitsPlan();
        holdFar(there);  // the slot set after the start (StartOption)
        ArrivedAsNear(there, f.node);
        bool const atOnceKeyed = there.slot.Query().target == 0;
        {
            Goals::Ranked ranked;
            ranked.ok = true;
            Goals::Option nearOption;
            nearOption.targetType = Goals::TargetType::Route;
            nearOption.minutes = 12.0f;
            nearOption.valuePerMinute = 40.0f;
            Goals::Option farOption = nearOption;
            farOption.target = f.node;
            farOption.valuePerMinute = 55.0f;
            ranked.options = {farOption, Goals::Option{}, nearOption};
            Goals::RoutePlan route;
            route.farRoutes.resize(2);
            route.farRoutes[0].orders = {g};
            route.farRoutes[1].orders = {f};
            route.farRoutes[0].move = {.zone = 13, .standZone = 40, .standBias = 1.45f, .plainPerMinute = 70.0f};
            route.farRoutes[1].move = {.zone = 12,
                                       .standZone = 40,
                                       .countedTrip = 3.0f,
                                       .contentMinutes = 90.0f,
                                       .taste = 1.1f,
                                       .standBias = 1.45f,
                                       .plainPerMinute = 50.0f};
            std::vector<GoalLog::OptionRow> const rows = GoalLog::RouteOptionRows(ranked, route, 1, 20);
            Check(rows.size() == 2 && std::string(rows[0].word) == "far" && rows[0].zone == 12 &&
                      rows[0].value == 55.0f && rows[0].figures.size() == 5 && rows[0].figures[0].value == 3.0f &&
                      rows[0].figures[1].value == 90.0f && std::string(rows[1].word) == "near" &&
                      rows[1].value == 40.0f && rows[1].figures.size() == 3 && rows[1].figures[0].value == 12.0f &&
                      GoalLog::RouteOptionRows(Goals::Ranked{}, route, 1, 20).empty(),
                  "far (QT3c): the option rows name each route option's worth per minute and minutes, the far one with "
                  "its own move's zone, trip and content (mutant: the first far route's figures)");
            Check(rows.size() == 2 && rows[1].zone == 40 && rows[1].figures.size() == 3 &&
                      rows[1].figures[1].choice == "far_plain" && rows[1].figures[1].value == 70.0f &&
                      rows[1].figures[2].choice == "stand_bias" && rows[1].figures[2].value == 1.45f,
                  "far (QT5a): the near row names the zone the bot stands in, its race bias and the best far place's "
                  "worth per minute without the zone's factors, of every far route (mutant: the shown far route's)");
        }

        Check(trip && order && atOnce && atOnceKeyed,
              "far (QT3b): the far goal's order is a trip to its place first and runs on arrival (at once for a bot "
              "already there, re-keyed once its slot is set); the far route's later stops are not given (mutants: "
              "the order given before the trip, the later stop)");
    }

    {
        BotGoals goals;
        TakePlan(goals, farPlan({a}), 1000);
        bot = {0, f.x, f.y};  // the far stop's point, on the bot's own map
        bool const trip = is(step(goals, f.node, none), RouteStep::Trip, f);
        goals.run.outside = false;  // the trip ended by itself
        bool const failed = step(goals, f.node, none).step == RouteStep::Done && !goals.route.running;
        NodeMemory const memory = NodesAt(goals, NOW + 1000);
        bool const remembered = shut(memory, f.node) && goals.stallRow.has_value();
        goals.route = {};  // the next far goal (StartActive)
        bool const notAgain = step(goals, f.node, memory).step == RouteStep::Done;
        goals.route = {};
        bool const another = is(step(goals, g.node, memory), RouteStep::Trip, g);
        Check(trip && failed && remembered && notAgain && another,
              "far (QT3b): an order of another map is never given: a trip that ended by itself short of the place "
              "(here at its point on the wrong map) ends the goal and remembers the node as not reached, so the same "
              "far order is not given again while another far place's is (mutants: the map unread, the memory "
              "unread)");
    }

    {
        // Planner-4 PW6: a trip whose status ended `arrived` is the arrival at 139 yd from the order's place
        // (zone-end-H); any other end there ends the goal as before
        BotGoals goals;
        TakePlan(goals, farPlan({a}), 1000);
        holdFar(goals);
        bot = {0, 0.0f, 0.0f};
        bool const trip = is(step(goals, f.node, none), RouteStep::Trip, f);
        bot = {0, f.x + 139.0f, f.y};
        NoteStatusEnd(goals, StatusEnd::Outcome::Arrived, false);
        goals.run.outside = false;
        bool const order =
            is(step(goals, f.node, none), RouteStep::Order, f) && goals.route.running && !goals.stallRow.has_value();
        BotGoals other;
        TakePlan(other, farPlan({a}), 1000);
        holdFar(other);
        bot = {0, 0.0f, 0.0f};
        step(other, f.node, none);
        bot = {0, f.x + 139.0f, f.y};
        NoteStatusEnd(other, StatusEnd::Outcome::Finished, false);
        other.run.outside = false;
        bool const failed = step(other, f.node, none).step == RouteStep::Done && other.stallRow.has_value();
        // The review's f-4: the same after an earlier danger end in the run, which no later end replaces
        BotGoals later;
        TakePlan(later, farPlan({a}), 1000);
        holdFar(later);
        NoteStatusEnd(later, StatusEnd::Outcome::Danger, false);
        bot = {0, 0.0f, 0.0f};
        step(later, f.node, none);
        bot = {0, f.x + 139.0f, f.y};
        NoteStatusEnd(later, StatusEnd::Outcome::Arrived, false);
        later.run.outside = false;
        Check(is(step(later, f.node, none), RouteStep::Order, f),
              "far (f-4): a far trip's arrival counts after an earlier danger end (mutant: the trip keeps it)");
        Check(trip && order && failed,
              "far (PW6): a far trip whose status ended `arrived` is the arrival even 139 yd short of the order's "
              "place; another end there fails the trip as before (mutant: the yards test alone stalls it)");
    }

    {
        BotGoals goals;
        TakePlan(goals, farPlan({a}), 1000);
        bot = {0, 0.0f, 0.0f};
        std::uint32_t trips = 0;
        RouteNext next = step(goals, f.node, none);
        while (next.step == RouteStep::Trip && trips <= FAR_TRIPS)
        {
            ++trips;
            goals.run.outside = true;  // an interlude took the bot from its trip
            next = step(goals, f.node, none);
        }
        bool const bounded =
            trips == FAR_TRIPS && next.step == RouteStep::Done && shut(NodesAt(goals, NOW + 1000), f.node);
        BotGoals resumed;
        TakePlan(resumed, farPlan({a}), 1000);
        bot = {0, 0.0f, 0.0f};
        step(resumed, f.node, none);
        resumed.run.outside = true;
        bool const again = is(step(resumed, f.node, none), RouteStep::Trip, f);
        bot = {1, f.x, f.y};
        bool const then = is(step(resumed, f.node, none), RouteStep::Order, f);
        Check(bounded && again && then,
              "far (QT3b): a trip the bot was taken from is given again and then its order on arrival, at most "
              "FAR_TRIPS trips in all, after which the goal ends with the node remembered (mutant: no bound)");
    }

    {
        BotGoals goals;
        TakePlan(goals, RouteOf({a}), 1000);  // a plan without that far route
        bool const noFar = step(goals, f.node, none).step == RouteStep::Done && !goals.route.trip.alone;
        Check(noFar, "far (QT3b): a plan without the far node's route starts nothing");
    }

    {
        BotGoals goals;
        TakePlan(goals, farPlan({a}), 1000);
        bot = {0, 0.0f, 0.0f};
        step(goals, f.node, none);
        TakePlan(goals, RouteOf({a, b}), 2000);  // a plan without the far route, under way
        bot = {1, f.x, f.y};
        bool const kept = is(step(goals, f.node, none), RouteStep::Order, f);
        // Questing-3 QT5a: after arrival the order is the near route's running order: a route that begins with it
        // keeps it, one that begins elsewhere replaces it when nothing of it is left
        PlanLook const begins = TakePlan(goals, RouteOf({f, a}), 3000);  // a near route that begins with the far order
        bool const sameFirst = !OrderReplaced(goals) && KeptMinutes(goals, begins) &&
                               KeptBy(goals, begins) == OrderKept::First && goals.route.next == 1;
        TakePlan(goals, RouteOf({a}), 4000, LeftLog(f));  // one that begins elsewhere, nothing of it left
        bool const otherFirst =
            OrderReplaced(goals) && goals.route.running && SameOrder(*goals.route.running, f) && goals.route.next == 0;
        BotGoals underWay;
        TakePlan(underWay, farPlan({a}), 1000);
        bot = {0, 0.0f, 0.0f};
        step(underWay, f.node, none);
        PlanLook const farLook = TakePlan(underWay, RouteOf({f, a}), 2000);
        bool const leftAlone = !OrderReplaced(underWay) && underWay.route.trip.alone && !KeptMinutes(underWay, farLook);
        Check(kept && sameFirst && otherFirst && leftAlone,
              "far (QT3b, QT5a): plans taken under way leave the far order alone; after arrival the order is the near "
              "route's, kept by a route that begins with it and replaced when nothing of it is left (mutants: "
              "RefreshRoute "
              "unaware of the far order, the arrival not ending it)");
    }

    {
        QuestOrder const otherMap = OrderAt(2, 2, Word::Field, {{5, 0, 1}}, 1);
        BotGoals goals;
        TakePlan(goals, RouteOf({otherMap, a}), 1000);
        RouteNext const next = NextOrderOnMap(goals, anyOpen, none, 0, true);
        bool const passed = is(next, RouteStep::Order, a);
        // Pathing-2 PB16a: with no order on the bot's map the first open one is given, on its own map, and given again
        // after an interlude; the rest of the route follows it
        QuestOrder const thirdMap = OrderAt(4, 4, Word::Field, {{6, 0, 1}}, 2);
        QuestOrder const spent = OrderAt(3, 3, Word::Field, {}, 1);
        BotGoals away;
        TakePlan(away, RouteOf({spent, otherMap, thirdMap}), 1000);
        bool const given = is(NextOrderOnMap(away, anyOpen, none, 0, true), RouteStep::Order, otherMap) &&
                           !away.planUsed && away.route.running && SameOrder(*away.route.running, otherMap);
        OrderNotStarted(away);
        bool const again = is(NextOrderOnMap(away, anyOpen, none, 0, true), RouteStep::Order, otherMap);
        EndRouteOrder(away, otherMap, QuestOrderEnd::Done, FailedWhen(LOG0, NOW));
        bool const follows = is(NextOrderOnMap(away, anyOpen, none, 1, true), RouteStep::Order, thirdMap);
        EndRouteOrder(away, thirdMap, QuestOrderEnd::Done, FailedWhen(LOG0, NOW));
        bool const ends = NextOrderOnMap(away, anyOpen, none, 2, true).step == RouteStep::Done && away.planUsed;
        // A running order on another map gives way to a later one here (mixed)
        BotGoals mixed;
        TakePlan(mixed, RouteOf({otherMap, thirdMap, a}), 1000);
        SetRunning(mixed, otherMap);
        mixed.route.next = 1;
        bool const here = is(NextOrderOnMap(mixed, anyOpen, none, 0, true), RouteStep::Order, a);
        // In an instance none is given: the bot does not leave its map by itself
        BotGoals held;
        TakePlan(held, RouteOf({otherMap}), 1000);
        bool const kept = NextOrderOnMap(held, anyOpen, none, 0, false).step == RouteStep::Done && held.planUsed;
        Check(
            passed && here,
            "route: an order of another map is passed over while a later one lies on the bot's map (mutant: the first "
            "open one always)");
        Check(given && again && follows && ends,
              "route (PB16a): a route wholly on other maps gives its first open order, again after a refusal, then the "
              "rest, and ends (mutants: Done with none on the map, the plan marked used, the order lost)");
        Check(kept, "route (PB16a): in an instance no order of another map is given");
    }

    {
        Active near = GoalOf(Goals::GoalKind::Quest, 0, Source::Planner);
        near.targetType = Goals::TargetType::Route;
        Active farGoal = GoalOf(Goals::GoalKind::Quest, f.node, Source::Planner);
        farGoal.targetType = Goals::TargetType::Route;
        farGoal.reason = Goals::ROUTE_FAR_REASON;
        std::uint64_t const nearKey = GoalKey(near, Executor::Route);
        std::uint64_t const farKey = GoalKey(farGoal, Executor::Route);
        Goals::Ranked ranked;
        ranked.ok = true;
        Goals::Option farOption;
        farOption.kind = Goals::GoalKind::Quest;
        farOption.targetType = Goals::TargetType::Route;
        farOption.target = f.node;
        farOption.valuePerMinute = 12.0f;
        farOption.minutes = 60.0f;
        Goals::Option nearOption = farOption;
        nearOption.target = 0;
        nearOption.valuePerMinute = 10.0f;
        nearOption.minutes = 20.0f;
        ranked.options = {farOption, nearOption};
        Check(nearKey != farKey && IsRouteKey(nearKey) && IsRouteKey(farKey) && IsFarRoute(farGoal) &&
                  !IsFarRoute(near) && ExecutorFor(farGoal, Reach{}) == Executor::Route &&
                  RouteOptionOf(ranked, 0) == 1 && RouteOptionOf(ranked, f.node) == 0 &&
                  RouteOptionOf(ranked, g.node) == ranked.options.size(),
              "far (QT3b): near and far route goals run the route's executor under keys of their own, and the goal "
              "row names the option the slot holds (mutant: the first route option)");

        // Design 7: a plan whose best is the far goal under way keeps it; another node of equal worth (the zone's
        // best node changed) does not restart the trip; a near route worth more than the margin takes over
        Goals::ReplanInput in;
        in.current = {Goals::GoalKind::Quest, f.node, 12.0f, false, true, Goals::TargetType::Route};
        in.delta.situation = true;  // a moment: the plan decides (questing-4 QU35, no clock)
        in.fresh = &ranked;
        bool const stays = Goals::ReplanDecision(in).verdict != Goals::ReplanVerdict::Switch;
        Goals::Ranked moved = ranked;
        moved.options[0].target = g.node;
        in.fresh = &moved;
        bool const noRestart = Goals::ReplanDecision(in).verdict != Goals::ReplanVerdict::Switch;
        Goals::Ranked better = ranked;
        better.options[1].valuePerMinute = 30.0f;
        std::swap(better.options[0], better.options[1]);
        in.fresh = &better;
        Goals::Replan const over = Goals::ReplanDecision(in);
        bool const nearWins = over.verdict == Goals::ReplanVerdict::Switch && over.chosen && over.chosen->target == 0;
        Check(stays && noRestart && nearWins,
              "far (QT3b, design 7): the far goal under way stays at every plan whose far option is it or another "
              "node of equal worth, and a near route above the margin replaces it (mutant: IsCurrent without the "
              "target)");
    }
}

// Planner-2 PT4 (PT.1): a far goal's hand-in stops before its trip (NextFar): each a stop, the running order while the
// far order stays, in order, then the trip, then the arrival's order; the far goal (its slot, its order, its stops)
// survives a stop's end, a failed stop, a newer plan, a remembered stop and a stop whose start was refused; a stop the
// bot was taken from is given again at most FAR_TRIPS times, so the stops end; the trip's count is the trip's alone
// Groups and guilds WS18h (WS.66): a questing member's order at its group's far stop. NextOrderOnMap gives it on any
// map; NextFar trips while not there, at most FAR_TRIPS when an interlude takes it, fails a trip that ended short
// by itself, and gives the order on arrival with the arrival's row once; a new far stop counts anew
void MemberFarStop()
{
    using Word = QuestOrderWord;
    NodeMemory const none;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    QuestOrder far = OrderAt(3, 3, Word::Field, {{7, 0, 2}}, 1);
    far.stop = QuestStopKind::Far;
    QuestOrder other = OrderAt(9, 9, Word::Field, {{8, 0, 2}}, 0);
    other.stop = QuestStopKind::Far;
    {
        BotGoals goals;
        TakePlan(goals, RouteOf({far}), 1000);
        RouteNext const next = NextOrderOnMap(goals, anyOpen, none, 0, true);
        Check(next.step == RouteStep::Order && next.order && next.order->node == far.node,
              "far stop: the group's far stop on another map is given, not passed over (mutant: the map filter)");
    }
    {
        // WS20f2 (WS.84): an off-map member's share is the trip to its group's stop, a far order that expects no need
        QuestOrder trip = OrderAt(3, 3, Word::Field, {}, 1);
        trip.stop = QuestStopKind::Far;
        QuestOrder spent = OrderAt(5, 5, Word::Field, {}, 0);  // a near order with no need is still passed over
        BotGoals goals;
        TakePlan(goals, RouteOf({spent, trip}), 1000);
        RouteNext const next = NextOrderOnMap(goals, anyOpen, none, 0, true);
        Check(next.step == RouteStep::Order && next.order && next.order->node == trip.node,
              "far stop: an off-map member's trip with no need is its order (mutant: passed over as done)");
    }
    {
        BotGoals goals;
        goals.run.running = true;
        RouteNext const first = StepToStop(goals, far, false);
        RouteNext const shortEnd = StepToStop(goals, far, false);  // the trip ended by itself short of the place
        RouteNext const fresh = StepToStop(goals, far, false);     // the counts were dropped with the failure
        Check(first.step == RouteStep::Trip && first.trips == 1 && shortEnd.step == RouteStep::Failed &&
                  shortEnd.trips == 1 && fresh.step == RouteStep::Trip && fresh.trips == 1,
              "far stop: a trip that ends short by itself fails the order (mutant: given again)");
    }
    {
        BotGoals goals;
        goals.run.running = true;
        std::size_t trips = 0;
        RouteNext next = StepToStop(goals, far, false);
        while (next.step == RouteStep::Trip && trips < 10)
        {
            ++trips;
            goals.run.outside = true;  // an interlude took the member from each trip
            next = StepToStop(goals, far, false);
        }
        Check(trips == FAR_TRIPS && next.step == RouteStep::Failed,
              "far stop: trips taken over by interludes are given again, at most FAR_TRIPS (mutant: no bound)");
    }
    {
        BotGoals goals;
        goals.run.running = true;
        StepToStop(goals, far, false);
        FarTripNotStarted(goals);  // dead or in flight: not counted
        RouteNext const counted = StepToStop(goals, far, false);
        RouteNext const arrived = StepToStop(goals, far, true);
        RouteNext const again = StepToStop(goals, far, true);  // given again after an interlude, there
        RouteNext const newStop = StepToStop(goals, other, false);
        Check(counted.step == RouteStep::Trip && counted.trips == 1 && arrived.step == RouteStep::Order &&
                  arrived.arrivedNow && arrived.trips == 1 && again.step == RouteStep::Order && !again.arrivedNow &&
                  newStop.step == RouteStep::Trip && newStop.trips == 1,
              "far stop: a trip not started is not counted; there, the order with one arrival row; a new far stop "
              "counts anew");
    }
}

// Planner-7 PX2c: an arrival by the trip's own end counts for the group's far stop, with the small faults beside it
void FarStopArrival()
{
    using Word = QuestOrderWord;
    QuestOrder far = OrderAt(3, 3, Word::Field, {{7, 0, 2}}, 1);
    far.stop = QuestStopKind::Far;
    auto const endsArrived = [](BotGoals& goals) { NoteStatusEnd(goals, StatusEnd::Outcome::Arrived, true); };
    for (bool const dangerBefore : {false, true})
    {
        BotGoals goals;
        goals.run.running = true;
        if (dangerBefore)
            NoteStatusEnd(goals, StatusEnd::Outcome::Danger, true);
        StepToStop(goals, far, false);
        endsArrived(goals);
        RouteNext const there = StepToStop(goals, far, false);  // over FAR_ARRIVED_YARDS from the node
        endsArrived(goals);                                     // a later near order's own end
        RouteNext const again = StepToStop(goals, far, false);
        Check(there.step == RouteStep::Order && there.arrivedNow && there.trips == 1 && again.step == RouteStep::Trip &&
                  again.trips == 1,
              dangerBefore
                  ? "far stop (h-1): the same after an earlier danger end (mutant: the trip keeps the judged end)"
                  : "far stop (h-1, f-3): a trip that itself ended arrived is there, and a near order's end "
                    "later is no arrival (mutants: read by the yards alone, the trips not cleared)");
    }
    {
        BotGoals goals;
        goals.run.running = true;
        StepToStop(goals, far, false);
        NoteStatusEnd(goals, StatusEnd::Outcome::Stuck, true);
        Check(StepToStop(goals, far, false).step == RouteStep::Failed,
              "far stop (h-1): a trip that got stuck still fails the order");
    }
    {
        BotGoals goals;
        goals.run.running = true;
        StepToStop(goals, far, false);
        StepToStop(goals, far, true);
        RouteNext const back = StepToStop(goals, far, false);
        Check(back.step == RouteStep::Trip && back.trips == 1,
              "far stop (f-3): the same stop later in the goal begins with a trip (mutant: failed before any trip)");
    }
}

// Planner-7 PX2c: a running trip to the group's far stop when a newer share comes. A stop elsewhere ends it; the same
// stop, or one in the zone of the trip's, does not; while something carries the bot it waits, and the mark is read
// again ashore. The same for a trip that no order holds
void GroupTripEnds()
{
    using Word = QuestOrderWord;
    constexpr std::uint32_t ZONE_FAR = 11;
    constexpr std::uint32_t ZONE_NEAR = 1;
    NodeMemory const none;
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    QuestOrder trip = OrderAt(3, 3, Word::Field, {{7, 0, 2}}, 1);
    trip.stop = QuestStopKind::Far;
    QuestOrder const atStop = OrderAt(3, 3, Word::HandIn, {{8, ORDER_HAND_IN, 1}}, 1);  // the trip's node, other work
    QuestOrder const mate = OrderAt(5, 3, Word::Field, {{8, 0, 2}}, 1);                 // its zone, another node
    QuestOrder const elsewhere = OrderAt(0, 0, Word::Field, {{7, 1, 2}}, 0);
    QuestOrder farElsewhere = OrderAt(9, 9, Word::Field, {}, 2);  // on another map: a far order that expects nothing
    farElsewhere.stop = QuestStopKind::Far;
    QuestOrder const unzoned = OrderAt(8, 8, Word::Field, {{7, 1, 2}}, 0);
    QuestOrder service = OrderAt(1, 1, Word::Way, {}, 0);
    service.stop = QuestStopKind::Service;
    auto const zoneOf = [&](std::uint32_t node) -> std::uint32_t
    {
        return node == trip.node || node == mate.node ? ZONE_FAR : node == elsewhere.node ? ZONE_NEAR : 0;
    };
    auto const planOf = [](std::vector<QuestOrder> orders)
    {
        auto plan = std::make_shared<Goals::GoalPlan>(*RouteOf(std::move(orders)));
        plan->ranked.ok = true;
        Goals::Option route;
        route.kind = Goals::GoalKind::Quest;
        route.targetType = Goals::TargetType::Route;
        plan->ranked.options = {route};
        return plan;
    };
    // `held`: the bot's goals hold the trip's order; else no order does
    auto const onTrip = [&](bool held)
    {
        BotGoals goals;
        if (!held)
            return goals;
        TakePlan(goals, planOf({trip}), 1000);
        goals.run.running = true;
        NextOrderOnMap(goals, anyOpen, none, 0, true);
        StepToStop(goals, trip, false);
        return goals;
    };
    OrderAtPlan share;
    share.share = true;
    share.mapId = 0;
    share.leaves = true;
    share.trip = trip.node;
    share.stopNumber = 2;  // the trip's order has the number 0
    share.zone = zoneOf;

    struct Row
    {
        char const* name;
        std::vector<QuestOrder> fresh;
        bool ends;
    };
    std::vector<Row> const rows = {{"same", {trip}, false},
                                   {"same node", {atStop}, false},
                                   {"service, same", {service, trip}, false},
                                   {"zone", {mate}, false},
                                   {"service, zone", {service, mate}, false},
                                   {"elsewhere", {elsewhere, mate}, true},
                                   {"service, elsewhere", {service, elsewhere}, true},
                                   {"far elsewhere", {farElsewhere}, true},
                                   {"no zone known", {unzoned}, true}};
    struct Rule
    {
        bool zones;    // the zones are read
        bool carries;  // what carries the bot is read
        bool ends;     // the mark is read at all (the rule before: a trip runs to its end)
        bool nodes;    // the trip's node is named (without it every trip is kept or none)
    };
    auto const wrongCells = [&](Rule const& rule)
    {
        std::string wrong;
        for (bool const held : {true, false})
            for (Row const& row : rows)
                for (bool const carried : {false, true})
                {
                    BotGoals goals = onTrip(held);
                    OrderAtPlan at = share;
                    if (!rule.zones)
                        at.zone = {};
                    if (!rule.nodes)
                        at.trip = 0;
                    TakePlan(goals, planOf(row.fresh), 2000, at);
                    bool const ends = rule.ends && EndsLeftTrip(goals, trip.node, carried && rule.carries);
                    // What waited aboard ends ashore, without another plan
                    bool const ashore = rule.ends && EndsLeftTrip(goals, trip.node, false);
                    if (ends != (row.ends && !carried) || ashore != row.ends)
                        wrong += std::string(row.name) + (held ? "" : " dropped") + (carried ? " aboard" : "") + "; ";
                }
        return wrong;
    };
    std::string const wrong = wrongCells({true, true, true, true});
    Check(wrong.empty(),
          "PX2c: a stop elsewhere ends the group's trip, the same stop or one in its zone does not, and "
          "aboard it waits for the landing");
    if (!wrong.empty())
        std::printf("  trip wrong: %s\n", wrong.c_str());
    Check(!wrongCells({false, true, true, true}).empty(), "PX2c mutant: the zones are not read");
    Check(!wrongCells({true, false, true, true}).empty(), "PX2c mutant: aboard is ignored");
    Check(!wrongCells({true, true, false, true}).empty(), "PX2c mutant: a left trip runs to its end");
    Check(!wrongCells({true, true, true, false}).empty(), "PX2c mutant: the trip is not named to the plan");

    // The zone counts only under way: work at the far stop is replaced by a stop in the same zone, as before
    BotGoals atPlace = onTrip(true);
    OrderAtPlan working = share;
    working.trip = 0;
    TakePlan(atPlace, planOf({mate}), 2000, working);
    Check(
        OrderReplaced(atPlace) && !EndsLeftTrip(atPlace, 0, false),
        "PX2c: a far stop's order at its place is replaced by a stop in the same zone (mutant: the zone read always)");

    // Kept for the zone: held, not to a target's end, and the share's order follows the arrival
    BotGoals zoneKept = onTrip(true);
    TakePlan(zoneKept, planOf({mate}), 2000, share);
    Check(HeldBehind(zoneKept) && !ToTargetEnd(zoneKept) && !TargetEnded(zoneKept) && !OrderReplaced(zoneKept),
          "PX2c: a trip kept for its zone is held, and the next tick does not end it (mutant: toTargetEnd set)");

    // A later plan names the old stop again before the landing: the mark goes. A death leaves a trip that is kept
    BotGoals back = onTrip(true);
    TakePlan(back, planOf({elsewhere}), 2000, share);
    bool const marked = EndsLeftTrip(back, trip.node, false);
    TakePlan(back, planOf({trip}), 3000, share);
    BotGoals died = onTrip(true);
    OrderAtPlan death = share;
    death.died = true;
    TakePlan(died, planOf({mate}), 2000, death);
    Check(marked && !EndsLeftTrip(back, trip.node, false) && !OrderReplaced(back) &&
              !EndsLeftTrip(died, trip.node, false),
          "PX2c: a plan that names the old stop again clears the mark, and a death alone ends no kept trip");

    // PX11 (PX.6): a death keeps the order of a trip that is kept (the same stop, or one in its zone) and breaks every
    // other running order. A node seen empty and a stall break a kept trip too, as before
    BotGoals diedSame = onTrip(true);
    TakePlan(diedSame, planOf({atStop}), 2000, death);
    Check(!OrderReplaced(died) && HeldBehind(died) && !ToTargetEnd(died) && !OrderReplaced(diedSame) &&
              HeldBehind(diedSame),
          "PX11: a death on a group's far trip keeps the trip's order (mutant: every breaking moment replaces it)");
    BotGoals diedElsewhere = onTrip(true);
    TakePlan(diedElsewhere, planOf({elsewhere}), 2000, death);
    Check(OrderReplaced(diedElsewhere) && EndsLeftTrip(diedElsewhere, trip.node, false),
          "PX11: a death on a far trip whose group goes elsewhere ends it");
    auto const onNear = [&](OrderAtPlan const& at)
    {
        BotGoals goals;
        TakePlan(goals, planOf({elsewhere, mate}), 1000);
        goals.run.running = true;
        NextOrderOnMap(goals, anyOpen, none, 0, true);
        TakePlan(goals, planOf({mate, elsewhere}), 2000, at);
        return goals;
    };
    OrderAtPlan nearDeath;
    nearDeath.died = true;
    BotGoals const nearDied = onNear(nearDeath);
    BotGoals const nearAlive = onNear({});
    Check(OrderReplaced(nearDied) && !HeldBehind(nearDied) && !OrderReplaced(nearAlive) && HeldBehind(nearAlive),
          "PX11: a death on a near order lets another first stop replace it, without one the order is held (mutant: a "
          "death breaks nothing)");
    bool others = true;
    for (bool const emptied : {true, false})
    {
        OrderAtPlan moment = share;
        moment.emptied = emptied;
        moment.stalled = !emptied;
        BotGoals broken = onTrip(true);
        TakePlan(broken, planOf({mate}), 2000, moment);
        others = others && OrderReplaced(broken);
    }
    Check(others, "PX11: a node seen empty and a stall still break a kept trip");

    // The end: no failure, no memory, no plan asked; the new route's first order follows, and the old stop later in
    // the goal begins with a first trip
    BotGoals ended = onTrip(true);
    ended.slot.Set(Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0));
    TakePlan(ended, planOf({elsewhere, trip}), 2000, share);
    bool const remembered = EndRouteOrder(ended, trip, QuestOrderEnd::Replaced, FailedWhen(11, 2000), false);
    bool const asks = AsksAtStatusEnd(ended, StatusEnd::Outcome::Interrupted);
    NoteStatusEnd(ended, StatusEnd::Outcome::Interrupted, true);
    RouteNext const next = NextOrderOnMap(ended, anyOpen, none, 0, true);
    bool const follows = next.order && next.order->node == elsewhere.node;
    ContinueRun(ended);
    RouteNext const later = StepToStop(ended, trip, false);
    Check(!remembered && !ended.stallRow && !asks && follows && later.step == RouteStep::Trip && later.trips == 1,
          "PX2c: a left trip's end remembers nothing and asks no plan, the new first order follows, and the old stop "
          "later is a first trip (mutant: the trips not forgotten, so it fails at once)");
    // The same where an interlude took the bot from the trip before the plan came
    BotGoals taken = onTrip(true);
    OrderAtPlan errand = share;
    errand.trip = 0;
    TakePlan(taken, planOf({elsewhere, trip}), 2000, errand);
    NextOrderOnMap(taken, anyOpen, none, 0, true);
    ContinueRun(taken);
    Check(StepToStop(taken, trip, false).step == RouteStep::Trip,
          "PX2c: an order replaced while an interlude ran forgets its trips too");

    // Between two shares (a new roster) a member's plan is its own route: the trip goes on, and the next share decides
    BotGoals between = onTrip(true);
    OrderAtPlan unshared = share;
    unshared.share = false;
    unshared.trip = 0;
    TakePlan(between, planOf({OrderAt(0, 0, Word::Field, {{9, 0, 2}}, 0)}), 2000, unshared);
    bool const goesOn = !EndsLeftTrip(between, trip.node, false);
    TakePlan(between, planOf({trip}), 3000, share);
    bool const kept = !EndsLeftTrip(between, trip.node, false) && !OrderReplaced(between);
    OrderAtPlan nextStop = share;
    nextStop.stopNumber = 3;
    TakePlan(between, planOf({elsewhere}), 4000, nextStop);
    Check(goesOn && kept && EndsLeftTrip(between, trip.node, false),
          "PX2c: a member's plan without a share ends no trip, the next share decides (mutant: the trip named to it)");

    // A trip no order holds ends only for a plan with a route to start
    BotGoals idle = onTrip(false);
    auto bare = std::make_shared<Goals::GoalPlan>(*planOf({elsewhere}));
    bare->ranked.options.clear();
    TakePlan(idle, bare, 2000, share);
    BotGoals lone = onTrip(false);
    OrderAtPlan alone = share;
    alone.share = false;
    TakePlan(lone, planOf({elsewhere}), 2000, alone);
    Check(!EndsLeftTrip(idle, trip.node, false) && !EndsLeftTrip(lone, trip.node, false),
          "PX2c: a trip no order holds goes on for a plan with nothing to start and for a lone bot's plan");
}

void FarStops()
{
    constexpr std::uint64_t LOG0 = 11;
    constexpr std::uint32_t NOW = 5000;
    using Word = QuestOrderWord;
    NodeMemory const none;
    QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    QuestOrder const s1 = OrderAt(2, 0, Word::HandIn, {{4, ORDER_HAND_IN, 1}});
    QuestOrder const s2 = OrderAt(6, 1, Word::HandIn, {{5, ORDER_HAND_IN, 1}});
    QuestOrder const f = OrderAt(3, 3, Word::Field, {{7, 0, 2}}, 1);  // the far stop, another map
    auto const farPlan = [&](std::vector<QuestOrder> stops)
    {
        auto plan = std::make_shared<Goals::GoalPlan>();
        plan->route.orders = {a};
        plan->route.farRoutes.resize(1);
        plan->route.farRoutes[0].orders = {f};
        plan->route.farRoutes[0].handInStops = std::move(stops);
        return std::shared_ptr<Goals::GoalPlan const>(std::move(plan));
    };
    bool there = false;
    auto const arrived = [&there](QuestOrder const&) { return there; };
    auto const step = [&](BotGoals& goals, NodeMemory const& memory)
    { return StepAlone(goals, f.node, memory, arrived, FailedWhen(LOG0, NOW)); };
    auto const is = [](RouteNext const& next, RouteStep kind, QuestOrder const& order)
    { return next.step == kind && next.order && SameOrder(*next.order, order); };
    Active farGoal = GoalOf(Goals::GoalKind::Quest, f.node, Source::Planner);
    farGoal.targetType = Goals::TargetType::Route;
    farGoal.reason = Goals::ROUTE_FAR_REASON;
    auto const start = [&](std::vector<QuestOrder> stops)
    {
        BotGoals goals;
        TakePlan(goals, farPlan(std::move(stops)), 1000);
        goals.slot.Set(farGoal);
        goals.run.key = GoalKey(farGoal, Executor::Route);
        goals.run.running = true;
        there = false;
        return goals;
    };
    auto const farHeld = [&f](BotGoals const& goals)
    {
        return goals.route.trip.alone && SameOrder(*goals.route.trip.order, f) && goals.slot.Query().target == f.node &&
               IsFarRoute(goals.slot.Query());
    };
    {
        BotGoals goals = start({s1, s2});
        bool const first = is(step(goals, none), RouteStep::Stop, s1) && goals.route.running &&
                           SameOrder(*goals.route.running, s1) && farHeld(goals) && goals.route.trip.trips == 0;
        bool const ends = EndRouteOrder(goals, s1, QuestOrderEnd::Done, FailedWhen(LOG0, NOW)) || !goals.route.running;
        TakePlan(goals, farPlan({}), 2000);  // the plan the stop's end asked for, without stops: the queue stays
        bool const kept = farHeld(goals) && goals.route.trip.handIns.size() == 2 && goals.route.trip.nextHandIn == 1;
        bool const second = is(step(goals, none), RouteStep::Stop, s2) && farHeld(goals);
        FailRouteOrder(goals, s2, StatusEnd::Outcome::Abandoned, "no_walk", FailedWhen(LOG0, NOW));
        bool const trip = is(step(goals, none), RouteStep::Trip, f) && goals.route.trip.trips == 1 &&
                          !goals.route.running && farHeld(goals);
        there = true;
        bool const order = is(step(goals, none), RouteStep::Order, f) && goals.route.state.AwaitsPlan();
        Check(first && ends && kept && second && trip && order,
              "far stops (PT4): the far goal gives its hand-in stops in order as its running order, then the trip "
              "(counted alone), then the arrival's order; it survives a stop's end, a failed stop and a newer plan "
              "without stops (mutant: a failed stop blocks the trip)");
    }
    {
        BotGoals goals = start({s1, s2});
        std::size_t given = 0;
        RouteNext next = step(goals, none);
        for (std::size_t round = 0; round < 3 * FAR_TRIPS && is(next, RouteStep::Stop, s1); ++round)
        {
            ++given;  // the bot taken from it (an interlude): its executor ended nothing
            next = step(goals, none);
        }
        bool const again = given == FAR_TRIPS && is(next, RouteStep::Stop, s2) && farHeld(goals);
        DropOrder(goals);  // s2's start refused (StartFar): passed over
        bool const refused = is(step(goals, none), RouteStep::Trip, f) && goals.route.trip.trips == 1;
        Check(again && refused,
              "far stops (PT4): a stop the bot was taken from is given again, at most FAR_TRIPS times, then the next; "
              "one whose start was refused is passed over for the trip: the stops end (mutant: given again forever)");
    }
    {
        BotGoals goals = start({s1, s2});
        NodeMemory shut;
        shut.shut = {s1.node};
        bool const skipped = is(step(goals, shut), RouteStep::Stop, s2);
        BotGoals plain = start({});
        bool const straight = is(step(plain, none), RouteStep::Trip, f) && !plain.route.running;
        Check(skipped && straight,
              "far stops (PT4): a remembered stop is passed over; without stops the far goal's trip comes first, as "
              "before");
    }
    {
        BotGoals goals = start({s1, s2});
        step(goals, none);
        EndRouteOrder(goals, s1, QuestOrderEnd::Replaced, FailedWhen(LOG0, NOW), false);
        bool const held = farHeld(goals) && !goals.route.running;
        Check(held && is(step(goals, none), RouteStep::Stop, s2),
              "far stops (CN25e): a hand-in that ends as replaced leaves the bot's own trip, and the next hand-in "
              "follows (mutant: ForgetFarStop drops a lone trip)");
    }
}

// Groups-3 GC22 (GC.14): under way on its own far trip (OnFarTrip), read after each step of NextFar as StartFar drives
// it: true from the first step until the arrival, the failure or another goal, false otherwise
void FarTripHolds()
{
    constexpr std::uint64_t LOG0 = 11;
    constexpr std::uint32_t NOW = 5000;
    using Word = QuestOrderWord;
    NodeMemory const none;
    QuestOrder const a = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    QuestOrder const s1 = OrderAt(2, 0, Word::HandIn, {{4, ORDER_HAND_IN, 1}});
    QuestOrder const f = OrderAt(3, 3, Word::Field, {{7, 0, 2}}, 1);
    auto const farPlan = [&](std::vector<QuestOrder> stops)
    {
        auto plan = std::make_shared<Goals::GoalPlan>();
        plan->route.orders = {a};
        plan->route.farRoutes.resize(1);
        plan->route.farRoutes[0].orders = {f};
        plan->route.farRoutes[0].handInStops = std::move(stops);
        return std::shared_ptr<Goals::GoalPlan const>(std::move(plan));
    };
    bool there = false;
    auto const arrived = [&there](QuestOrder const&) { return there; };
    auto const step = [&](BotGoals& goals)
    { return StepAlone(goals, f.node, none, arrived, FailedWhen(LOG0, NOW)).step; };
    Active farGoal = GoalOf(Goals::GoalKind::Quest, f.node, Source::Planner);
    farGoal.targetType = Goals::TargetType::Route;
    farGoal.reason = Goals::ROUTE_FAR_REASON;
    Active nearGoal = farGoal;
    nearGoal.target = 0;
    nearGoal.reason = Goals::ROUTE_REASON;
    auto const chosen = [&](std::vector<QuestOrder> stops)
    {
        BotGoals goals;
        TakePlan(goals, farPlan(std::move(stops)), 1000);
        goals.slot.Set(farGoal);
        goals.run.key = GoalKey(farGoal, Executor::Route);
        goals.run.running = true;
        there = false;
        return goals;
    };
    {
        BotGoals goals = chosen({s1});
        bool const before = !OnFarTrip(goals);  // chosen, its order not taken yet
        bool const stop = step(goals) == RouteStep::Stop && OnFarTrip(goals);
        EndRouteOrder(goals, s1, QuestOrderEnd::Done, FailedWhen(LOG0, NOW));
        bool const between = OnFarTrip(goals);
        bool const trip = step(goals) == RouteStep::Trip && OnFarTrip(goals);
        Check(before && stop && between && trip,
              "far trip (GC22): held from the first step: a hand-in stop, its end, the trip (mutant: `running` alone, "
              "false on the whole trip)");
        goals.slot.Set(GoalOf(Goals::GoalKind::Errand, 5, Source::Planner));
        goals.run.outside = true;
        bool const interlude = OnFarTrip(goals);
        bool const resumed = goals.slot.End(NOW) && OnFarTrip(goals);
        bool const again = step(goals) == RouteStep::Trip && OnFarTrip(goals);
        Check(interlude && resumed && again,
              "far trip (GC22): held through an interlude and on the trip given again (mutant: the slot's current goal "
              "alone)");
        FarTripNotStarted(goals);
        Check(OnFarTrip(goals), "far trip (GC22): a trip whose start was refused is still the bot's own trip");
        there = true;
        bool const order = step(goals) == RouteStep::Order && goals.route.running && !OnFarTrip(goals);
        Check(order, "far trip (GC22): free on arrival, its order running");
    }
    {
        BotGoals goals = chosen({});
        bool const trip = step(goals) == RouteStep::Trip && OnFarTrip(goals);
        goals.run.outside = false;  // it ended by itself short of the place
        Check(trip && step(goals) == RouteStep::Done && !OnFarTrip(goals), "far trip (GC22): free after a failed trip");
    }
    {
        BotGoals goals = chosen({});
        step(goals);
        bool const held = OnFarTrip(goals);
        StartFacts facts;
        facts.key = GoalKey(nearGoal, Executor::Route);
        bool const refused =
            StartActive(goals, nearGoal.kind, Executor::Route, facts, [] { return false; }) == StartResult::Refused &&
            OnFarTrip(goals);
        bool const started =
            StartActive(goals, nearGoal.kind, Executor::Route, facts,
                        [&goals]
                        {
                            return NextOrder(goals, [](QuestOrderNeed const&) { return true; }, {}).step ==
                                   RouteStep::Order;
                        }) == StartResult::Started;
        goals.slot.Set(nearGoal);
        Check(held && refused && started && goals.route.running && !OnFarTrip(goals),
              "far trip (GC22): another goal's refused start keeps the trip, its start ends it (its order runs)");
        BotGoals dropped = chosen({});
        step(dropped);
        dropped.slot.Cancel(Source::Planner);
        Check(!OnFarTrip(dropped), "far trip (GC22): free once the far goal is cancelled");
    }
}

// Questing-4 QU35: with no clock that ranks a goal again, every kind ends by itself (its own end ends the goal, and the
// idle step's full choice follows), and the stall net watches the kinds without a hard end of their own while the
// status that carries them out runs. One row a kind, its end driven where its rule is pure here; the trips', the
// errand's, fishing's and the join's deadlines live in their executors and are named
void KindEnds()
{
    using Goals::GoalKind;
    using namespace StatusEnd;
    constexpr std::uint32_t MINUTE_MS = 60000;
    constexpr std::uint32_t AT = 1 + 10 * MINUTE_MS;
    constexpr std::uint32_t OVER = 1 + 20 * MINUTE_MS;  // ORDER_OVERRUN_FACTOR times the minutes
    auto const endsBy = [](GoalKind kind, std::uint32_t status, std::uint32_t nowMs, char const* word)
    {
        Active goal;
        goal.kind = kind;
        goal.minutes = 10.0f;
        goal.startedMs = 1;
        PlannedFacts facts;
        facts.status = status;
        facts.nowMs = nowMs;
        facts.owns = true;
        PlannedAnswer const answer = PlannedEnd(goal, facts);
        return answer.planned && answer.ends && answer.word && std::string(answer.word) == word;
    };
    struct Row
    {
        GoalKind kind;
        std::uint32_t status;  // the status that carries it out
        bool watched;          // the stall net watches it there
        bool ends;             // its own end, driven where pure
    };
    std::array<Row, static_cast<std::size_t>(GoalKind::Count)> const rows = {{
        {GoalKind::None, STATUS_IDLE, false, true},      // no goal: the idle step's full choice
        {GoalKind::Quest, STATUS_DO_QUEST, true, true},  // the route's last stop; an order done is a checkpoint
        {GoalKind::Grind, STATUS_WANDER_RANDOM, true,
         endsBy(GoalKind::Grind, STATUS_WANDER_RANDOM, AT, "order_time") &&
             endsBy(GoalKind::Grind, STATUS_GO_GRIND, OVER, "order_overrun")},
        {GoalKind::MoveZone, STATUS_TRAVEL, false, true},  // the trip's end
        {GoalKind::Money, STATUS_DO_GATHER, true,
         endsBy(GoalKind::Money, STATUS_WANDER_RANDOM, AT, "order_time") &&
             endsBy(GoalKind::Money, STATUS_DO_GATHER, OVER, "order_overrun")},
        {GoalKind::Errand, STATUS_ERRANDS, false, WorldTravel::ERRAND_DEADLINE_MS > 0},  // the errand's deadline
        {GoalKind::BuyBag, STATUS_ERRANDS, false, WorldTravel::ERRAND_DEADLINE_MS > 0},
        {GoalKind::SickWait, STATUS_REST, false, !endsBy(GoalKind::SickWait, STATUS_REST, OVER, "order_overrun")},
        {GoalKind::Gather, STATUS_DO_GATHER, true, endsBy(GoalKind::Gather, STATUS_DO_GATHER, OVER, "order_overrun")},
        {GoalKind::Hearth, STATUS_TRAVEL, false, true},           // the bind trip's end
        {GoalKind::TravelElsewhere, STATUS_TRAVEL, false, true},  // the trip's end
        {GoalKind::Fish, STATUS_DO_FISH, false, true},            // the fishing trip's deadline
        {GoalKind::Join, STATUS_DO_JOIN, false, true},            // the join's deadline
        {GoalKind::EliteQuest, STATUS_DO_JOIN, false, true},      // the asker's wait: the join's deadline (WS3b)
        {GoalKind::Dungeon, STATUS_DO_JOIN, false, true},         // the asker's join deadline (WD5e-ii)
        {GoalKind::Objective, STATUS_OUTDOOR_PVP, false, true},   // the visit's stay (Objectives::Judge)
        {GoalKind::GuildMeet, STATUS_DO_JOIN, false, true},       // the end of the wait (guilds WGU3b)
    }};
    std::string wrong;
    for (std::size_t index = 0; index < rows.size(); ++index)
    {
        Row const& row = rows[index];
        Goals::Option next;
        next.kind = GoalKind::Grind;
        next.target = 1;
        next.minutes = 10.0f;
        next.valuePerMinute = 1.0f;
        Goals::Ranked fresh;
        fresh.ok = true;
        fresh.options = {next};
        Goals::ReplanInput in;
        in.current.kind = row.kind;
        in.current.ended = true;
        in.fresh = &fresh;
        bool const ended = Goals::ReplanDecision(in).reason == "goal_ended";
        bool const watched = StallWatched(row.kind, row.status) == row.watched &&
                             !StallWatched(row.kind, STATUS_TRAVEL) && !StallWatched(row.kind, STATUS_ERRANDS) &&
                             !StallWatched(row.kind, STATUS_REST) && !StallWatched(row.kind, STATUS_IDLE);
        if (row.kind != static_cast<GoalKind>(index) || !row.ends || !ended || !watched)
            wrong += std::string(Goals::KindWord(static_cast<GoalKind>(index))) + " ";
    }
    Check(wrong.empty(),
          "kinds: every goal kind ends by itself and its end is a moment the plan decides at; the stall "
          "net watches quest, grind, money and gather while they run and nothing in a trip, an errand or "
          "a rest (mutant: a kind left to the clock)");
    if (!wrong.empty())
        std::printf("  kinds wrong: %s\n", wrong.c_str());
    // QU35a: the stall net holds a watched run where the bot does not work its goal
    bool const held =
        StallHeld(STATUS_DO_QUEST, true, false, false) && StallHeld(STATUS_DO_QUEST, false, true, false) &&
        StallHeld(STATUS_DO_QUEST, false, false, true) && StallHeld(STATUS_GO_GRIND, false, false, false) &&
        StallHeld(STATUS_DO_GATHER, true, false, false);
    bool const works = !StallHeld(STATUS_DO_QUEST, false, false, false) &&
                       !StallHeld(STATUS_WANDER_RANDOM, false, false, false) &&
                       !StallHeld(STATUS_DO_GATHER, false, false, false);
    Check(held && works,
          "kinds: the stall net holds a flight, a quest order's way and its respawn wait and a grind's walk, and "
          "counts the work at the place (mutant: a flight counts toward a stall)");
}

// Planner-7 PX2b (PX.2) over groups-guilds WS20a (WS.78, WS.72): what a fresh plan may do to the running status, over
// every status, aboard a transport or not, with the errand's stop or the order's target in hand or not. A plan that
// takes an offer does what the plan without it does: a trip, an errand's walk and an objective's visit go on. Only the
// seat (the way to the meeting place leads) breaks them, and it waits aboard and with the target in hand, whatever runs
void JoinEndsTrip()
{
    using namespace StatusEnd;
    auto const before = [](std::uint32_t status)  // PlannerService's Preemptible before WS20a
    {
        return status == STATUS_DO_QUEST || status == STATUS_GO_GRIND || status == STATUS_GO_CAMP ||
               status == STATUS_DO_GATHER || status == STATUS_REST || status == STATUS_WANDER_NPC ||
               status == STATUS_WANDER_RANDOM || status == STATUS_DO_FISH;
    };
    constexpr std::uint32_t ASKER = 42;
    Goals::Option join;
    join.kind = Goals::GoalKind::Join;
    join.target = ASKER;
    join.reason = Goals::OFFER_REASON;
    Goals::Option route;
    route.kind = Goals::GoalKind::Quest;
    route.targetType = Goals::TargetType::Route;
    Goals::OfferAnswer answer;
    answer.asker = ASKER;
    Goals::Ranked none;
    none.ok = true;
    none.options = {route};
    Goals::Ranked takes = none;
    takes.options = {join, route};
    takes.offerAnswers = {answer};
    Goals::Ranked seated = none;
    join.reason = Goals::GATHERING_REASON;
    join.forced = true;
    seated.options = {join, route};

    struct Rule
    {
        void (*settle)(Goals::Ranked&);
        bool (*leads)(Goals::Ranked const&);
        bool aboardCounts;
        bool handCounts;
    };
    auto const wrongCells = [&](Rule const& rule)
    {
        std::string wrong;
        for (std::uint32_t status = 0; status <= STATUS_COUNT; ++status)
            for (bool const aboard : {false, true})
                for (bool const inHand : {false, true})
                    for (Goals::Ranked const* const plan : {&none, &takes, &seated})
                    {
                        Goals::Ranked ranked = *plan;
                        rule.settle(ranked);
                        StatusYield const yield = YieldAtPlan(
                            {status, rule.leads(ranked), aboard && rule.aboardCounts, inHand && rule.handCounts});
                        bool const seat = plan == &seated;
                        bool const trip =
                            status == STATUS_TRAVEL || status == STATUS_ERRANDS || status == STATUS_OUTDOOR_PVP;
                        StatusYield expected = StatusYield::Keeps;
                        if (before(status))
                            expected = seat && (aboard || inHand) ? StatusYield::KeepsTarget : StatusYield::Breaks;
                        else if (trip && seat)
                            expected = aboard || inHand ? StatusYield::KeepsTarget : StatusYield::Breaks;
                        // What starts over a status that breaks is the plan's first option: never the offer's Join
                        bool const starts = !ranked.options.empty() && Goals::IsOfferJoin(ranked.options.front());
                        if (yield != expected || starts)
                            wrong += std::to_string(status) + (aboard ? "a" : "") + (inHand ? "t" : "") +
                                     (seat ? "s" : (plan == &takes ? "o" : "")) + ":" +
                                     std::to_string(static_cast<int>(yield)) + " ";
                    }
        return wrong;
    };
    Rule const rule{Goals::SettleOffers, Goals::GatheringLeads, true, true};
    std::string const wrong = wrongCells(rule);
    Check(
        wrong.empty(),
        "PX2b: a take leaves the running status as the plan without it does; only the seat breaks a trip, an errand's "
        "walk and an objective's visit, and it waits aboard or with the target in hand");
    if (!wrong.empty())
        std::printf("  yield wrong: %s\n", wrong.c_str());
    Rule takeBreaks = rule;
    takeBreaks.settle = [](Goals::Ranked&) {};
    takeBreaks.leads = [](Goals::Ranked const& ranked)
    { return !ranked.options.empty() && ranked.options.front().kind == Goals::GoalKind::Join; };
    Rule seatKeeps = rule;
    seatKeeps.leads = [](Goals::Ranked const&) { return false; };
    Rule aboardIgnored = rule;
    aboardIgnored.aboardCounts = false;
    Rule handIgnored = rule;
    handIgnored.handCounts = false;
    Check(!wrongCells(takeBreaks).empty(), "PX2b mutant: the take breaks");
    Check(!wrongCells(seatKeeps).empty(), "PX2b mutant: the seat does not break");
    Check(!wrongCells(aboardIgnored).empty(), "PX2b mutant: aboard is ignored");
    Check(!wrongCells(handIgnored).empty(), "PX2b mutant: the target in hand is ignored");
}

// Groups-2 GR15 (GR.9, plan 3.5): a company member's leave is its wish to leave in state going (GroupLeave wish),
// every other kind and state stays; an own need that just went yields the running status at the plan as a leading
// Join does
void CompanyWish()
{
    using namespace StatusEnd;
    using CompanyRules::WishClass;
    using CompanyRules::WishKind;
    using CompanyRules::WishState;
    int cells = 0;
    std::string wrong;
    for (int kind = 0; kind < static_cast<int>(WishKind::Count); ++kind)
        for (int state = 0; state <= static_cast<int>(WishState::Lapsed); ++state)
        {
            CompanyRules::Wish wish;
            wish.kind = static_cast<WishKind>(kind);
            wish.state = static_cast<WishState>(state);
            char const* const cause = CompanyLeaveCause(wish);
            bool const leaves =
                CompanyRules::ClassOf(wish.kind) == WishClass::Leaving && wish.state == WishState::Going;
            ++cells;
            if ((cause != nullptr) != leaves || (cause && std::string(cause) != WISH_LEAVE_CAUSE))
                wrong += std::to_string(kind) + "/" + std::to_string(state) + " ";
        }
    Check(cells == static_cast<int>(WishKind::Count) * 6 && wrong.empty() && std::string(WISH_LEAVE_CAUSE) == "wish",
          "GR15: leaving in state going is the leave (cause wish); every other kind and state stays");
    if (!wrong.empty())
        std::printf("  leave wrong: %s\n", wrong.c_str());
    int yields = 0;
    std::string differs;
    for (std::uint32_t status = 0; status <= STATUS_COUNT; ++status)
        for (bool const aboard : {false, true})
            for (bool const inHand : {false, true})
                for (bool const led : {false, true})
                {
                    StatusYield const going = YieldAtPlan({status, led, aboard, inHand, true});
                    StatusYield const asJoin = YieldAtPlan({status, true, aboard, inHand, false});
                    StatusYield const without = YieldAtPlan({status, led, aboard, inHand, false});
                    ++yields;
                    // A status any switch breaks yields as without the wish; only the seat waits there (PX2b)
                    bool const any = status < STATUS_COUNT && STATUS_BREAKS[status] == StatusBreak::Any;
                    if (going != (any ? without : asJoin))
                        differs += std::to_string(status) + (aboard ? "a" : "") + (inHand ? "t" : "") + " ";
                    if (status == STATUS_TRAVEL && !aboard && !inHand && !led &&
                        (going != StatusYield::Breaks || without != StatusYield::Keeps))
                        differs += "travel ";
                }
    Check(yields == 8 * (STATUS_COUNT + 1) && differs.empty(),
          "GR15: an own need that went yields a trip as the way to its party does (the way to the person breaks, "
          "aboard or with the target in hand it keeps the target)");
    if (!differs.empty())
        std::printf("  yield differs: %s\n", differs.c_str());
    bool meets = true;
    for (bool const led : {false, true})
        meets = meets && YieldAtPlan({STATUS_DO_JOIN, led, false, false, false}) == StatusYield::Keeps &&
                YieldAtPlan({STATUS_DO_JOIN, led, false, false, false, true}) ==
                    (led ? StatusYield::Breaks : StatusYield::Keeps);
    Goals::Ranked meeting;
    meeting.ok = true;
    meeting.options.resize(2);
    meeting.options[0].kind = Goals::GoalKind::GuildMeet;
    meeting.options[1].kind = Goals::GoalKind::Errand;
    Goals::Ranked behind = meeting;
    std::swap(behind.options[0], behind.options[1]);
    Check(Goals::AwaitedLeads(meeting, false) && !Goals::AwaitedLeads(meeting, true) &&
              !Goals::AwaitedLeads(behind, false) && !Goals::AwaitedLeads({}, false),
          "WGU3b: a leading meeting ends a trip and an errand's walk, not itself, and an errand before it goes on");
    Check(meets, "WGU3b: the guild's meeting ends for the way to its party and for nothing else, a join never");
    // An offer's Join is no way there (PX2b): a member at the meeting answers it and waits on for its seat
    Goals::Ranked offered = meeting;
    offered.options[0].kind = Goals::GoalKind::Join;
    offered.options[0].reason = Goals::OFFER_REASON;
    Goals::Ranked seated = offered;
    seated.options[0].reason = Goals::GATHERING_REASON;
    Check(!Goals::AwaitedLeads(offered, true) && !Goals::AwaitedLeads(offered, false) &&
              Goals::AwaitedLeads(seated, true) && Goals::AwaitedLeads(seated, false),
          "WGU3b, PX2b: the seat ends the guild's meeting, a trip and an errand's walk, an offer none of them");
}

// Planner-10 PK2: a called company member waits for the group's answer to the call, a new one for its first share
void ShareWaits()
{
    constexpr std::uint32_t NOW = 5000;
    constexpr std::uint64_t CALL = 7;
    auto const taken = [](ShareWait& wait, std::uint64_t from)
    {
        wait.jobFrom = from;
        AnswerShareWait(wait);
    };
    ShareWait called;
    OpenShareWait(called, CALL, NOW);
    bool const holds = WaitsForShare(called, true, NOW);
    taken(called, 0);
    Check(holds && WaitsForShare(called, true, NOW + 1),
          "share wait (PK2): a called member takes a plan without a share and starts nothing of it (mutant: any plan "
          "ends the wait)");
    taken(called, CALL - 1);
    Check(
        WaitsForShare(called, true, NOW + 2) && ShareWaitRuns(called, NOW + 2),
        "share wait (PK2): nor does a share older than the call, held since before the stay, end it, and the next job "
        "goes out without the pause (mutant: any share ends the wait)");
    taken(called, CALL);
    Check(!WaitsForShare(called, true, NOW + 3) && !ShareWaitRuns(called, NOW + 3),
          "share wait (PK2): the share that answers the call starts at once (mutant: only a newer one does)");

    ShareWait alone;
    OpenShareWait(alone, CALL, NOW);
    bool const bound = WaitsForShare(alone, true, NOW + PLAN_WAIT_MS - 1) &&
                       !WaitsForShare(alone, true, NOW + PLAN_WAIT_MS) && !WaitsForShare(alone, true, NOW + 1);
    ShareWait left;
    OpenShareWait(left, CALL, NOW);
    Check(
        bound && !WaitsForShare(left, false, NOW) && !WaitsForShare(left, true, NOW),
        "share wait (PK2): without an answer the bot plans alone 10 s after the call, once, and at once when it is no "
        "member any more (mutants: no bound; the wait begins anew)");

    ShareWait joined;
    OpenShareWait(joined, 1, 0);
    bool const later = !ShareWaitRuns(joined, NOW) && WaitsForShare(joined, true, NOW + PLAN_WAIT_MS) &&
                       WaitsForShare(joined, true, NOW + 2 * PLAN_WAIT_MS - 1);
    taken(joined, 3);
    ShareWait none;
    Check(later && !WaitsForShare(joined, true, NOW + PLAN_WAIT_MS) && !WaitsForShare(none, true, NOW),
          "share wait (PK2): a new member's 10 s count from its first idle look, any share ends them, and no other bot "
          "waits (mutant: the join's clock starts at the join)");

    ShareWait wrapped;
    OpenShareWait(wrapped, CALL, UINT32_MAX - 1000);
    Check(WaitsForShare(wrapped, true, 5000) && !WaitsForShare(wrapped, true, 9000),
          "share wait (PK2): the bound holds over the clock's wrap");
}

// CN.72: the route's next start waits for the plan that is being made, 10 s at most
void StartWaits()
{
    constexpr std::uint32_t NOW = 5000;
    auto const routeGoal = [](std::uint32_t target)
    {
        BotGoals goals;
        Active goal;
        goal.kind = Goals::GoalKind::Quest;
        goal.target = target;
        goal.targetType = Goals::TargetType::Route;
        goals.slot.Set(goal);
        goals.run.running = true;
        return goals;
    };
    BotGoals goals = routeGoal(0);
    bool const none = !WaitsForPlan(goals, false, NOW) && !goals.idleSinceMs;
    bool const waits = WaitsForPlan(goals, true, NOW) && WaitsForPlan(goals, true, NOW + PLAN_WAIT_MS - 1);
    bool const starts = !WaitsForPlan(goals, true, NOW + PLAN_WAIT_MS);
    bool const planCame = !WaitsForPlan(goals, false, NOW + 1);
    goals.waitCounted = true;
    bool const shown = RouteWaits(goals);
    EndPlanWait(goals);
    bool const anew = !RouteWaits(goals) && WaitsForPlan(goals, true, NOW + PLAN_WAIT_MS);
    Check(none && waits && starts && planCame && shown && anew,
          "wait (CN.72): the route's next start waits while a plan is made, 10 s from the first wait on, and not once "
          "the plan is there; the next wait counts anew (mutants: no bound; the clock starts at every look)");

    BotGoals wrapped = routeGoal(0);
    bool const overWrap = WaitsForPlan(wrapped, true, UINT32_MAX - 1000) && WaitsForPlan(wrapped, true, 5000) &&
                          !WaitsForPlan(wrapped, true, 9000);
    BotGoals trip = routeGoal(77);
    BotGoals arrived = routeGoal(0);
    arrived.route.state.goal = OrderPhase::WaitingForPlan;
    BotGoals ended = routeGoal(0);
    ended.run.running = false;
    BotGoals grind = routeGoal(0);
    Active other;
    other.kind = Goals::GoalKind::Grind;
    grind.slot.Set(other);
    Check(overWrap && !WaitsForPlan(trip, true, NOW) && !WaitsForPlan(arrived, true, NOW) &&
              !WaitsForPlan(ended, true, NOW) && !WaitsForPlan(grind, true, NOW),
          "wait (CN.76): a bot's own far trip, a goal that arrived without an order, a run that ended and any other "
          "goal do not wait here (mutant: every goal waits)");

    StatusAtPlan idle;
    StatusAtPlan waiting;
    waiting.waits = true;
    StatusAtPlan aboard = waiting;
    aboard.joinLeads = aboard.aboard = true;
    Check(YieldAtPlan(idle) == StatusYield::Keeps && YieldAtPlan(waiting) == StatusYield::Breaks &&
              YieldAtPlan(aboard) == StatusYield::KeepsTarget,
          "wait (CN.72): the plan an idle route goal waited for may switch at once, for a due need would else wait for "
          "the plan after it; not to its party while aboard a ship (mutant: idle always keeps)");
}

// CN.70: a newer plan ends a running order only when something broke it, nothing of it is left, or its group's stop is
// over (the share's stop number is not the order's). It then waits for the target in hand, unless the bot died
void EndingRule()
{
    constexpr std::uint64_t LOG0 = 11;
    constexpr std::uint32_t ENDING_SEED = 20261225;
    constexpr std::size_t ENDING_CHAINS = 20000;
    constexpr std::size_t ENDING_PLANS = 4;
    using Word = QuestOrderWord;
    using Why = QuestOrderWhy;
    std::uint64_t const routeKey =
        GoalKey(Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0), Executor::Route);
    auto const anyOpen = [](QuestOrderNeed const&) { return true; };
    auto const shareOf = [](std::uint64_t stop)
    {
        OrderAtPlan at;
        at.share = true;
        at.stopNumber = stop;
        return at;
    };
    // The bot runs `order`, given by the plan at `given`
    auto const running = [&](QuestOrder const& order, OrderAtPlan const& given)
    {
        BotGoals goals;
        TakePlan(goals, RouteOf({order}), 1000, given);
        BeginRun(goals, routeKey, LOG0);
        AdvanceRoute(goals, anyOpen, {});
        return goals;
    };
    QuestOrder const x = OrderAt(0, 0, Word::Field, {{1, 0, 3}});
    QuestOrder const y = OrderAt(5, 0, Word::Field, {{1, 1, 2}});
    QuestOrder const other = OrderAt(5, 0, Word::Field, {{2, 0, 1}});
    QuestOrder visit = OrderAt(1, 1, Word::Way, {});
    visit.stop = QuestStopKind::Service;
    QuestOrder urgent = OrderAt(2, 1, Word::Way, {});
    urgent.stop = QuestStopKind::Service;
    urgent.urgent = true;
    OrderAtPlan const own;
    OrderAtPlan const stop1 = shareOf(1);
    OrderAtPlan const stop2 = shareOf(2);
    auto const with = [](OrderAtPlan at, auto const& change)
    {
        change(at);
        return at;
    };
    auto const target = [&](OrderAtPlan const& at) { return with(at, [](OrderAtPlan& a) { a.targetInHand = true; }); };
    auto const emptied = [&](OrderAtPlan const& at) { return with(at, [](OrderAtPlan& a) { a.emptied = true; }); };
    auto const stalled = [&](OrderAtPlan const& at) { return with(at, [](OrderAtPlan& a) { a.stalled = true; }); };
    auto const died = [&](OrderAtPlan const& at) { return with(at, [](OrderAtPlan& a) { a.died = true; }); };
    auto const noQuest = [&](OrderAtPlan const& at)
    {
        return with(at,
                    [](OrderAtPlan& a)
                    {
                        a.inLog = [](std::uint32_t quest) { return quest != 1; };
                        a.open = [](QuestOrderNeed const& need) { return need.quest != 1; };
                    });
    };
    struct Case
    {
        char const* name;
        QuestOrder order;
        OrderAtPlan given;
        std::vector<QuestOrder> fresh;
        OrderAtPlan at;
        OrderLeave leave;
        Why why;
    };
    constexpr OrderLeave STAYS = OrderLeave::Stays;
    constexpr OrderLeave AT_END = OrderLeave::AtTargetEnd;
    constexpr OrderLeave NOW = OrderLeave::Now;
    std::vector<Case> const cases = {
        {"alone, elsewhere", x, own, {y, x}, own, STAYS, Why::None},
        {"alone, quest left out", x, own, {other}, own, STAYS, Why::None},
        {"alone, no quest left", x, own, {other}, noQuest(own), NOW, Why::NothingLeft},
        {"alone, no quest left, target", x, own, {other}, target(noQuest(own)), AT_END, Why::NothingLeft},
        {"alone, no quest left, no route", x, own, {}, noQuest(own), NOW, Why::NothingLeft},
        {"alone, no route", x, own, {}, own, STAYS, Why::None},
        {"alone, emptied", x, own, {y, x}, emptied(own), NOW, Why::SeenEmpty},
        {"alone, emptied, target", x, own, {y, x}, target(emptied(own)), AT_END, Why::SeenEmpty},
        {"alone, stalled", x, own, {y, x}, stalled(own), NOW, Why::Stalled},
        {"alone, stalled, target", x, own, {y, x}, target(stalled(own)), AT_END, Why::Stalled},
        {"alone, died, target", x, own, {y, x}, target(died(own)), NOW, Why::Died},
        {"alone, emptied, begins with it", x, own, {x, y}, target(emptied(own)), STAYS, Why::None},
        {"share, same stop elsewhere", x, stop1, {y, x}, stop1, STAYS, Why::None},
        {"share, same stop, target", x, stop1, {y, x}, target(stop1), STAYS, Why::None},
        {"share, same stop, a visit first", x, stop1, {visit, y}, stop1, STAYS, Why::None},
        {"share, same stop, an urgent visit first", x, stop1, {urgent, x}, stop1, NOW, Why::Visit},
        {"share, same stop, an urgent visit first, target", x, stop1, {urgent, x}, target(stop1), AT_END, Why::Visit},
        {"share, same stop, an urgent visit later", x, stop1, {y, urgent, x}, stop1, STAYS, Why::None},
        {"the urgent visit runs", urgent, stop1, {urgent, x}, stop1, STAYS, Why::None},
        {"a lesson visit, the next stop's", x, stop1, {visit, y}, stop2, NOW, Why::StopMoved},
        {"a lesson visit still listed", visit, stop1, {visit, y}, stop1, STAYS, Why::None},
        {"a lesson visit, an urgent one first", visit, stop1, {urgent, y}, stop1, NOW, Why::Visit},
        {"share, same stop, no quest left", x, stop1, {y}, noQuest(stop1), NOW, Why::NothingLeft},
        {"share, next stop", x, stop1, {y, x}, stop2, NOW, Why::StopMoved},
        {"share, next stop, target", x, stop1, {y, x}, target(stop2), AT_END, Why::StopMoved},
        {"share, next stop, died, target", x, stop1, {y, x}, target(died(stop2)), NOW, Why::Died},
        {"share, next stop is the order", x, stop1, {x, y}, stop2, STAYS, Why::None},
        {"share, next stop gives nothing", x, stop1, {}, stop2, STAYS, Why::None},
        {"own order, first share", x, own, {y, x}, stop1, NOW, Why::StopMoved},
        {"share's order, a plan without a share", x, stop1, {y, x}, own, STAYS, Why::None},
        {"a visit the plan leaves out", visit, stop1, {y}, stop1, NOW, Why::NothingLeft}};
    std::string wrong;
    for (Case const& row : cases)
    {
        BotGoals goals = running(row.order, row.given);
        TakePlan(goals, RouteOf(row.fresh), 2000, row.at);
        bool good = goals.route.running && goals.route.state.leave == row.leave && goals.route.why == row.why &&
                    OrderReplaced(goals) == (row.leave == NOW);
        // At the target's end the order leaves as it would have without one
        if (row.leave == AT_END)
            good = good && HeldBehind(goals) && TargetEnded(goals) && OrderReplaced(goals) && !TargetEnded(goals);
        if (!good)
            wrong += std::string(row.name) + "; ";
    }
    Check(wrong.empty(),
          "ending (CN.70, CN.71): a newer plan ends an order that broke, has nothing left, was given for another stop "
          "of the group or gives way to an urgent visit, at the end of the target in hand unless the bot died, and no "
          "other (mutants: the place read for "
          "the stop; a quest left out counts; a target not waited for alone; a death waits)");
    if (!wrong.empty())
        std::printf("  ending wrong: %s\n", wrong.c_str());

    // The plan after a broken order's does not hear of the moment again
    BotGoals broken = running(x, own);
    TakePlan(broken, RouteOf({y, x}), 2000, target(emptied(own)));
    TakePlan(broken, RouteOf({y, x}), 3000, target(own));
    bool const waits = ToTargetEnd(broken) && broken.route.why == Why::SeenEmpty;
    TakePlan(broken, RouteOf({y, x}), 4000, own);
    bool const leaves = OrderReplaced(broken) && broken.route.why == Why::SeenEmpty;
    TakePlan(broken, RouteOf({y, x}), 5000, target(own));
    bool const noWayBack = OrderReplaced(broken);
    TakePlan(broken, RouteOf({x, y}), 6000, own);
    Check(waits && leaves && noWayBack && !OrderReplaced(broken) && broken.route.why == Why::None,
          "ending (CN.76): a broken order leaves also at the plans after that one, until one begins with it (mutant: "
          "each plan judges anew)");

    // The number follows a share that begins with the order; a new roster's own plan keeps it
    BotGoals follows = running(x, stop1);
    TakePlan(follows, RouteOf({x, y}), 2000, stop2);
    TakePlan(follows, RouteOf({y, x}), 3000, own);
    TakePlan(follows, RouteOf({y, x}), 4000, stop2);
    bool const kept = !OrderReplaced(follows);
    TakePlan(follows, RouteOf({y, x}), 5000, stop1);
    Check(kept && OrderReplaced(follows),
          "ending (CN.76): an order the next stop's share begins with takes its number (mutant: the number stays)");

    // An order set aside leaves too: the bot drops it when it comes back
    BotGoals aside = running(x, stop1);
    NoteOrderLeft(aside, x, StatusEnd::Outcome::Ordered, BotSpot{0, 100.0f, 100.0f});
    TakePlan(aside, RouteOf({y, x}), 2000, target(stop2));
    bool const marked = OrderReplaced(aside) && aside.route.state.aside;
    RouteNext const back = NextOrder(aside, anyOpen, {});
    Check(marked && back.order && SameOrder(*back.order, y) && aside.route.stopNumber == 2 && aside.unfitEvents.empty(),
          "ending (CN.70): an order set aside whose stop is over is dropped at the return, and the new first order has "
          "the new number (mutant: it waits for a target)");

    // Groups and guilds WS20f2 (WS.84): a running trip to the group's stop (a far order at node N, no need) is kept by
    // a newer share whose first stop past a service stop in front is at N, whatever its number, the share's order there
    // after the arrival (next 0); a share whose first stop is at another node replaces it
    QuestOrder trip = OrderAt(3, 3, Word::Way, {});
    trip.stop = QuestStopKind::Far;
    QuestOrder const atStop = OrderAt(3, 3, Word::Field, {{1, 0, 2}});
    QuestOrder const another = OrderAt(4, 4, Word::Field, {{1, 0, 2}});
    auto const takeTrip = [&](std::vector<QuestOrder> fresh, OrderAtPlan const& at)
    {
        BotGoals goals = running(trip, stop1);
        TakePlan(goals, RouteOf(std::move(fresh)), 2000, at);
        return goals;
    };
    BotGoals const tripHeld = takeTrip({visit, atStop}, stop2);
    BotGoals const tripMoved = takeTrip({another}, stop2);
    Check(HeldBehind(takeTrip({urgent, atStop}, stop1)) && OrderReplaced(takeTrip({urgent, another}, stop1)),
          "share (CN.71): a trip to the group's stop goes on past an urgent visit in front of that stop");
    bool const tripKept = tripHeld.route.running && tripHeld.route.running->stop == QuestStopKind::Far &&
                          HeldBehind(tripHeld) && !OrderReplaced(tripHeld) && !ToTargetEnd(tripHeld) &&
                          tripHeld.route.next == 0;
    bool const tripReplaced = tripMoved.route.running && OrderReplaced(tripMoved) && !HeldBehind(tripMoved);
    // Planner-5 PY17a: the trip crosses to its stop's map, so that stop keeps it though the bot stands on another
    OrderAtPlan across = stop2;
    across.mapId = atStop.mapId + 1;
    bool const tripCrosses = HeldBehind(takeTrip({visit, atStop}, across));
    Check(tripKept && tripReplaced && tripCrosses,
          "share (WS20f2): a trip to the group's stop is kept by a newer share that names that stop, its order there "
          "after the arrival, and replaced by one that names another; a stop on another map keeps it too (mutants: "
          "tripKept never, tripKept at any node, the stop judged on the bot's map)");

    // The search: chains of plans over random routes, facts and stop numbers. No order leaves without a reason of
    // CN.70, and none with one stays
    std::mt19937 random(ENDING_SEED);
    auto const pick = [&random](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
    std::vector<QuestOrder> pool;
    for (std::int32_t cell = 0; cell < 3; ++cell)
        for (Word const word : {Word::Field, Word::HandIn})
            for (std::uint32_t quest = 1; quest <= 2; ++quest)
                pool.push_back(OrderAt(cell, 0, word, {{quest, word == Word::HandIn ? ORDER_HAND_IN : 0, 1}}));
    auto const drawn = [&]() { return pool[static_cast<std::size_t>(pick(0, static_cast<int>(pool.size()) - 1))]; };
    std::size_t takes = 0;
    std::size_t noReason = 0;
    std::size_t stayed = 0;
    std::size_t waitFaults = 0;
    std::size_t left = 0;
    for (std::size_t n = 0; n < ENDING_CHAINS; ++n)
    {
        std::uint64_t number = static_cast<std::uint64_t>(pick(0, 2));
        BotGoals goals = running(drawn(), number ? shareOf(number) : own);
        bool brokenYet = false;
        bool leftNow = false;
        for (std::size_t plan = 0; plan < ENDING_PLANS; ++plan)
        {
            std::vector<QuestOrder> fresh;
            for (int k = pick(0, 3); k > 0; --k)
                fresh.push_back(drawn());
            std::uint64_t const stop = static_cast<std::uint64_t>(pick(0, 2));
            int const front = stop ? pick(0, 5) : 0;  // 1: a lesson visit first, 2: an urgent one
            if (front == 1 || front == 2)
                fresh.insert(fresh.begin(), front == 1 ? visit : urgent);
            OrderAtPlan at = stop ? shareOf(stop) : own;
            at.targetInHand = pick(0, 1) == 1;
            at.died = pick(0, 9) == 0;
            at.emptied = pick(0, 9) == 0;
            at.stalled = pick(0, 9) == 0;
            QuestOrder const order = *goals.route.running;  // a plan that begins with it can change its needs
            TakePlan(goals, RouteOf(fresh), 2000, at);
            ++takes;
            // One hand-in named at another node is the same order (one need each here, all open)
            bool const same =
                !fresh.empty() && (SameOrder(fresh.front(), order) ||
                                   (fresh.front().word == Word::HandIn && order.word == Word::HandIn &&
                                    fresh.front().expected.front().quest == order.expected.front().quest));
            if (same)
            {
                number = stop ? stop : number;
                brokenYet = leftNow = false;
                noReason += goals.route.state.leave != STAYS || goals.route.why != Why::None ? 1 : 0;
                continue;
            }
            brokenYet = brokenYet || at.Breaks();
            bool const over = stop && !fresh.empty() && stop != number;
            bool const goes = brokenYet || over || front == 2;
            OrderLeave const leave = goals.route.state.leave;
            noReason += !goes && (leave != STAYS || goals.route.why != Why::None) ? 1 : 0;
            stayed += goes && (leave == STAYS || goals.route.why == Why::None) ? 1 : 0;
            if (goes)
            {
                bool const now = at.died || !at.targetInHand || leftNow;
                waitFaults += leave != (now ? NOW : AT_END) ? 1 : 0;
                leftNow = now;
                ++left;
            }
            else
                leftNow = false;
        }
        noReason += goals.unfitEvents.empty() ? 0 : 1;
    }
    std::printf("info: ending search seed=%u: %zu takes, %zu to leave; %zu for no reason, %zu stayed, %zu waits\n",
                ENDING_SEED, takes, left, noReason, stayed, waitFaults);
    Check(left > 1000 && noReason == 0, "ending (CN.70): no order leaves without a reason of CN.70");
    Check(stayed == 0 && waitFaults == 0,
          "ending (CN.70, CN.76): an order with one leaves, after the target in hand unless the bot died");
}

// Planner-5 PY17a (PLAN 3.1): no plan ends an order and gives the same order next, and none that gives nothing ends an
// order whose quest is in the log, unless the bot died, saw the node empty or stalled. The search draws routes whose
// front expects nothing, has no open need, lies at a node the memory shuts or on another map, and holds each take
// against the order the route then starts (NextOrderOnMap, the memory as StartRoute builds it)
void PlanGivesNoOrderAgain()
{
    constexpr std::uint64_t LOG0 = 11;
    constexpr std::uint32_t AGAIN_SEED = 20261222;
    constexpr std::size_t AGAIN_SEARCHES = 60000;
    constexpr std::uint32_t OTHER_MAP = 1;
    constexpr std::uint32_t PLAN_MS = 2000;
    using Word = QuestOrderWord;
    std::uint64_t const routeKey =
        GoalKey(Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0), Executor::Route);
    std::mt19937 random(AGAIN_SEED);
    auto const pick = [&random](int low, int high) { return std::uniform_int_distribution<int>(low, high)(random); };
    auto const drawn = [&pick](std::vector<QuestOrder> const& from)
    { return from[static_cast<std::size_t>(pick(0, static_cast<int>(from.size()) - 1))]; };
    std::vector<QuestOrder> pool;
    for (std::int32_t cell = 0; cell < 3; ++cell)
        for (Word const word : {Word::Field, Word::HandIn})
            for (std::uint32_t quest = 1; quest <= 2; ++quest)
                pool.push_back(OrderAt(cell, 0, word, {{quest, word == Word::HandIn ? ORDER_HAND_IN : 0, 1}}));
    std::vector<QuestOrder> routes = pool;
    for (std::int32_t cell = 0; cell < 3; ++cell)
    {
        routes.push_back(OrderAt(cell, 0, Word::Field, {}));  // a group's stop the member has nothing at
        routes.push_back(OrderAt(cell, 0, Word::Field, {{1, 0, 1}}, OTHER_MAP));
    }
    std::size_t again = 0;
    std::size_t forNothing = 0;
    std::size_t wrongRule = 0;
    std::size_t wrongGiven = 0;
    std::size_t wrongMinutes = 0;
    std::size_t skippedFronts = 0;
    std::size_t gaveNothing = 0;
    std::size_t replacedCount = 0;
    std::size_t otherNode = 0;
    std::vector<QuestOrder> const begun = routes;
    std::size_t awayKept = 0;
    for (std::size_t n = 0; n < AGAIN_SEARCHES; ++n)
    {
        // The running order may lie on another map (pathing-2 PB16a), but expects something
        QuestOrder running = drawn(begun);
        while (running.expected.empty())
            running = drawn(begun);
        std::vector<QuestOrder> fresh;
        for (int k = pick(0, 4); k > 0; --k)
        {
            fresh.push_back(drawn(routes));
            fresh.back().pricedMinutes = static_cast<float>(k);
        }
        // What is open now, the quests in the log and the memory: dry and shut nodes, a danger entry the plan weighed
        // or a newer one
        bool const kills = pick(0, 3) > 0;
        bool const handIns = pick(0, 3) > 0;
        std::uint32_t const gone = static_cast<std::uint32_t>(pick(0, 7));  // 1, 2: that quest left the log
        auto const open = [=](QuestOrderNeed const& need)
        { return need.quest != gone && (need.objective == ORDER_HAND_IN ? handIns : kills); };
        NodeMemory memory;
        if (pick(0, 3) == 0)
            memory.shut.push_back(drawn(pool).node);
        if (pick(0, 3) == 0)
            memory.dry.push_back(drawn(pool).node);
        OrderAtPlan at;
        at.open = open;
        at.memory = memory;
        at.mapId = 0;
        at.leaves = pick(0, 3) > 0;
        at.inLog = [=](std::uint32_t quest) { return quest != gone; };
        at.share = pick(0, 1) == 1;
        at.stopNumber = at.share ? static_cast<std::uint64_t>(pick(1, 2)) : 0;
        at.targetInHand = pick(0, 1) == 1;
        at.died = pick(0, 9) == 0;
        at.emptied = pick(0, 9) == 0;
        at.stalled = pick(0, 9) == 0;

        BotGoals goals;
        OrderAtPlan given;
        given.share = pick(0, 1) == 1;
        given.stopNumber = given.share ? 1 : 0;
        TakePlan(goals, RouteOf({running}), 1000, given);
        BeginRun(goals, routeKey, LOG0);
        AdvanceRoute(goals, [](QuestOrderNeed const&) { return true; }, {});
        if (pick(0, 2) == 0)
        {
            DangerNode const danger{drawn(pool).node, 5, 10};
            NoteDanger(goals, running, danger, FailedWhen(LOG0, pick(0, 1) ? PLAN_MS - 500 : PLAN_MS + 500));
            at.memory.danger = {danger};
        }
        PlanLook const look = TakePlan(goals, RouteOf(fresh), PLAN_MS, at);

        // The order the route gives, by the start's own walk
        NodeMemory const held = HeldPlanMemory(goals, at.memory);
        BotGoals fromStart = goals;
        fromStart.route = {};
        RouteNext const first = NextOrderOnMap(fromStart, open, held, 0, at.leaves);
        std::optional<QuestOrder> const gives =
            first.step == RouteStep::Order ? std::optional<QuestOrder>(*first.order) : std::nullopt;
        std::size_t const place = gives ? fromStart.route.next : 0;
        skippedFronts += place > 1;
        gaveNothing += !gives && !fresh.empty();
        wrongGiven += look.given != place;

        // The same order: at its place, or a hand-in with the same visit still open, whichever node names it
        auto const sameAs = [&](QuestOrder const& order)
        {
            QuestOrderNeed const& need = running.expected.front();
            return SameOrder(order, running) ||
                   (order.word == Word::HandIn && running.word == Word::HandIn && open(need) &&
                    std::any_of(order.expected.begin(), order.expected.end(), [&need](QuestOrderNeed const& other)
                                { return other.quest == need.quest && other.objective == need.objective; }));
        };
        bool const same = gives && sameAs(*gives);
        otherNode += same && gives->node != running.node;
        awayKept += same && running.mapId == OTHER_MAP;
        bool const replaced = OrderReplaced(goals);
        QuestOrderWhy const why = same                                                     ? QuestOrderWhy::None
                                  : at.emptied                                             ? QuestOrderWhy::SeenEmpty
                                  : at.stalled                                             ? QuestOrderWhy::Stalled
                                  : at.died                                                ? QuestOrderWhy::Died
                                  : at.share && gives && at.stopNumber != given.stopNumber ? QuestOrderWhy::StopMoved
                                  : running.expected.front().quest == gone                 ? QuestOrderWhy::NothingLeft
                                                                                           : QuestOrderWhy::None;
        bool const leaves = why != QuestOrderWhy::None;
        bool const waits = leaves && at.targetInHand && !at.died;
        wrongRule +=
            replaced != (leaves && !waits) || ToTargetEnd(goals) != waits || HeldBehind(goals) != (!same && !replaced);
        wrongRule += goals.route.why != why;
        std::optional<float> const minutes = KeptMinutes(goals, look);
        wrongMinutes += minutes != (same ? std::optional<float>(gives->pricedMinutes) : std::nullopt) ||
                        KeptBy(goals, look) != (replaced ? OrderKept::None
                                                : same   ? OrderKept::First
                                                         : OrderKept::Working);

        bool const ends = replaced || (ToTargetEnd(goals) && TargetEnded(goals));
        if (!ends)
            continue;
        ++replacedCount;
        RouteNext const next = NextOrderOnMap(goals, open, held, 0, at.leaves);
        if (next.step == RouteStep::Order)
            again += sameAs(*next.order) ? 1 : 0;
        else
            forNothing += !at.Breaks() && running.expected.front().quest != gone ? 1 : 0;
    }
    // A stop's visits: one named at another node is the running order's only while a visit of it is open there
    auto const namedAgain = [&](std::uint32_t closed)
    {
        BotGoals goals;
        TakePlan(goals, RouteOf({OrderAt(0, 0, Word::HandIn, {{1, ORDER_HAND_IN, 1}, {2, ORDER_HAND_IN, 1}})}), 1000);
        BeginRun(goals, routeKey, LOG0);
        AdvanceRoute(goals, [](QuestOrderNeed const&) { return true; }, {});
        OrderAtPlan at;
        at.open = [closed](QuestOrderNeed const& need) { return need.quest != closed; };
        PlanLook const look = TakePlan(
            goals, RouteOf({OrderAt(1, 0, Word::HandIn, {{1, ORDER_HAND_IN, 1}, {3, ORDER_HAND_IN, 1}})}), PLAN_MS, at);
        return KeptBy(goals, look);
    };
    Check(namedAgain(0) == OrderKept::First && namedAgain(1) == OrderKept::Working,
          "order again (PY17a): a hand-in stop named at another node is the running order only when a visit both hold "
          "is open (mutants: the node alone is the identity; a closed visit counts)");
    std::printf(
        "info: order-again search seed=%u: %zu takes, %zu orders ended, %zu fronts passed over, %zu routes that "
        "give nothing, %zu hand-ins named at another node, %zu kept on another map; %zu given again, %zu ended for "
        "nothing, %zu rule, %zu "
        "place, %zu stay faults\n",
        AGAIN_SEED, AGAIN_SEARCHES, replacedCount, skippedFronts, gaveNothing, otherNode, awayKept, again, forNothing,
        wrongRule, wrongGiven, wrongMinutes);
    Check(
        skippedFronts > 1000 && gaveNothing > 1000 && replacedCount > 1000 && otherNode > 1000 && awayKept > 100 &&
            again == 0,
        "order again (PY17a): no plan ends an order and gives the same order next (mutants: the front instead of the "
        "first order given; the memory ignored; the open test ignored; the bot's map ignored; the memory read against "
        "the plan before; a hand-in named at another node taken for a new order; an order on another map not found "
        "though the route gives it)");
    Check(forNothing == 0,
          "order again (PY17a): a route that gives nothing now ends no order whose quest is in the log, except at a "
          "breaking moment (mutant: such a route replaces as one that begins elsewhere)");
    Check(wrongRule == 0 && wrongGiven == 0 && wrongMinutes == 0,
          "order again (PY17a): the first order given decides whether the order goes on, is held, to its target's end "
          "or not, and the kept order's stay (mutant: KeptMinutes reads the front)");
}

// Groups-guilds WS18f (WS.65, WS.66): over bots broke to rich, whole and broken, bags free to full, with and without
// a route, a far route, spots and a bag offer: a questing group's member is offered no errand, bag buy, grind, zone
// move or far trip of its own, and each drops by the group's word; its near route (the group's far stop too) stays
void QuestingMember()
{
    namespace H = Planner::GoalHarness;
    using namespace Goals;
    auto const ofGroup = [](Option const& option)
    {
        // GR1a: an errand or bag buy of a pressing need passes the group
        return ((option.kind == GoalKind::Errand || option.kind == GoalKind::BuyBag) &&
                option.level < NeedLevel::Pressing) ||
               option.kind == GoalKind::Grind || option.kind == GoalKind::MoveZone ||
               option.reason.rfind(ROUTE_FAR_REASON, 0) == 0;
    };
    auto const near = [](Ranked const& ranked)
    {
        return std::any_of(ranked.options.begin(), ranked.options.end(), [](Option const& option)
                           { return option.kind == GoalKind::Quest && option.reason == ROUTE_REASON; });
    };
    bool errand = false;
    bool buy = false;
    bool grind = false;
    bool farTrip = false;
    bool none = true;
    bool named = true;
    bool routeKept = true;
    std::size_t cases = 0;
    for (std::uint32_t const money : {0u, 300u, 1000000u})
        for (bool const worn : {false, true})
            for (std::uint16_t const free : {std::uint16_t{8}, std::uint16_t{2}, std::uint16_t{0}})
                for (int const work : {0, 1, 2})  // nothing to quest, a near route, a far route alone
                {
                    Snapshot lone = H::Bot(10, money);
                    lone.bagFree = free;
                    if (worn)
                    {
                        lone.durabilityPercent = 5;
                        lone.lowestDurabilityPercent = 0;
                        lone.brokenItems = 1;
                        lone.repairCheapest = 40;
                    }
                    Snapshot member = lone;
                    member.purpose = true;
                    member.purposeKind = PURPOSE_KIND_QUESTING;
                    member.purposeState = PURPOSE_READY;
                    Situation situation = H::Base();
                    RoutePlan route = H::SampleRoute(lone);
                    if (work == 2)
                    {
                        RoutePlan away = H::SampleRoute(lone, 900.0f);
                        away.orders.front().node = 9101;
                        away.move.zone = 148;  // Darkshore
                        away.move.countedTrip = 10.0f;
                        away.move.contentMinutes = 60.0f;
                        away.move.perMinute = 600.0f;
                        route = RoutePlan{};
                        route.farRoutes = {away};
                        lone.race = member.race = 4;
                    }
                    if (work)
                        situation.route = &route;
                    situation.spots = {H::Spot(11, 150.0f, 10.0f)};
                    situation.bags.sellableSlots = 10;
                    situation.bags.vendor = {77, 1.0f, true};
                    situation.bagOffers = {{4496, 77, 1.0f, 400, 6, 0}};
                    Ranked const alone = H::Rank(lone, situation);
                    Ranked const grouped = H::Rank(member, situation);
                    ++cases;
                    for (Option const& option : alone.options)
                    {
                        errand = errand || option.kind == GoalKind::Errand;
                        buy = buy || option.kind == GoalKind::BuyBag;
                        grind = grind || option.kind == GoalKind::Grind;
                        farTrip = farTrip || option.reason.rfind(ROUTE_FAR_REASON, 0) == 0;
                        if (ofGroup(option))
                            named = named && std::any_of(grouped.dropped.begin(), grouped.dropped.end(),
                                                         [&option](auto const& drop)
                                                         {
                                                             return drop.kind == option.kind &&
                                                                    std::string(drop.reason) == QUESTING_GROUP_REASON;
                                                         });
                    }
                    none = none && std::none_of(grouped.options.begin(), grouped.options.end(), ofGroup);
                    routeKept = routeKept && near(grouped) == near(alone);
                }
    Check(cases == 54 && errand && buy && grind && farTrip,
          "questing member: the lone bots of the cases are offered errands, bag buys, grinds and far trips");
    Check(none, "questing member: no errand, bag buy, grind, zone move or far trip of its own in any case");
    Check(named, "questing member: each of those drops by the group's word");
    Check(routeKept, "questing member: its near route stays wherever a lone bot's does");

    // The group's stops as the member's share: a service stop is kept with nothing earned, a far stop by its worth
    Snapshot member = H::Bot(10, 300);
    member.purpose = true;
    member.purposeKind = PURPOSE_KIND_QUESTING;
    member.purposeState = PURPOSE_READY;
    auto const shared = [&member, &near](QuestStopKind stop, float worth)
    {
        Situation situation = H::Base();
        RoutePlan route = H::SampleRoute(member, worth);
        route.orders.front().stop = stop;
        situation.route = &route;
        return near(H::Rank(member, situation));
    };
    Check(shared(QuestStopKind::Service, 0.0f) && shared(QuestStopKind::Service, 500.0f),
          "questing member: a share that starts at the service stop is kept, also with nothing to earn");
    Check(shared(QuestStopKind::Far, 500.0f), "questing member: the group's far stop passes as its near share");
    // WS20f (WS.84) invariant 4: a share with help orders only earns the member nothing and stays its route option,
    // worth nothing; a lone bot's route that earns nothing is still no option (invariant 7)
    Check(shared(QuestStopKind::Quest, 0.0f),
          "questing member: a quest share that earns nothing (help orders only) stays its route option");
    {
        Snapshot const lone = H::Bot(10, 300);
        Situation situation = H::Base();
        RoutePlan route = H::SampleRoute(lone, 0.0f);
        situation.route = &route;
        Check(!near(H::Rank(lone, situation)), "a lone bot's route that earns nothing is no option");
    }

    // A sick member keeps the sick gate's options, not the group's drop
    Snapshot sick = member;
    sick.sickMs = 600000;
    Situation situation = H::Base();
    situation.spots = {H::Spot(11, 150.0f, 10.0f)};
    Ranked const ill = H::Rank(sick, situation);
    Check(std::none_of(ill.dropped.begin(), ill.dropped.end(),
                       [](auto const& drop) { return std::string(drop.reason) == QUESTING_GROUP_REASON; }),
          "questing member: a sick member's options are the sick gate's");

    // With everything dropped the plan has no option and the member takes the planner's fallback, which never grinds
    Ranked const empty = H::Rank(member, situation);
    std::vector<std::uint32_t> const fallback = IdleList(true, false);
    Check(empty.options.empty() && NotStartedReason(0, false) == Fallback::NoOption &&
              std::find(fallback.begin(), fallback.end(), StatusEnd::STATUS_GO_GRIND) == fallback.end() &&
              std::find(fallback.begin(), fallback.end(), StatusEnd::STATUS_DO_QUEST) == fallback.end(),
          "questing member: with nothing but a grind spot it has no option and its fallback list holds no grind");
}

// Planner-4 PW1 (PW.1, PW.8): the bound takes the bot home. A plan that ranks nothing, or whose best option is refused
// or stalled at its start, counts toward the no-option bound; at and after it the goal model offers the stone home, a
// forced errand left to no group, while the stone is held and ready and the bot stands away from its bind; a cooling
// stone keeps rest in the fallback list; a started option resets the count; a refused start names its path. The
// rule's copy (HomeRule) makes the header's decisions over every input, and a search over random answer sequences
// holds the invariant: past the bound every plan starts an option or offers the stone home, or the stone cannot take
// the bot home (cooling: it rests; none; at home)
enum class Stone : std::uint8_t
{
    Ready,
    Cooling,
    None,
    Count
};

// A copy of the rule to mutate (mutants a to h); with every switch on it makes the header's decisions (checked)
struct HomeRule
{
    bool countsCannot{true};     // false, mutant a: a refused start is not counted
    bool countsStalled{true};    // false, mutant b: a stalled start is not counted
    bool resets{true};           // false, mutant c: a started option does not reset the count
    bool passesGroup{true};      // false, mutant d: LeftToGroup drops a questing member's stone home
    bool honoursCooldown{true};  // false, mutant e: the stone home is offered while it cools
    bool freeOfNeeds{true};      // false, mutant f: the stone home needs a due repair or bags (the sick stone's word)
    bool onlyAtBound{true};      // false, mutant g: the stone home is offered below the bound
    bool namesPath{true};        // false, mutant h: a refused start's word is plain refused

    Fallback Count(std::uint8_t& run, Fallback reason) const
    {
        bool const counts = reason == Fallback::NoOption || (countsCannot && reason == Fallback::CannotStart) ||
                            (countsStalled && reason == Fallback::Stalled);
        if (!counts)
            return reason;
        if (run < NO_OPTION_BOUND)
            ++run;
        return run >= NO_OPTION_BOUND ? Fallback::NoOptionStuck : reason;
    }

    void Start(std::uint8_t& run) const
    {
        if (resets)
            run = 0;
    }

    bool Offered(bool bound, Stone stone, bool grouped, bool due, bool home) const
    {
        if (onlyAtBound && !bound)
            return false;
        if (stone == Stone::None || (honoursCooldown && stone == Stone::Cooling) || home)
            return false;
        if (!freeOfNeeds && !due)
            return false;
        return passesGroup || !grouped;
    }

    std::string Word(StartResult result, Goals::GoalKind kind, Refusal path) const
    {
        if (!namesPath && kind != Goals::GoalKind::None && result == StartResult::Refused)
            return "refused";
        return NotStartedWord(result, kind, path);
    }
};

struct HomeSearch
{
    std::size_t steps{0};
    std::size_t boundPlans{0};  // plans asked at or past the bound
    std::size_t offers{0};
    std::size_t homeStarts{0};
    std::size_t coolingRests{0};  // fallback answers past the bound whose list kept rest for the cooling stone
    std::size_t counterexamples{0};
};

// `sequences` random answer sequences of `length` answers (seeded LCG): each sequence a bot alone or grouped, with or
// without a due repair, away from or at its bind, its stone ready, cooling or none (cooling turns ready at random, any
// state may change); each answer one of WN4's eleven idle kinds, the plan's content the rule's (the stone home first
// when offered, its start refused one time in five)
HomeSearch SearchHome(HomeRule const& rule, std::uint32_t seed, std::size_t sequences, std::size_t length)
{
    enum class Applied : std::uint8_t
    {
        Started,
        Interlude,
        NoOptions,
        CannotStart,
        Stalled
    };
    struct Kind
    {
        IdleInput in;
        Applied applied{Applied::NoOptions};
    };
    auto const kindOf =
        [](bool fresh, bool coming, std::uint32_t wait, bool rejected, bool failed, bool ready, Applied applied)
    {
        Kind kind;
        kind.in.ready = ready;
        kind.in.freshPlan = fresh;
        kind.in.jobComing = coming;
        kind.in.idleForMs = wait;
        kind.in.lastRejected = rejected;
        kind.in.lastFailed = failed;
        kind.applied = applied;
        return kind;
    };
    std::vector<Kind> const kinds = {kindOf(false, false, 0, false, false, true, Applied::NoOptions),
                                     kindOf(true, false, 0, false, false, true, Applied::NoOptions),
                                     kindOf(false, true, 0, false, false, true, Applied::NoOptions),
                                     kindOf(false, true, PLAN_WAIT_MS, false, false, true, Applied::NoOptions),
                                     kindOf(false, false, 0, true, false, true, Applied::NoOptions),
                                     kindOf(false, false, 0, false, true, true, Applied::NoOptions),
                                     kindOf(false, false, 0, false, false, false, Applied::NoOptions),
                                     kindOf(true, false, 0, false, false, true, Applied::CannotStart),
                                     kindOf(true, false, 0, false, false, true, Applied::Stalled),
                                     kindOf(true, false, 0, false, false, true, Applied::Started),
                                     kindOf(true, false, 0, false, false, true, Applied::Interlude)};
    std::uint32_t state = seed;
    auto const next = [&state]()
    {
        state = state * 1664525u + 1013904223u;
        return state >> 8;
    };
    HomeSearch got;
    for (std::size_t sequence = 0; sequence < sequences; ++sequence)
    {
        bool const grouped = next() % 2 != 0;
        bool const due = next() % 2 != 0;
        bool const home = next() % 8 == 0;
        Stone stone = static_cast<Stone>(next() % static_cast<std::uint32_t>(Stone::Count));
        std::uint8_t run = static_cast<std::uint8_t>(next() % (NO_OPTION_BOUND + 1u));
        std::uint8_t shadow = run;  // the count as the rule should keep it
        bool bad = false;
        for (std::size_t step = 0; step < length; ++step)
        {
            if (stone == Stone::Cooling && next() % 3 == 0)
                stone = Stone::Ready;
            else if (next() % 10 == 0)
                stone = static_cast<Stone>(next() % static_cast<std::uint32_t>(Stone::Count));
            Kind const& kind = kinds[next() % kinds.size()];
            ++got.steps;
            std::uint8_t const before = shadow;
            IdleDecision const decision = DecideIdle(kind.in);
            if (decision.action == IdleAction::Wait)
            {
                bad = bad || run != shadow;
                continue;
            }
            bool started = false;
            Fallback reason = decision.reason;
            if (decision.action == IdleAction::Apply)
            {
                bool const bound = run >= NO_OPTION_BOUND;  // AtBound, copied into the plan's situation
                bool const offered = rule.Offered(bound, stone, grouped, due, home);
                got.boundPlans += before >= NO_OPTION_BOUND;
                got.offers += offered;
                // the plan the invariant asks for: past the bound the stone home whenever it can take the bot there
                bool const homeWay = stone == Stone::Ready && !home;
                bad = bad || (before >= NO_OPTION_BOUND && homeWay && !offered);  // d, f (a, b through the count)
                bad = bad || (before < NO_OPTION_BOUND && offered);               // g
                bad = bad || (stone == Stone::Cooling && offered);                // e
                if (offered)
                {
                    bool const refused = next() % 5 == 0;  // a fight, the air: the stone's gates (refused_stone)
                    started = !refused;
                    got.homeStarts += started;
                    reason = started ? Fallback::None : NotStartedReason(1, false);
                    bad = bad || (refused && rule.Word(StartResult::Refused, Goals::GoalKind::Errand, Refusal::Stone) !=
                                                 "refused_stone");  // h
                }
                else if (kind.applied == Applied::Started || kind.applied == Applied::Interlude)
                    started = true;
                else
                    reason = kind.applied == Applied::NoOptions ? NotStartedReason(0, false)
                                                                : NotStartedReason(3, kind.applied == Applied::Stalled);
            }
            if (started)
            {
                rule.Start(run);
                shadow = 0;
            }
            else
            {
                Fallback const answer = rule.Count(run, reason);
                if (Unstarted(reason))
                    shadow = static_cast<std::uint8_t>(std::min<std::uint32_t>(shadow + 1u, NO_OPTION_BOUND));
                // past the bound the fallback rests while the stone cools, else walks on (WN4)
                bool const stuck = shadow >= NO_OPTION_BOUND && Unstarted(reason);
                bool const moves = BoundMoves(answer, stone == Stone::Cooling);
                std::vector<std::uint32_t> const list = IdleList(true, moves);
                bool const rests = std::find(list.begin(), list.end(), StatusEnd::STATUS_REST) != list.end();
                bad = bad || (stuck && answer != Fallback::NoOptionStuck) ||
                      (stuck && rests != (stone == Stone::Cooling));
                got.coolingRests += stuck && rests;
            }
            bad = bad || run != shadow;  // a, b, c
        }
        got.counterexamples += bad;
    }
    return got;
}

// Planner-5 PY25: a stone refused at its cast waits for its next try: the plan is asked at the fallback's clock with
// the situation as its moment, until a stone's errand starts, the sickness ends or a bind's stone is offered no more
void StoneRefusedRetry()
{
    using namespace Goals;
    auto const stone = [](ErrandPurpose purpose, bool forced)
    {
        Option option;
        option.kind = GoalKind::Errand;
        option.minutes = 2.0f;
        option.level = forced ? NeedLevel::None : NeedLevel::Pressing;
        option.forced = forced;
        option.SetErrand(purpose);
        return option;
    };
    auto const planOf = [](std::vector<Option> options)
    {
        auto plan = std::make_shared<GoalPlan>();
        plan->ranked.ok = true;
        plan->ranked.options = std::move(options);
        return plan;
    };
    Option rest;
    rest.kind = GoalKind::SickWait;
    rest.fallback = true;
    rest.reason = SICK_REASON;
    auto const sickPlan = planOf({stone(ErrandPurpose::SickHearth, false), rest});
    auto const verdict = [&](BotGoals const& goals)
    {
        ReplanInput in;
        in.current = {GoalKind::SickWait, 0, 0.0f, false, false};
        in.fresh = &sickPlan->ranked;
        in.delta = MomentsOf(goals);
        return ReplanDecision(in).verdict;
    };

    BotGoals goals;
    goals.slot.Set(GoalOf(GoalKind::SickWait, 0, Source::Planner));
    NoteStoneStart(goals, ErrandPurpose::SickHearth, StartResult::Refused, Refusal::Trip);
    NoteStoneStart(goals, ErrandPurpose::Repair, StartResult::Refused, Refusal::Stone);
    bool const silentBefore = !StoneWaits(goals) && verdict(goals) == ReplanVerdict::Stay;
    NoteStoneStart(goals, ErrandPurpose::SickHearth, StartResult::Refused, Refusal::Stone);
    SpendMoments(goals);
    Check(silentBefore && StoneWaits(goals) && !FallbackAskDue(StoneWaits(goals), FALLBACK_ASK_MS - 1) &&
              FallbackAskDue(StoneWaits(goals), FALLBACK_ASK_MS) && MomentsOf(goals).situation &&
              verdict(goals) == ReplanVerdict::Switch,
          "PY25: a refused stone is asked for again after the fallback's clock, with a moment, and the plan switches "
          "from the sick rest to it");
    NoteStoneStart(goals, ErrandPurpose::SickHearth, StartResult::NotYet, Refusal::Start);
    bool const waitsOn = StoneWaits(goals);
    NoteStoneStart(goals, ErrandPurpose::SickHearth, StartResult::Started, Refusal::Stone);
    Check(waitsOn && !StoneWaits(goals) && verdict(goals) == ReplanVerdict::Stay,
          "PY25: a try that could not start yet keeps the wait; the started stone ends it");
    NoteStoneStart(goals, ErrandPurpose::SickHearth, StartResult::Refused, Refusal::Stone);
    EndSickStone(goals, true);
    bool const whileSick = StoneWaits(goals);
    EndSickStone(goals, false);
    Check(whileSick && !StoneWaits(goals) && !FallbackAskDue(StoneWaits(goals), FALLBACK_ASK_MS),
          "PY25: no asking after the sickness ends");
    NoteStoneStart(goals, ErrandPurpose::BoundHearth, StartResult::Refused, Refusal::Stone);
    EndSickStone(goals, false);
    TakePlan(goals, planOf({stone(ErrandPurpose::BoundHearth, true)}), 1000);
    bool const offered = StoneWaits(goals);
    TakePlan(goals, planOf({rest}), 2000);
    Check(offered && !StoneWaits(goals),
          "PY25: a bind's stone waits without sickness while the plan offers it, and ends when it does not");
}

void NoOptionHome()
{
    namespace H = Planner::GoalHarness;
    using namespace Goals;
    // A bot with nothing to do where it stands (no route, spot or node), a repairer 300 yd away; its bind 600 yd off
    auto const homeBot = [](Stone stone, bool grouped, bool due, bool home)
    {
        Snapshot bot = H::Bot(10, 300);
        bot.hearth = bot.position;
        if (!home)
            bot.hearth.x += 600.0f;
        bot.hasHearthstone = stone != Stone::None;
        bot.hearthCooldownMs = stone == Stone::Cooling ? 600000 : 0;
        if (due)
        {
            bot.brokenItems = 1;
            bot.lowestDurabilityPercent = 0;
            bot.repairCheapest = 40;
        }
        if (grouped)
        {
            bot.purpose = true;
            bot.purposeKind = PURPOSE_KIND_QUESTING;
            bot.purposeState = PURPOSE_READY;
        }
        return bot;
    };
    auto const situationAt = [](bool bound)
    {
        Situation situation = H::Base();
        situation.bags.repairer = {78, WorldTravel::WalkMinutes(300.0f, 7.0f), true};
        situation.bound = bound;
        return situation;
    };
    auto const homeOption = [](Ranked const& ranked) -> Option const*
    {
        auto const found = std::find_if(ranked.options.begin(), ranked.options.end(), [](Option const& option)
                                        { return option.errand == ErrandPurpose::BoundHearth; });
        return found == ranked.options.end() ? nullptr : &*found;
    };
    auto const leadsHome = [&homeOption](Ranked const& ranked, Snapshot const& bot)
    {
        Option const* option = homeOption(ranked);
        return option && option == &ranked.options.front() && option->kind == GoalKind::Errand && option->forced &&
               option->place.x == bot.hearth.x && option->place.y == bot.hearth.y && option->peaceful &&
               option->safeStops;
    };

    // 1: five no-option answers, then the plan offers the stone home first; its start resets the count
    {
        BotGoals goals;
        Fallback answers[NO_OPTION_BOUND] = {};
        for (Fallback& answer : answers)
            answer = BoundNoOption(goals, Fallback::NoOption);
        Snapshot const bot = homeBot(Stone::Ready, false, false, false);
        Ranked const before = H::Rank(bot, situationAt(false));
        Ranked const atBound = H::Rank(bot, situationAt(AtBound(goals)));
        StartResult const started =
            StartActive(goals, GoalKind::Errand, Executor::Errand, {7, 1, 0, false}, [] { return true; });
        Ranked const after = H::Rank(bot, situationAt(AtBound(goals)));
        Check(answers[NO_OPTION_BOUND - 2] == Fallback::NoOption &&
                  answers[NO_OPTION_BOUND - 1] == Fallback::NoOptionStuck && before.options.empty() &&
                  leadsHome(atBound, bot) && started == StartResult::Started && goals.noOptionRun == 0 &&
                  !homeOption(after),
              "PW1: five no-option answers, then the plan's first option is the forced stone home to the bind; its "
              "start resets the count and the next plan offers it no more");
    }
    // 2: refused and stalled answers count; late, failed, rejected and not ready neither count nor reset
    {
        BotGoals goals;
        Fallback const fourth[] = {Fallback::CannotStart, Fallback::Stalled, Fallback::NoOption, Fallback::CannotStart};
        bool belowOwnWord = true;
        for (Fallback const reason : fourth)
        {
            belowOwnWord = belowOwnWord && BoundNoOption(goals, reason) == reason;
            for (Fallback const other : {Fallback::Late, Fallback::Failed, Fallback::Rejected, Fallback::NotReady})
                belowOwnWord = belowOwnWord && BoundNoOption(goals, other) == other;
        }
        std::uint8_t const four = goals.noOptionRun;
        Fallback const fifth = BoundNoOption(goals, Fallback::Stalled);
        Check(belowOwnWord && four == NO_OPTION_BOUND - 1 && fifth == Fallback::NoOptionStuck && AtBound(goals),
              "PW1: refused (cannot_start) and stalled answers count with no-option ones and keep their words below "
              "the bound; the fifth is fallback_no_option_stuck; late, failed, rejected and not ready leave the count");
        // PW1b: a test's shortbound passes its own bound and clocks; the count and the fallback's end read them
        constexpr std::uint8_t SHORT = 2;
        BotGoals shortGoals;
        Fallback const firstShort = BoundNoOption(shortGoals, Fallback::NoOption, SHORT);
        Fallback const secondShort = BoundNoOption(shortGoals, Fallback::CannotStart, SHORT);
        PlannedFacts fallback;
        fallback.inFallback = true;
        fallback.owns = true;
        fallback.status = StatusEnd::STATUS_REST;
        fallback.fallbackMs = 10000;
        fallback.statusMs = 9999;
        bool const runsBelow = !PlannedEnd(Active{}, fallback).ends;
        fallback.statusMs = 10000;
        bool const endsAt = PlannedEnd(Active{}, fallback).ends;
        Check(firstShort == Fallback::NoOption && secondShort == Fallback::NoOptionStuck &&
                  AtBound(shortGoals, SHORT) && !AtBound(shortGoals) && runsBelow && endsAt &&
                  !FallbackAskDue(true, 4999, 5000) && FallbackAskDue(true, 5000, 5000) && !FallbackAskDue(true, 5000),
              "PW1b: a shorter bound and fallback clocks (shortbound) count and end at their own values");
    }
    // 3: the stone cooling, then ready; none; at home; below the bound; a grouped member; the questing test
    {
        Snapshot const cooling = homeBot(Stone::Cooling, false, false, false);
        Snapshot const ready = homeBot(Stone::Ready, false, false, false);
        Ranked const cooled = H::Rank(cooling, situationAt(true));
        Ranked const readyNow = H::Rank(ready, situationAt(true));
        std::vector<std::uint32_t> const coolList = IdleList(true, BoundMoves(Fallback::NoOptionStuck, true));
        std::vector<std::uint32_t> const readyList = IdleList(true, BoundMoves(Fallback::NoOptionStuck, false));
        Check(cooled.options.empty() && BoundStoneWord(cooling) == "cooling" &&
                  std::find(coolList.begin(), coolList.end(), StatusEnd::STATUS_REST) != coolList.end() &&
                  std::find(readyList.begin(), readyList.end(), StatusEnd::STATUS_REST) == readyList.end() &&
                  leadsHome(readyNow, ready),
              "PW1: past the bound a cooling stone gives no option and the fallback keeps rest; once ready the stone "
              "home is offered (mutant e: offered while it cools)");
        Snapshot const none = homeBot(Stone::None, false, false, false);
        Snapshot const atHome = homeBot(Stone::Ready, false, false, true);
        Check(!homeOption(H::Rank(none, situationAt(true))) && !homeOption(H::Rank(atHome, situationAt(true))) &&
                  BoundStoneWord(none) == "no_stone" && BoundStoneWord(atHome) == "at_home" &&
                  BoundStoneWord(ready) == SICK_STONE_OFFERED &&
                  SickStoneWord(ready, FromTraits(ready)) == "nothing_due",
              "PW1: no stone, or a bot at its bind, gets no stone home; one with nothing due gets it (mutant f: the "
              "sick stone's nothing_due)");
        Check(!homeOption(H::Rank(ready, situationAt(false))),
              "PW1: below the bound no stone home (mutant g: offered below the bound)");
        Snapshot const member = homeBot(Stone::Ready, true, true, false);
        Snapshot const lone = homeBot(Stone::Ready, false, true, false);
        Ranked const grouped = H::Rank(member, situationAt(true));
        Ranked const alone = H::Rank(lone, situationAt(true));
        bool const repairAlone = std::any_of(alone.options.begin(), alone.options.end(), [](Option const& option)
                                             { return option.kind == GoalKind::Errand && option.reason == "repair"; });
        // Groups-2 GR1a (GR.3): the broken item is a blocking need, so its repair passes the group and ranks as alone
        bool const repairKept = std::any_of(grouped.options.begin(), grouped.options.end(), [](Option const& option)
                                            { return option.kind == GoalKind::Errand && option.reason == "repair"; });
        Check(leadsHome(grouped, member) && leadsHome(alone, lone) && repairAlone && repairKept,
              "PW1: a questing member is offered the stone home first and its blocking repair errand passes the "
              "group (mutant d: LeftToGroup drops it)");
        Situation questing = situationAt(true);
        questing.questingOnly = true;
        Check(leadsHome(H::Rank(ready, questing), ready),
              "PW1: the questing test's setting keeps the stone home (it serves levelling: the inn's quest givers)");
    }
    // 4: the stone home's cast ends at the bind for a bot without sickness; a refused cast is no miss
    {
        Active hearth;
        hearth.kind = GoalKind::Errand;
        hearth.source = Source::Planner;
        hearth.SetErrand(ErrandPurpose::BoundHearth);
        hearth.minutes = 1.0f;
        hearth.startedMs = 1000;
        PlannedFacts cast;
        cast.status = StatusEnd::STATUS_REST;
        cast.owns = true;
        cast.nowMs = 1000 + 30000;
        PlannedFacts atBind = cast;
        atBind.atBind = true;
        PlannedAnswer const casting = PlannedEnd(hearth, cast);
        PlannedAnswer const arrived = PlannedEnd(hearth, atBind);
        BotGoals goals;
        NoteRefused(goals, hearth, {1000, 10});
        Active repair = hearth;
        repair.SetErrand(ErrandPurpose::Repair);
        BotGoals missed;
        NoteRefused(missed, repair, {1000, 10});
        Check(casting.planned && !casting.ends && arrived.ends && arrived.outcome == StatusEnd::Outcome::Arrived &&
                  std::string(arrived.word) == "hearth_bind" && !WaitsFor(goals, hearth, 2000, 10) &&
                  WaitsFor(missed, repair, 2000, 10) && HearthErrand(ErrandPurpose::BoundHearth) &&
                  HearthErrand(ErrandPurpose::SickHearth) && !HearthErrand(ErrandPurpose::Repair),
              "PW1: the stone home's rest ends at the bind without sickness (hearth_bind); a refused cast is no miss, "
              "the next plan offers it again");
    }
    // 5: a refused start names its path, one word per path; the other results keep their words
    {
        HomeRule const rule;
        bool distinct = true;
        std::vector<std::string> words;
        for (std::uint8_t path = 0; path < static_cast<std::uint8_t>(Refusal::Count); ++path)
        {
            std::string const word = rule.Word(StartResult::Refused, GoalKind::Quest, static_cast<Refusal>(path));
            distinct = distinct && word.rfind("refused_", 0) == 0 &&
                       std::find(words.begin(), words.end(), word) == words.end();
            words.push_back(word);
        }
        Check(
            distinct &&
                std::string(NotStartedWord(StartResult::Refused, GoalKind::Errand, Refusal::Stone)) ==
                    "refused_stone" &&
                std::string(NotStartedWord(StartResult::Refused, GoalKind::None, Refusal::Stone)) == "no_option" &&
                std::string(NotStartedWord(StartResult::Stalled, GoalKind::Quest, Refusal::RouteOrder)) == "stalled" &&
                std::string(NotStartedWord(StartResult::NotYet, GoalKind::Errand, Refusal::Start)) == "not_yet",
            "PW1: each refusal path has its own refused_ word (the stone's refused_stone); no_option, stalled and "
            "not_yet keep theirs");
        HomeRule plain;
        plain.namesPath = false;
        Check(plain.Word(StartResult::Refused, GoalKind::Quest, Refusal::RouteOrder) == "refused",
              "PW1 mutant h: the plain word names no path (the check above refuses it)");
    }
    // 6: the rule's copy makes the header's decisions: the count over every count and reason, the offer over every
    // bound, stone, group, need and place, the word over every result, kind and path
    HomeRule const rule;
    {
        std::size_t inputs = 0;
        std::size_t differ = 0;
        for (std::uint8_t start = 0; start <= NO_OPTION_BOUND; ++start)
            for (std::uint8_t r = 0; r < static_cast<std::uint8_t>(Fallback::Count); ++r)
            {
                BotGoals goals;
                goals.noOptionRun = start;
                std::uint8_t run = start;
                Fallback const real = BoundNoOption(goals, static_cast<Fallback>(r));
                Fallback const copy = rule.Count(run, static_cast<Fallback>(r));
                ++inputs;
                differ += real != copy || goals.noOptionRun != run;
            }
        for (bool const bound : {false, true})
            for (std::uint8_t s = 0; s < static_cast<std::uint8_t>(Stone::Count); ++s)
                for (bool const grouped : {false, true})
                    for (bool const due : {false, true})
                        for (bool const home : {false, true})
                        {
                            Snapshot const bot = homeBot(static_cast<Stone>(s), grouped, due, home);
                            Ranked const ranked = H::Rank(bot, situationAt(bound));
                            bool const real = homeOption(ranked) != nullptr;
                            ++inputs;
                            differ += real != rule.Offered(bound, static_cast<Stone>(s), grouped, due, home) ||
                                      (real && !leadsHome(ranked, bot));
                        }
        for (std::uint8_t result = 0; result <= static_cast<std::uint8_t>(StartResult::NotYet); ++result)
            for (GoalKind const kind : {GoalKind::None, GoalKind::Errand, GoalKind::Quest})
                for (std::uint8_t path = 0; path < static_cast<std::uint8_t>(Refusal::Count); ++path)
                {
                    ++inputs;
                    differ += rule.Word(static_cast<StartResult>(result), kind, static_cast<Refusal>(path)) !=
                              NotStartedWord(static_cast<StartResult>(result), kind, static_cast<Refusal>(path));
                }
        std::printf("info: PW1 rule copy: %zu inputs, %zu differ from the header\n", inputs, differ);
        Check(differ == 0 && inputs == 6 * static_cast<std::size_t>(Fallback::Count) + 48 + 6 * 3 * 8,
              "PW1: the rule's copy makes the header's count, offer and word decisions over every input");
    }
    // 7: the search over random answer sequences, then each mutant
    constexpr std::uint32_t SEED = 20261220;
    constexpr std::size_t SEQUENCES = 4000;
    constexpr std::size_t LENGTH = 24;
    HomeSearch const real = SearchHome(rule, SEED, SEQUENCES, LENGTH);
    std::printf(
        "info: PW1 search: %zu sequences, %zu answers, %zu plans at the bound, %zu offers, %zu starts home, "
        "%zu cooling rests, %zu counterexamples\n",
        SEQUENCES, real.steps, real.boundPlans, real.offers, real.homeStarts, real.coolingRests, real.counterexamples);
    Check(real.counterexamples == 0 && real.boundPlans > 0 && real.homeStarts > 0 && real.coolingRests > 0,
          "PW1 search: past the bound every plan starts an option or offers the stone home, or the stone cannot take "
          "the bot home (cooling: the fallback rests); a started option resets the count; refused and stalled count");
    struct Mutant
    {
        char const* name;
        bool HomeRule::* off;
    };
    Mutant const mutants[] = {{"PW1 mutant a: a refused start is not counted", &HomeRule::countsCannot},
                              {"PW1 mutant b: a stalled start is not counted", &HomeRule::countsStalled},
                              {"PW1 mutant c: a started option does not reset the count", &HomeRule::resets},
                              {"PW1 mutant d: LeftToGroup drops the member's stone home", &HomeRule::passesGroup},
                              {"PW1 mutant e: the stone home is offered while it cools", &HomeRule::honoursCooldown},
                              {"PW1 mutant f: the stone home needs a due repair or bags", &HomeRule::freeOfNeeds},
                              {"PW1 mutant g: the stone home is offered below the bound", &HomeRule::onlyAtBound},
                              {"PW1 mutant h: a refused start's word names no path", &HomeRule::namesPath}};
    for (Mutant const& mutant : mutants)
    {
        HomeRule broken;
        broken.*mutant.off = false;
        HomeSearch const found = SearchHome(broken, SEED, SEQUENCES, LENGTH);
        std::printf("info: %s: %zu counterexamples\n", mutant.name, found.counterexamples);
        Check(found.counterexamples > 0, mutant.name);
    }
}

// Profession coverage WPC45b: a quest without a way stays out of the path's bills for its time, a too far one is told
// once
void CraftTripMemory()
{
    using namespace GoalApply;
    std::uint32_t const start = 0xffffff00u;  // the clock turns over inside the wait
    CraftTrips trips;
    NoteCraftNoWay(trips, 5283, start);
    NoteCraftNoWay(trips, 5301, start + 1000);
    NoteCraftNoWay(trips, 5283, start + 2000);
    using Ids = std::vector<std::uint32_t>;
    Check(CraftNoWay(trips, start + 2000) == Ids{5283, 5301} && trips.noWay.size() == 2 &&
              CraftNoWay(trips, start + 1000 + CRAFT_NO_WAY_MS) == Ids{5283} &&
              CraftNoWay(trips, start + 2000 + CRAFT_NO_WAY_MS).empty() && CraftNoWay({}, start).empty(),
          "craft trips: a quest without a way is out of the bills an hour from the last plan that found none");
    NoteCraftNoWay(trips, 6000, start + 2000 + CRAFT_NO_WAY_MS);
    Check(trips.noWay.size() == 1, "craft trips: the ones whose time is over are forgotten");
    bool const first = TellCraftFar(trips, 5283);
    bool const again = TellCraftFar(trips, 5283);
    bool const nothing = TellCraftFar(trips, 0);
    bool const later = TellCraftFar(trips, 5283);
    bool const other = TellCraftFar(trips, 5301);
    Check(first && !again && !nothing && !later && other, "craft trips: a too far quest is told once");
}

// Economy 2 ED8b: a gathering under way keeps its laps after a trip arrives in its zone
void SessionKeepsLaps()
{
    using namespace GoalApply;
    std::uint16_t const mining = 186;
    std::uint16_t const herbs = 182;
    std::uint32_t const own = 1519;
    auto const lap = [](std::uint32_t id, std::uint16_t skill, std::uint32_t zone)
    {
        Goals::GatherNode node;
        node.id = id;
        node.skill = skill;
        node.zone = zone;
        return node;
    };
    // the plan's option of a lap, as AddNodes makes it
    auto const optionOf = [](Goals::GatherNode const& node)
    {
        Goals::Option made;
        made.kind = Goals::GoalKind::Gather;
        made.target = node.id;
        made.gatherLine = node.skill;
        made.gatherZone = node.zone;
        return made;
    };
    auto const zones = [](std::vector<Goals::GatherNode> const& laps)
    {
        std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
        for (Goals::GatherNode const& node : laps)
            out.emplace_back(node.id, node.zone);
        return out;
    };
    using Laps = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
    Goals::SessionGoal const trip{Goals::GoalKind::Gather, 100, mining, own};
    std::vector<Goals::GatherNode> const verdict{lap(200, mining, 0),  lap(200, mining, own), lap(300, herbs, own),
                                                 lap(400, mining, 40), lap(500, mining, 0),   lap(600, mining, own),
                                                 lap(600, herbs, own)};
    std::vector<Goals::GatherNode> const kept = Goals::SessionLaps(verdict, trip, own);
    Check(zones(kept) == Laps{{200, own}, {300, 0}, {400, 40}, {500, 0}, {600, own}} && kept[4].skill == mining,
          "session laps: the trip's zone and line keep their zone and win over a lap from the same stop");

    BotGoals goals;
    goals.sessionRun = SessionRun{trip};
    SessionStart const goes = StartSession(goals, optionOf(kept.front()), 1000);
    Check(goes.end == SessionEnd::Running && goals.sessionRun && goals.sessionRun->goal.target == 200,
          "session laps: the session goes on with the next lap of its zone, not ended as replaced");

    Check(zones(Goals::SessionLaps(verdict, std::nullopt, own)) ==
              Laps{{200, 0}, {300, 0}, {400, 40}, {500, 0}, {600, 0}},
          "session laps: without a session every lap of the own zone stands where the bot does, one per stop");
    Goals::SessionGoal const local{Goals::GoalKind::Gather, 100, mining, 0};
    Check(zones(Goals::SessionLaps(verdict, local, own)) == Laps{{200, 0}, {300, 0}, {400, 40}, {500, 0}, {600, 0}},
          "session laps: a session where the bot stood has no zone of its own");
}

// CN25i: the words are what logs, rows, the bridge and the hub's tools match, and the failure book keys an errand by
// them as by a plain text; full bags' two words are one errand
void ErrandPurposeWords()
{
    using Goals::ErrandPurpose;
    struct Row
    {
        ErrandPurpose purpose;
        char const* word;
        bool hearth;
        bool ownStop;
    };
    constexpr std::array<Row, static_cast<std::size_t>(ErrandPurpose::Count)> ROWS = {
        {{ErrandPurpose::None, "", false, false},
         {ErrandPurpose::BagsFull, "bags_full", false, false},
         {ErrandPurpose::Repair, "repair", false, false},
         {ErrandPurpose::Stock, "stock", false, false},
         {ErrandPurpose::Training, "training", false, true},
         {ErrandPurpose::Riding, "riding", false, true},
         {ErrandPurpose::Pet, "pet", false, true},
         {ErrandPurpose::Rune, "rune", false, true},
         {ErrandPurpose::Charter, "charter", false, true},
         {ErrandPurpose::Craft, "craft", false, false},
         {ErrandPurpose::OrderMail, "order_mail", false, false},
         {ErrandPurpose::GuildBank, "guild_bank", false, false},
         {ErrandPurpose::SickHearth, "sick_hearth", true, false},
         {ErrandPurpose::BoundHearth, "bound_hearth", true, false},
         {ErrandPurpose::StrengthGear, "strength_gear", false, false},
         {ErrandPurpose::Bag, "bag_worth_price", false, false}}};
    auto const id = [](Goals::Goal const& goal)
    {
        Active errand;
        static_cast<Goals::Goal&>(errand) = goal;
        return ErrandSubject(errand).id;
    };
    bool right = true;
    for (Row const& row : ROWS)
    {
        Goals::Goal goal;
        goal.kind = Goals::GoalKind::Errand;
        goal.SetErrand(row.purpose);
        Goals::Goal text = goal;
        text.errand = ErrandPurpose::None;
        text.reason = row.word;
        right = right && goal.reason == row.word && id(goal) == id(text) &&
                Goals::HearthErrand(row.purpose) == row.hearth && Goals::OwnStopErrand(row.purpose) == row.ownStop;
        if (row.purpose == ErrandPurpose::BagsFull)
        {
            goal.SetErrand(row.purpose, true);
            right = right && goal.reason == "bags_full_vendor_near" && id(goal) == id(text);
        }
    }
    Check(right, "CN25i: every errand purpose keeps its word and its failure key");
}

// CN.74, CN.78: "do this quest" is a route goal of that quest alone. The invariant, whatever plan is held and whatever
// ends the goal: no order of a plan made for other goals is given to it, and none of its plan to another goal
void OnlyQuest()
{
    constexpr std::uint32_t TOLD = 77;
    constexpr std::uint32_t OTHER = 78;
    constexpr std::uint32_t NOW = 5000;
    Place const here{0, 1.0f, 2.0f, 3.0f};
    auto const open = [](QuestOrderNeed const&) { return true; };
    auto const planFor = [](std::uint32_t only, std::uint32_t quest)
    {
        auto plan = std::make_shared<Goals::GoalPlan>();
        plan->onlyQuest = only;
        QuestOrder order;
        order.node = quest;
        order.expected = {{quest, 0, 1}};
        plan->route.orders = {order};
        return plan;
    };
    // The quest of the order the route gives now; 0: none
    auto const gives = [&open](BotGoals& goals) -> std::uint32_t
    {
        RouteNext const next = NextOrderOnMap(goals, open, {}, 0, true);
        return next.step == RouteStep::Order ? next.order->expected.front().quest : 0;
    };
    Active const goal = OnlyQuestGoal(TOLD, here, NOW);
    std::uint64_t const key = GoalKey(goal, Executor::Route);
    Active const own = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0);
    std::uint64_t const ownKey = GoalKey(own, Executor::Route);
    // A bot on its own route, told to do the quest
    auto const told = [&]
    {
        BotGoals goals;
        goals.slot.Set(own);
        BeginRun(goals, ownKey, 5);
        TakePlan(goals, planFor(0, OTHER), 1);
        gives(goals);
        StartOnlyQuest(goals, goal, {key, 5});
        return goals;
    };

    Check(IsExternal(goal.source) && RunsRoute(goal) && !IsFarRoute(goal) &&
              ExecutorFor(goal, Reach{}) == Executor::Route && goal.onlyQuest == TOLD && IsRouteKey(key) &&
              key != ownKey && key != GoalKey(OnlyQuestGoal(OTHER, here, NOW), Executor::Route),
          "only quest: an external near route goal with a key of its own (mutant: the own route's key)");

    BotGoals waiting = told();
    Check(OnlyQuestOf(waiting) == TOLD && waiting.run.running && !waiting.route.running && !PlanFits(waiting) &&
              WaitsForPlan(waiting, true, NOW) && WaitsForPlan(waiting, true, NOW + 10 * PLAN_WAIT_MS),
          "only quest: the goal waits for its own plan however long it takes (mutant: the 10 s bound, then the held "
          "plan's order)");
    Check(!WaitsForPlan(waiting, false, NOW) && gives(waiting) == 0 && waiting.planUsed,
          "only quest: with no plan coming the held plan gives no order, so the goal ends (mutant: no PlanFits)");

    BotGoals works = told();
    TakePlan(works, planFor(TOLD, TOLD), 2);
    EndPlanWait(works);
    bool const bounded =
        WaitsForPlan(works, true, NOW) && !WaitsForPlan(works, true, NOW + PLAN_WAIT_MS) && PlanFits(works);
    Check(bounded && gives(works) == TOLD, "only quest: its plan's order starts, and the wait has its bound again");
    // Questing-classic QC9 (q10723): the route's next order is a hand-in the quest is not ready for, so the step after
    // a use that gave one credit of three gives none, and the ask held at that end is owed
    BotGoals partly = told();
    TakePlan(partly, planFor(TOLD, OTHER), 2);
    EndPlanWait(partly);
    bool const nothing =
        NextOrderOnMap(partly, [](QuestOrderNeed const&) { return false; }, {}, 0, true).step == RouteStep::Done;
    Check(nothing && ToldQuestGoesOn(partly, true, false) && ToldQuestGoesOn(partly, false, true) &&
              !ToldQuestGoesOn(partly, false, false),
          "only quest: the goal goes on with a new plan where an order's end held the ask, and ends where the new plan "
          "gives nothing either (mutant: it ends at the first step without an order)");
    BotGoals alone;
    alone.slot.Set(own);
    BeginRun(alone, ownKey, 5);
    Check(!ToldQuestGoesOn(alone, true, true), "only quest: the bot's own route goal ends as before");
    // A pressing need in the held plan switches the bot's own route goal at a checkpoint, not the told quest's
    auto pressed = std::make_shared<Goals::GoalPlan>(*planFor(TOLD, TOLD));
    Goals::Option need;
    need.kind = Goals::GoalKind::Errand;
    need.target = 911;
    need.level = Goals::NeedLevel::Pressing;
    need.SetErrand(Goals::ErrandPurpose::Training);
    need.minutes = 10.0f;
    need.valuePerMinute = 4.68f;
    pressed->ranked.ok = true;
    pressed->ranked.options = {need};
    works.plan = pressed;
    works.checkpoint = true;
    BotGoals ownRoute = works;
    ownRoute.slot = {};
    ownRoute.slot.Set(own);
    Check(StopSwitches(ownRoute) && !StopSwitches(works),
          "only quest: no held plan switches an external goal (mutant: every stop asks)");

    // Every way the goal ends or is replaced; the pin goes with it, and its plan gives nobody an order
    struct End
    {
        char const* word;
        std::function<void(BotGoals&)> apply;
    };
    std::vector<End> const ends = {
        {"its executor", [](BotGoals& goals) { goals.slot.End(0); }},
        {"a pause", [](BotGoals& goals) { BridgePause(goals, true, NOW); }},
        {"a resume", [](BotGoals& goals) { BridgePause(goals, false, NOW); }},
        {"another order",
         [&here](BotGoals& goals) { TakeBridgeGoal(goals, BridgeGoalFor(BridgeOrder::GrindHere, here, here, NOW)); }},
        {"another quest's order",
         [&here](BotGoals& goals)
         {
             Active const next = OnlyQuestGoal(OTHER, here, NOW);
             StartOnlyQuest(goals, next, {GoalKey(next, Executor::Route), 5});
         }},
    };
    for (End const& end : ends)
    {
        BotGoals goals = told();
        TakePlan(goals, planFor(TOLD, TOLD), 2);
        end.apply(goals);
        bool const gone = OnlyQuestOf(goals) != TOLD && !PlanFits(goals);
        if (!goals.slot.Query().Is())
            goals.slot.Set(own);
        ClearRoute(goals);
        Check(gone && gives(goals) == 0, end.word);
    }

    BotGoals errand = told();
    TakePlan(errand, planFor(TOLD, TOLD), 2);
    bool const refused = !errand.slot.Set(GoalOf(Goals::GoalKind::Errand, 1, Source::Planner));
    TakeBridgeGoal(errand, BridgeGoalFor(BridgeOrder::Errands, here, here, NOW));
    bool const held = OnlyQuestOf(errand) == TOLD && PlanFits(errand);
    errand.slot.End(0);
    Check(refused && held && OnlyQuestOf(errand) == TOLD && gives(errand) == TOLD,
          "only quest: an ordered errand keeps the goal behind it (mutant: only the slot's current goal is read)");

    BotGoals stalled = told();
    StallGoal(stalled, stalled.run.key, 0, 0);
    Check(!MayStart(stalled, key) && MayStart(stalled, ownKey),
          "only quest: its stall leaves the bot's own route free to start");

    // CN.78: a test's hold lets the told quest through and nothing else; a hold that comes later ends it
    BotGoals const idle;
    BotGoals under = told();
    TakePlan(under, planFor(TOLD, TOLD), 2);
    BotGoals released = under;
    BotGoals ownHeld = under;
    ownHeld.slot = {};
    ownHeld.slot.Set(own);
    Check(PlannerFree(false, nullptr) && !PlannerFree(true, nullptr) && !PlannerFree(true, &idle) &&
              !PlannerFree(true, &ownHeld) && PlannerFree(true, &under) && !Release(released) &&
              OnlyQuestOf(released) == TOLD && gives(released) == TOLD,
          "only quest: a held planner is free for it alone, and a release leaves it (mutant: the hold ignores it)");
    Check(HoldOnlyQuest(under) && !under.slot.Query().Is() && !under.run.running && !PlannerFree(true, &under) &&
              !HoldOnlyQuest(under) && !HoldOnlyQuest(ownHeld) && ownHeld.slot.Query().Is(),
          "only quest: a hold turning on ends it and no other goal (mutant: the held bot goes on)");

    BridgeFacts facts;
    facts.inScope = facts.questInLog = true;
    int read = 0;
    facts.questWork = [&read] { return ++read > 0; };
    auto const answer = [&facts, &read](auto change)
    {
        BridgeFacts changed = facts;
        change(changed);
        read = 0;
        return OnlyQuestCheck(changed);
    };
    Check(answer([](BridgeFacts&) {}) == BridgeAnswer::Done && read == 1 &&
              answer([](BridgeFacts& f) { f.inScope = false; }) == BridgeAnswer::NotPlanner && !read &&
              answer([](BridgeFacts& f) { f.groupHolds = true; }) == BridgeAnswer::GoalHeld && !read &&
              answer([](BridgeFacts& f) { f.questInLog = false; }) == BridgeAnswer::NoSuchQuest && !read &&
              answer([](BridgeFacts& f) { f.questWork = [] { return false; }; }) == BridgeAnswer::Failed &&
              answer([](BridgeFacts& f) { f.questWork = nullptr; }) == BridgeAnswer::Failed,
          "only quest: refused at once out of scope, in a questing group, without the quest and with nothing to go to; "
          "the listing is read last");
}

// Planner-9 PR3: a stop that gave nothing of what it was for is a failed errand, need by need, for a bot alone and for
// a member at its group's service stop alike
void StopThatGaveNothing()
{
    using Goals::ErrandPurpose;
    using Goals::NeedLevel;
    using StatusEnd::Outcome;
    using WorldTravel::ErrandKind;
    constexpr std::uint32_t ENTRY = 3344;
    constexpr std::uint64_t NOW = 5000;
    constexpr std::uint8_t LEVEL = 12;
    constexpr std::uint64_t LOG = 7;
    auto const errandFor = [](ErrandPurpose purpose)
    {
        Active errand = GoalOf(Goals::GoalKind::Errand, ENTRY, Source::Planner);
        errand.SetErrand(purpose);
        return errand;
    };
    auto const alone =
        [&](BotGoals& goals, ErrandPurpose purpose, ErrandFacts const& facts, std::uint64_t ms, std::uint64_t gold = 0)
    {
        goals.slot.Set(errandFor(purpose));
        goals.facts = facts;
        NoteInterludeEnd(goals, Goals::GoalKind::Errand, Outcome::Finished, {ms, LEVEL, gold});
    };
    // The end as Planner::EndService gives it: done when the stop gave something
    auto const inGroup = [&](BotGoals& goals, std::uint16_t services, ErrandFacts const& facts, std::uint64_t ms,
                             std::uint32_t trainerKey = 0)
    {
        QuestOrder order;
        order.word = QuestOrderWord::Way;
        order.stop = QuestStopKind::Service;
        order.serviceEntry = ENTRY;
        order.services = services;
        auto plan = std::make_shared<Goals::GoalPlan>();
        plan->route.orders = {order};
        plan->lesson.trainer = trainerKey;
        plan->ridingTrainer = trainerKey;
        TakePlan(goals, plan, 1000);
        goals.route = {};
        AdvanceRoute(goals, [](QuestOrderNeed const&) { return true; }, {});
        goals.facts = facts;
        bool const done = ServiceGave(services, facts);
        EndRouteOrder(goals, order, done ? QuestOrderEnd::Done : QuestOrderEnd::Arrived,
                      {LOG, static_cast<std::uint32_t>(ms), ms, LEVEL});
        return done;
    };
    auto const waits = [&](BotGoals const& goals, ErrandPurpose purpose, std::uint64_t ms, std::uint64_t gold = 0)
    { return WaitsFor(goals, errandFor(purpose), ms, LEVEL, gold); };

    struct Case
    {
        ErrandKind kind;
        ErrandPurpose purpose;
    };
    Case const cases[] = {{ErrandKind::Sell, ErrandPurpose::BagsFull},
                          {ErrandKind::Repair, ErrandPurpose::Repair},
                          {ErrandKind::Train, ErrandPurpose::Training},
                          {ErrandKind::Ride, ErrandPurpose::Riding},
                          {ErrandKind::Shop, ErrandPurpose::Stock}};
    bool solo = true;
    bool service = true;
    for (Case const& each : cases)
    {
        ErrandFacts nothing;
        nothing.repair = NeedLevel::Wanted;  // a worn bot whose repairer was gone
        ErrandFacts gave = nothing;
        gave.Note(each.purpose);
        ErrandFacts other = nothing;  // the trip got something else
        other.Note(each.purpose == ErrandPurpose::Training ? ErrandPurpose::Riding : ErrandPurpose::Training);
        BotGoals without;
        alone(without, each.purpose, nothing, NOW);
        BotGoals wrong;
        alone(wrong, each.purpose, other, NOW);
        BotGoals with;
        alone(with, each.purpose, gave, NOW);
        solo = solo && waits(without, each.purpose, NOW + 1) && waits(wrong, each.purpose, NOW + 1) &&
               with.failures.entries.empty();
        std::uint16_t const bit = Goals::ErrandBit(each.kind);
        BotGoals memberWithout;
        bool const missed = !inGroup(memberWithout, bit, nothing, NOW);
        BotGoals memberWith;
        bool const done = inGroup(memberWith, bit, gave, NOW);
        service = service && missed && waits(memberWithout, each.purpose, NOW + 1) && done &&
                  memberWith.failures.entries.empty();
    }
    Check(solo,
          "PR3: a sale, repair, lesson, riding rank or goods errand alone waits when its stop gave nothing of it, "
          "whatever else the trip got, and does not when it did (mutant: goods are not asked for)");
    Check(service, "PR3: the same needs at a group's service stop (mutant: a stop reached is a stop done)");

    // A repair: pressing wear left is never a gain; worn a little with a part paid, or not worn at all, is
    auto const repaired = [](NeedLevel left, bool paid)
    {
        ErrandFacts facts;
        facts.repair = left;
        if (paid)
            facts.Note(ErrandPurpose::Repair);
        return StopGave(ErrandPurpose::Repair, facts);
    };
    Check(!repaired(NeedLevel::Pressing, true) && !repaired(NeedLevel::Wanted, false) &&
              repaired(NeedLevel::Wanted, true) && repaired(NeedLevel::None, false),
          "PR3: a repair counts when nothing presses any more and the wear is gone or was paid in part");
    ErrandFacts worn;
    worn.repair = NeedLevel::Pressing;
    worn.Note(ErrandPurpose::BagsFull);
    BotGoals sold;
    alone(sold, ErrandPurpose::BagsFull, worn, NOW);
    Check(sold.failures.entries.empty(), "PR3: a bag errand that sold is done though the gear still presses");

    // One stop, two needs: the sale gave, the lesson did not
    {
        constexpr std::uint16_t BOTH = Goals::ErrandBit(ErrandKind::Sell) | Goals::ErrandBit(ErrandKind::Train);
        BotGoals goals;
        bool const none = !inGroup(goals, BOTH, {}, NOW);
        bool const held =
            waits(goals, ErrandPurpose::BagsFull, NOW + 1) && waits(goals, ErrandPurpose::Training, NOW + 1);
        ErrandFacts sale;
        sale.Note(ErrandPurpose::BagsFull);
        bool const done = inGroup(goals, BOTH, sale, NOW + BLOCK);
        std::vector<WorldTravel::WantedService> places = {
            {ErrandKind::Sell, {}, ENTRY}, {ErrandKind::Train, {}, ENTRY}, {ErrandKind::Train, {}, ENTRY + 1}};
        DropWaitingServices(goals, {NOW + BLOCK + 1, LEVEL}, places);
        Check(none && held && done && !waits(goals, ErrandPurpose::BagsFull, NOW + BLOCK + 1) &&
                  waits(goals, ErrandPurpose::Training, NOW + BLOCK + 1),
              "PR3: a stop that served one of two needs clears the one and books the other (mutant: one answer for the "
              "stop)");
        Check(places.size() == 2 && places[0].Kind == ErrandKind::Sell && places[1].Entry == ENTRY + 1,
              "PR3: the group does not count the held need at that place, the served one and another trainer it does");
        // The book: a second empty stop in a row waits twice as long, a gain ends the count
        Check(waits(goals, ErrandPurpose::Training, NOW + 3 * BLOCK - 1) &&
                  !waits(goals, ErrandPurpose::Training, NOW + 3 * BLOCK),
              "PR3: two empty stops wait 10, then 20 minutes");
        ErrandFacts lesson;
        lesson.Note(ErrandPurpose::Training);
        inGroup(goals, BOTH, lesson, NOW + 3 * BLOCK);
        Check(!waits(goals, ErrandPurpose::Training, NOW + 3 * BLOCK + 1), "PR3: a gain clears the need's entry");
    }

    // The trainer stands under an entry of its own; an errand alone names the lesson's trainer, not that creature
    {
        constexpr std::uint32_t TRAINER_KEY = 911;
        constexpr std::uint16_t LESSONS = Goals::ErrandBit(ErrandKind::Train) | Goals::ErrandBit(ErrandKind::Ride);
        bool both = true;
        for (ErrandPurpose const purpose : {ErrandPurpose::Training, ErrandPurpose::Riding})
        {
            Active errand = errandFor(purpose);
            errand.target = TRAINER_KEY;
            BotGoals member;
            inGroup(member, LESSONS, {}, NOW, TRAINER_KEY);
            BotGoals bot;
            inGroup(bot, LESSONS, {}, 1, TRAINER_KEY);
            bot.failures.entries.clear();
            bot.slot.Set(Active{errand});
            bot.facts = {};
            NoteInterludeEnd(bot, Goals::GoalKind::Errand, Outcome::Finished, {NOW, LEVEL});
            std::vector<WorldTravel::WantedService> places = {
                {purpose == ErrandPurpose::Training ? ErrandKind::Train : ErrandKind::Ride, {}, ENTRY}};
            DropWaitingServices(bot, {NOW + 1, LEVEL}, places);
            both = both && WaitsFor(member, errand, NOW + 1, LEVEL) && places.empty();
        }
        Check(both,
              "PR3: a lesson missed with the group holds the errand alone for it, and the other way round "
              "(mutant: the service's entry is the key)");
    }

    // A trip taken over after its sale is given again: the sale still counts, a new order's facts start empty
    {
        QuestOrder order;
        order.word = QuestOrderWord::Way;
        order.stop = QuestStopKind::Service;
        order.serviceEntry = ENTRY;
        order.services = Goals::ErrandBit(ErrandKind::Sell);
        BotGoals goals;
        SetRunning(goals, order);
        BeginServiceFacts(goals);
        goals.facts.Note(ErrandPurpose::BagsFull);
        NoteOrderLeft(goals, order, Outcome::Interrupted, {});
        BeginServiceFacts(goals);
        bool const kept = ServiceGave(order.services, goals.facts);
        NoteOrderBegun(goals);
        BeginServiceFacts(goals);
        bool const fresh = !ServiceGave(order.services, goals.facts);
        QuestOrder work;
        work.node = 5;
        SetRunning(goals, work);
        goals.facts.Note(ErrandPurpose::BagsFull);
        NoteOrderLeft(goals, work, Outcome::Interrupted, {});
        BeginServiceFacts(goals);
        Check(kept && fresh && !ServiceGave(order.services, goals.facts),
              "PR3: a service trip given again after a take-over keeps what it got, no other order's (mutant: every "
              "start empties the facts)");
    }

    // A lesson the bot could not pay gave nothing; the purse that pays it ends the pause, for the member too
    {
        constexpr std::uint64_t PURSE = 800;
        ErrandFacts poor;
        poor.lessonGold = PURSE;
        BotGoals bot;
        alone(bot, ErrandPurpose::Training, poor, NOW, PURSE - 1);
        BotGoals member;
        inGroup(member, Goals::ErrandBit(ErrandKind::Train), poor, NOW);
        bool right = true;
        for (BotGoals const* goals : {&bot, &member})
            right = right && waits(*goals, ErrandPurpose::Training, NOW + 1, PURSE - 1) &&
                    !waits(*goals, ErrandPurpose::Training, NOW + 1, PURSE);
        Check(right, "PR3: new gold ends the pause of a lesson the purse did not pay (mutant: no price)");
    }
}

int main()
{
    OnlyQuest();
    ErrandPurposeWords();
    SessionKeepsLaps();
    CraftTripMemory();
    StopThatGaveNothing();
    QuestingMember();
    NoOptionHome();
    StoneRefusedRetry();
    SquareKeys();
    RouteRules();
    RouteSwitch();
    HeldAsk();
    StartWaits();
    ShareWaits();
    EndingRule();
    PlanGivesNoOrderAgain();
    JoinEndsTrip();
    CompanyWish();
    OrderToItsEnd();
    FarRoute();
    MemberFarStop();
    FarStopArrival();
    GroupTripEnds();
    FarStops();
    FarTripHolds();
    SeenEmpty();
    DangerMemory();
    DangerEntries();
    CreatureReplays();
    CompanyMarks();
    DangerSpanLapse();
    DangerPredicate();
    HealFirst();
    SetAside();
    RouteInPlace();
    RouteNoLoop();
    GrindRules();
    KindEnds();
    // The pinned table of who the planner leads (questing WQ6e, WQ.39): every bot that keeps its possessions and
    // whose planner no test holds, whatever its guid. A bot that keeps none or whose planner a test holds keeps
    // upstream's pick; a bot the planner leads never gets upstream's pick from the idle step
    {
        std::size_t rows = 0;
        std::size_t wrong = 0;
        for (bool const keeps : {true, false})
            for (bool const held : {true, false})
                for (std::uint64_t const guid : {0ull, 10ull, 1230ull, 1ull, 15ull, 1239ull})
                {
                    bool const led = Owns(keeps, !held);
                    ++rows;
                    if (led == (keeps && !held))
                        continue;
                    ++wrong;
                    std::printf("info: pinned row keeps %d held %d guid %llu: led %d\n", keeps, held,
                                static_cast<unsigned long long>(guid), led);
                }
        Check(rows == 24 && wrong == 0,
              "pinned: the planner leads exactly a bot that keeps its possessions and whose planner no test holds; "
              "the guid changes no row (mutant: guid % 10 back in Owns)");
        std::size_t inputs = 0;
        std::size_t upstream = 0;
        std::uint32_t const waits[] = {0, PLAN_WAIT_MS - 1, PLAN_WAIT_MS};
        for (std::uint32_t bits = 0; bits < 32; ++bits)
            for (std::uint32_t const wait : waits)
            {
                IdleInput in;
                in.ready = (bits & 1) != 0;
                in.freshPlan = (bits & 2) != 0;
                in.jobComing = (bits & 4) != 0;
                in.lastRejected = (bits & 8) != 0;
                in.lastFailed = (bits & 16) != 0;
                in.idleForMs = wait;
                IdleDecision const decision = DecideIdle(in);
                bool const ours = decision.action == IdleAction::Apply || decision.action == IdleAction::Wait ||
                                  (decision.action == IdleAction::Fallback && decision.reason != Fallback::None);
                ++inputs;
                upstream += !ours;
            }
        Check(inputs == 96 && upstream == 0,
              "pinned: the idle step of a led bot gives Apply, Wait or a fallback with its reason over all its inputs, "
              "never upstream's pick");
    }

    // Precedence: an external goal outranks the planner's until done or cancelled
    {
        Slot slot;
        Check(slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner)), "the planner sets an empty slot");
        Check(slot.Set(GoalOf(Goals::GoalKind::Grind, 2, Source::Planner)), "the planner replaces its own goal");
        Check(slot.Set(GoalOf(Goals::GoalKind::TravelElsewhere, 3, Source::Bridge)), "the bridge replaces the planner");
        Check(!slot.Set(GoalOf(Goals::GoalKind::Quest, 4, Source::Planner)) && slot.Query().target == 3,
              "the planner cannot replace the bridge's goal");
        Check(slot.HasExternal(), "an external goal makes the bot busy");
        Check(!slot.Cancel(Source::Planner) && slot.Query().Is(), "the planner cannot cancel an external goal");
        Check(slot.Cancel(Source::Bridge) && !slot.Query().Is(), "cancel ends the goal");
        Check(slot.Set(GoalOf(Goals::GoalKind::Quest, 6, Source::Planner)) && !slot.HasExternal(),
              "after the cancel the planner sets again");
    }

    // Interludes: a rest during a quest goal gives the slot back to the quest
    {
        Slot slot;
        slot.Set(GoalOf(Goals::GoalKind::Quest, 7, Source::Planner));
        slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        Check(slot.End(0) && slot.Query().kind == Goals::GoalKind::Quest && slot.Query().target == 7,
              "the quest goal goes on after the rest");
        Check(!slot.End(0) && !slot.Query().Is(), "the quest goal then ends for good");
        slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        Check(!slot.End(0) && !slot.Query().Is(), "an interlude without a goal before it just ends");
        slot.Set(GoalOf(Goals::GoalKind::Quest, 8, Source::Planner));
        slot.Set(GoalOf(Goals::GoalKind::Grind, 9, Source::Planner));
        slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        Check(slot.End(0) && slot.Query().kind == Goals::GoalKind::Grind,
              "a new goal replaces the interrupted one: the grind goes on, not the quest");
        slot.Set(GoalOf(Goals::GoalKind::Errand, 0, Source::Planner));
        slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        Check(slot.End(0) && slot.Query().kind == Goals::GoalKind::Grind, "two interludes return to the goal");
    }

    // A test's release (professions WR30): ApplyConstraints ends the planner goals at a hold row turning off, so a
    // released bot's first goal is chosen after the release; a constraint change that releases nothing keeps the goal
    {
        using namespace TestConstraints;
        auto const apply = [](BotGoals& goals, Set before, Set after)
        { return Releases(before, after) && Release(goals); };
        // The control: WR20c-3's old rule (a quest goal under noquest only) leaves every other kind standing
        auto const questOnly = [](BotGoals& goals, Set, Set after)
        {
            if (QuestChoicesAllowed(after) || !goals.slot.Holds(Goals::GoalKind::Quest))
                return false;
            return goals.slot.Cancel(Source::Planner);
        };
        auto const endsEveryKind = [](auto const& rule)
        {
            int ended = 0;
            int kinds = 0;
            for (std::size_t k = 1; k < static_cast<std::size_t>(Goals::GoalKind::Count); ++k)
            {
                BotGoals goals;
                goals.slot.Set(GoalOf(static_cast<Goals::GoalKind>(k), 7, Source::Planner));
                goals.run.running = true;
                ++kinds;
                if (rule(goals, HOLD, Next(HOLD, 0, HOLD & ~NOQUEST)) && !goals.slot.Query().Is() &&
                    !goals.run.running && !Stalls(goals))
                    ++ended;
            }
            return ended == kinds;
        };
        Check(endsEveryKind(apply), "a release ends the held goal of every kind, with its run and without a stall");
        Check(!endsEveryKind(questOnly), "control: the quest-only rule leaves the other kinds standing (caught)");

        BotGoals goals;
        goals.slot.Set(GoalOf(Goals::GoalKind::Quest, 8, Source::Planner));
        goals.slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        Check(apply(goals, HOLD, NOQUEST) && !goals.slot.End(0) && !goals.slot.Query().Is(),
              "a quest goal under a kept noquest ends, also behind an interlude (WR20c-3's case)");
        BotGoals routed;
        routed.slot.Set(Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON));
        routed.slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        Check(apply(routed, HOLD, NOQUEST) && !routed.slot.End(0) && !routed.slot.Query().Is(),
              "a route goal (kind quest, target route) under a kept noquest ends too, behind an interlude (WQL5b)");
        goals.plan = std::make_shared<Goals::GoalPlan>();
        goals.planUsed = false;
        goals.slot.Set(GoalOf(Goals::GoalKind::MoveZone, 9, Source::Planner));
        Check(apply(goals, HOLD, PLANNER | STATUS) && goals.planUsed,
              "the plan taken before the release starts no goal after it");
        goals.slot.Set(GoalOf(Goals::GoalKind::Gather, 10, Source::Planner));
        Set const released = NOQUEST;
        Check(!apply(goals, released, Next(released, NOFIGHT, 0)) &&
                  goals.slot.Query().kind == Goals::GoalKind::Gather && !apply(goals, released, released) &&
                  goals.slot.Query().target == 10,
              "a goal chosen after the release stays at a change that releases nothing");
        BotGoals never;
        never.slot.Set(GoalOf(Goals::GoalKind::MoveZone, 11, Source::Planner));
        Check(!apply(never, 0, Next(0, 0, HOLD)) && !apply(never, NOFIGHT, 0) && never.slot.Query().target == 11,
              "a bot never held keeps its goal (a state row turning off is no release)");
        goals.slot.Set(GoalOf(Goals::GoalKind::Quest, 12, Source::Bridge));
        Check(!apply(goals, HOLD, 0) && goals.slot.HasExternal(), "the bridge's quest order stays at a release");

        // A start refused before the hold left only its block: nothing in the slot, so Release ends no goal
        BotGoals refused;
        StallGoal(refused, 13, 0, 0);
        bool const blocked = !MayStart(refused, 13);
        Check(blocked && !Release(refused) && MayStart(refused, 13),
              "a release with an empty slot clears the book, so the refused start may start");

        Goals::Ranked empty;
        empty.ok = true;
        std::vector<GoalLog::Row> const rows = GoalLog::Rows(empty);
        Check(rows.size() == 1 && rows[0].choice == "none:0" && rows[0].reason == "no_options",
              "an empty plan gives one goal row, none with no_options");
    }

    // The gain rule (professions WR20c): a gather or money goal that took items or copper made progress without XP;
    // the same gain is none for a grind or a quest goal, and no gain stalls a gather goal
    {
        auto const stalls = [](Goals::GoalKind kind, std::uint64_t gain)
        {
            BotGoals goals;
            goals.run = {77, 5, 100, XpIsProgress(kind), true, false, kind};
            goals.run.startGain = 10;
            goals.run.gainCounts = GainIsProgress(kind);
            GoalApply::EndRun(goals, 5, 100, 0, 0, gain);
            return (Stalls(goals) != 0);
        };
        Check(!stalls(Goals::GoalKind::Gather, 11) && !stalls(Goals::GoalKind::Money, 11),
              "a gather or money goal that gained items or copper made progress");
        Check(stalls(Goals::GoalKind::Gather, 10) && stalls(Goals::GoalKind::Money, 9),
              "a gather or money goal without a gain stalls (mutant: any end is progress)");
        Check(stalls(Goals::GoalKind::Grind, 11) && stalls(Goals::GoalKind::Quest, 11),
              "a grind or quest goal's gain is no progress (mutant: gain counts for every kind)");
    }

    // The idle step
    {
        IdleInput in;
        in.ready = false;
        in.freshPlan = true;
        Check(DecideIdle(in).reason == Fallback::NotReady, "indexes not ready: fallback_not_ready");
        in.ready = true;
        Check(DecideIdle(in).action == IdleAction::Apply, "a fresh plan is applied");
        in.freshPlan = false;
        in.jobComing = true;
        in.idleForMs = PLAN_WAIT_MS - 1;
        Check(DecideIdle(in).action == IdleAction::Wait, "a coming plan is waited for");
        in.idleForMs = PLAN_WAIT_MS;
        Check(DecideIdle(in).reason == Fallback::Late, "the wait is bounded: fallback_late");
        in.jobComing = false;
        Check(DecideIdle(in).reason == Fallback::NoOption,
              "no plan and none coming: fallback_no_option (WT63e: fallback_no_plan is written no more)");
        in.lastRejected = true;
        Check(DecideIdle(in).reason == Fallback::Rejected, "a rejected answer: fallback_rejected");
        in.lastRejected = false;
        in.lastFailed = true;
        Check(DecideIdle(in).reason == Fallback::Failed, "a failed or lost job: fallback_failed at once");
        in.jobComing = true;
        in.idleForMs = 0;
        Check(DecideIdle(in).action == IdleAction::Wait, "a new job coming after a failure is waited for");
        in.jobComing = false;
        in.lastFailed = false;
        Check(std::string(FallbackWord(Fallback::None)) == "weights" &&
                  std::string(FallbackWord(Fallback::Failed)) == "fallback_failed",
              "the reason words");
    }

    // WT63e: the planner bot's fallback (3.19 (5)): its words, its list and its length
    {
        std::string words;
        for (std::size_t i = 0; i <= static_cast<std::size_t>(Fallback::Count); ++i)
            words += std::string(FallbackWord(static_cast<Fallback>(i))) + " ";
        Check(words ==
                  "weights fallback_not_ready fallback_failed fallback_late fallback_rejected fallback_no_option "
                  "fallback_cannot_start fallback_stalled fallback_no_option_stuck weights ",
              "every reason word, the new ones appended (WT63e three, WN4 one), out of range weights; fallback_no_plan "
              "gone");
        Check(NotStartedReason(0, false) == Fallback::NoOption && NotStartedReason(0, true) == Fallback::NoOption &&
                  NotStartedReason(3, false) == Fallback::CannotStart && NotStartedReason(3, true) == Fallback::Stalled,
              "a plan that started nothing: no option, none could start, every startable one stalled");
        using namespace StatusEnd;
        std::vector<std::uint32_t> const narrow = IdleList(true, false);
        std::vector<std::uint32_t> const full = IdleList(false, false);
        auto const has = [](std::vector<std::uint32_t> const& list, std::uint32_t status)
        { return std::find(list.begin(), list.end(), status) != list.end(); };
        Check(narrow.size() == 3 && has(narrow, STATUS_WANDER_RANDOM) && has(narrow, STATUS_WANDER_NPC) &&
                  has(narrow, STATUS_REST),
              "the planner bot's fallback list: wander random, wander npc, rest");
        bool never = true;
        for (std::uint32_t status : {STATUS_TRAVEL_FLIGHT, STATUS_OUTDOOR_PVP, STATUS_GO_GRIND, STATUS_GO_CAMP,
                                     STATUS_DO_QUEST, STATUS_DO_GATHER, STATUS_TRAVEL, STATUS_ERRANDS})
            never = never && !has(narrow, status) && !FallbackStatus(status);
        Check(never, "the fallback never flies, takes outdoor PvP, a grind or camp walk, a quest or a gather");
        Check(full.size() == 7 && has(full, STATUS_TRAVEL_FLIGHT) && !has(full, STATUS_OUTDOOR_PVP) &&
                  has(full, STATUS_GO_GRIND) && has(full, STATUS_GO_CAMP) && !has(full, STATUS_DO_QUEST) &&
                  has(full, STATUS_DO_GATHER) && has(full, STATUS_REST),
              "the weighted pick (a bot that keeps no possessions, a held planner) keeps upstream's list but outdoor "
              "PvP and quests");
        bool same = true;
        for (std::uint32_t status = 0; status < STATUS_COUNT; ++status)
            same = same && FallbackStatus(status) == has(narrow, status);
        Check(same, "FallbackStatus is the list");

        // its length: a goal-less fallback status of the list ends at FALLBACK_STATUS_MS, no other goal-less one
        Check(FALLBACK_STATUS_MS > PLAN_WAIT_MS && FALLBACK_STATUS_MS < 5 * 60000,
              "the fallback is short: longer than the wait for a plan, shorter than upstream's wander timers");
        auto const fallback = [](std::uint32_t status, std::uint32_t statusMs)
        {
            PlannedFacts in;
            in.status = status;
            in.owns = true;
            in.inFallback = true;
            in.statusMs = statusMs;
            return in;
        };
        bool length = true;
        for (std::uint32_t status : narrow)
        {
            PlannedAnswer const before = PlannedEnd(Active{}, fallback(status, FALLBACK_STATUS_MS - 1));
            PlannedAnswer const at = PlannedEnd(Active{}, fallback(status, FALLBACK_STATUS_MS));
            length = length && before.planned && !before.ends && at.planned && at.ends &&
                     at.outcome == Outcome::TimedOut && at.word && std::string(at.word) == "fallback_time";
        }
        Check(length, "each status of the list ends timed out, fallback_time, at its length (not upstream's timer)");
        PlannedFacts noFallback = fallback(STATUS_WANDER_NPC, FALLBACK_STATUS_MS);
        noFallback.inFallback = false;
        PlannedFacts notLed = fallback(STATUS_WANDER_RANDOM, FALLBACK_STATUS_MS);
        notLed.owns = false;
        PlannedFacts sick = fallback(STATUS_REST, FALLBACK_STATUS_MS);
        sick.sick = true;
        Check(!PlannedEnd(Active{}, noFallback).planned && !PlannedEnd(Active{}, notLed).planned &&
                  !PlannedEnd(Active{}, sick).planned &&
                  !PlannedEnd(Active{}, fallback(STATUS_TRAVEL_FLIGHT, FALLBACK_STATUS_MS)).planned &&
                  !PlannedEnd(Active{}, fallback(STATUS_DO_QUEST, FALLBACK_STATUS_MS)).planned,
              "no other goal-less status ends by the fallback's length: a sickness rest, a command, a test's order, "
              "a bot that keeps no possessions or whose planner a test holds, a status off the list keep their "
              "timers");
        Active quest = GoalOf(Goals::GoalKind::Quest, 1, Source::Planner);
        Check(!PlannedEnd(quest, fallback(STATUS_WANDER_NPC, FALLBACK_STATUS_MS)).planned,
              "a status with a goal is no fallback's (mutant: a goal's wander ends at the fallback's length)");

        // NR3: a sick bot's stone in (the errand sick_hearth, its cast in a rest) arrives at the bind, is overrun when
        // the cast never took it there, and runs on until then; a sick bot's other errand has no planned end
        Active hearth = GoalOf(Goals::GoalKind::Errand, 0, Source::Planner);
        hearth.SetErrand(Goals::ErrandPurpose::SickHearth);
        hearth.minutes = 1.0f;
        hearth.startedMs = 1000;
        PlannedFacts cast;
        cast.status = STATUS_REST;
        cast.owns = true;
        cast.sick = true;
        cast.nowMs = 1000 + 30000;
        PlannedAnswer const casting = PlannedEnd(hearth, cast);
        PlannedFacts home = cast;
        home.atBind = true;
        PlannedAnswer const arrived = PlannedEnd(hearth, home);
        PlannedFacts late = cast;
        late.nowMs = 1000 + static_cast<std::uint32_t>(ORDER_OVERRUN_FACTOR * 60000.0f);
        PlannedAnswer const overrun = PlannedEnd(hearth, late);
        Active errand = hearth;
        errand.SetErrand(Goals::ErrandPurpose::Repair);
        Check(casting.planned && !casting.ends && arrived.ends && arrived.outcome == StatusEnd::Outcome::Arrived &&
                  std::string(arrived.word) == "hearth_bind" && overrun.ends &&
                  overrun.outcome == StatusEnd::Outcome::TimedOut && !PlannedEnd(errand, home).planned,
              "NR3: the sick hearth's rest ends at the bind (mutant: it rests until the sickness ends)");
    }

    // CN.87: a bot whose errand trips fall through at every start (not here, changed) asks a bounded number of plans.
    // OnIdle's answer as PlannerService composes the pure steps, over random plans: the options' results are drawn, a
    // plan comes one step after it was asked, and the fallback asks by its own clock (a step here)
    {
        struct Seen
        {
            std::size_t plans{0};      // asked by a trip that fell through
            std::size_t mostInRow{0};  // between two starts
            std::size_t fallbacks{0};  // plans that ended in the fallback
            std::size_t failures{0};   // booked against an errand
            std::size_t waits{0};
            std::size_t begun{0};
        };
        enum class Wrong : std::uint8_t
        {
            None,
            Unbounded,  // every trip that falls through asks a plan
            Booked      // one is a refused start
        };
        auto const play = [](std::uint32_t seed, int startsPercent, Wrong wrong)
        {
            std::mt19937 rng(seed);
            auto const chance = [&rng](int percent) { return static_cast<int>(rng() % 100) < percent; };
            Seen seen;
            BotGoals goals;
            std::size_t row = 0;
            for (std::size_t plan = 0; plan < 400; ++plan)
            {
                bool asked = false;
                bool started = false;
                std::size_t const options = 1 + rng() % 3;
                for (std::size_t option = 0; option < options && !started && !asked; ++option)
                {
                    bool const begins = chance(startsPercent);
                    bool const errand = option == 0 || chance(50);
                    Active goal;
                    goal.kind = errand ? Goals::GoalKind::Errand : Goals::GoalKind::Grind;
                    goal.target = 7;
                    if (errand)
                        goal.SetErrand(Goals::ErrandPurpose::Repair);
                    goals.notStarted = {Refusal::Start, Executor::Errand, std::nullopt};
                    StartResult result = StartActive(goals, goal.kind, Executor::Errand, {7, 1, 0, false},
                                                     [&]
                                                     {
                                                         if (!begins && errand)
                                                             goals.notStarted.trip = chance(50) ? StartResult::NotHere
                                                                                                : StartResult::Changed;
                                                         return begins;
                                                     });
                    if (wrong == Wrong::Booked && TripFellThrough(result))
                        result = StartResult::Refused;
                    if (errand && result == StartResult::Refused)
                    {
                        NoteRefused(goals, goal, {plan * 1000, 10});
                        ++seen.failures;
                    }
                    started = result == StartResult::Started;
                    asked = wrong == Wrong::Unbounded ? TripFellThrough(result) : TripAsksPlan(goals, result);
                }
                row = started ? 0 : row + asked;
                seen.plans += asked;
                seen.waits += asked;
                seen.begun += started;
                seen.fallbacks += !started && !asked;
                seen.mostInRow = std::max(seen.mostInRow, row);
            }
            return seen;
        };
        std::size_t most = 0;
        std::size_t failures = 0;
        std::size_t over = 0;
        std::size_t asked = 0;
        for (std::uint32_t seed = 1; seed <= 500; ++seed)
        {
            Seen const seen = play(seed, static_cast<int>(seed % 5) * 20, Wrong::None);
            most = std::max(most, seen.mostInRow);
            failures += seen.failures;
            asked += seen.plans;
            over += seen.plans > seen.begun + 1;  // one plan for each thing begun, and one at first
        }
        Seen const never = play(3, 0, Wrong::None);
        std::printf("info: trips that fell through: %zu plans asked, at most %zu in a row, %zu bots over the bound\n",
                    asked, most, over);
        Check(asked && most == 1 && !failures && !over && never.plans == 1 && never.fallbacks == 399,
              "a trip that falls through asks one plan before something starts, then the next option or the fallback "
              "follows, and none is a failed errand");
        Check(play(3, 0, Wrong::Unbounded).mostInRow > 1 && play(3, 0, Wrong::Booked).failures > 0,
              "the search refuses a start that asks without a bound and one booked as a failure");
        BotGoals later;
        later.checkpoint = later.strengthDue = true;
        DueMoments const due = MomentsDue(later);
        SpendMoments(later);
        later.strengthDue = false;
        GiveBackMoments(later, due);
        Check(later.checkpoint && later.strengthDue && !later.sessionDue && !later.stall,
              "the plan asked anew decides with the moments the first one did not use");
        Check(
            std::string(NotStartedWord(StartResult::NotHere, Goals::GoalKind::Errand, Refusal::Start)) == "not_here" &&
                std::string(NotStartedWord(StartResult::Changed, Goals::GoalKind::Errand, Refusal::Start)) == "changed",
            "a trip that fell through is told by its word");
    }

    // WN4: the no-option loop's bound (WN3's G3: rest, ask, rank nothing, rest again, all night at one spot). OnIdle's
    // answer as PlannerService composes the pure steps: DecideIdle; an applied plan starts (StartActive) or names why
    // not (NotStartedReason); BoundNoOption. Searched, first one answer from every idle input at every count, then
    // every sequence of NO_OPTION_BOUND answers of eleven kinds from every count
    {
        using namespace StatusEnd;
        enum class Applied : std::uint8_t
        {
            Started,
            Interlude,
            NoOptions,
            CannotStart,
            Stalled,
            Count
        };
        struct Answer
        {
            IdleAction action{IdleAction::Fallback};
            Fallback reason{Fallback::None};
            bool started{false};
        };
        auto const answer = [](BotGoals& goals, IdleInput const& in, Applied applied)
        {
            IdleDecision const decision = DecideIdle(in);
            if (decision.action == IdleAction::Wait)
                return Answer{decision.action, Fallback::None, false};
            Fallback reason = decision.reason;
            if (decision.action == IdleAction::Apply)
            {
                if (applied == Applied::Started || applied == Applied::Interlude)
                {
                    Goals::GoalKind const kind =
                        applied == Applied::Started ? Goals::GoalKind::Grind : Goals::GoalKind::SickWait;
                    bool const started = StartActive(goals, kind, Executor::Grind, {7, 1, 0, false},
                                                     [] { return true; }) == StartResult::Started;
                    return Answer{IdleAction::Apply, Fallback::None, started};
                }
                reason = applied == Applied::NoOptions ? NotStartedReason(0, false)
                                                       : NotStartedReason(3, applied == Applied::Stalled);
            }
            return Answer{IdleAction::Fallback, BoundNoOption(goals, reason), false};
        };
        std::vector<std::uint32_t> const moving = IdleList(true, true);
        bool movingList = !moving.empty();
        for (std::uint32_t const status : moving)
            movingList = movingList && status != STATUS_REST && FallbackStatus(status);
        Check(movingList && moving.size() == 2 && IdleList(false, true).size() == 7,
              "past the bound the fallback list leaves out rest, keeps wander random and npc (each ends at the "
              "fallback's length); the weighted list is unchanged");
        // The questing test's setting (questing WQ37): a planner bot's fallback is a rest, past the bound too; the
        // weighted pick (a bot whose planner a test holds, or that keeps no possessions) is unchanged
        std::vector<std::uint32_t> const restOnly = {STATUS_REST};
        Check(IdleList(true, false, true) == restOnly && IdleList(true, true, true) == restOnly &&
                  IdleList(false, true, true).size() == 7 && IdleList(false, false, true).size() == 7,
              "questing only: the fallback list is rest alone, also past the bound; the weighted list is unchanged");
        // A live group purpose (groups and guilds WS12d): the bot waits for its party, rest alone in either list
        Check(IdleList(true, false, false, true) == restOnly && IdleList(true, true, false, true) == restOnly &&
                  IdleList(false, false, false, true) == restOnly && IdleList(false, true, true, true) == restOnly,
              "a live purpose: the fallback and the weighted list are rest alone, also past the bound");

        // One answer from every state: 2^5 inputs x 3 waits x counts 0..bound x 5 outcomes of an applied plan
        std::size_t states = 0;
        std::size_t bad = 0;
        std::size_t stuckSeen = 0;
        std::uint32_t const waits[] = {0, PLAN_WAIT_MS - 1, PLAN_WAIT_MS};
        for (std::uint32_t bits = 0; bits < 32; ++bits)
            for (std::uint32_t const wait : waits)
                for (std::uint8_t start = 0; start <= NO_OPTION_BOUND; ++start)
                    for (std::uint8_t a = 0; a < static_cast<std::uint8_t>(Applied::Count); ++a)
                    {
                        IdleInput in;
                        in.ready = (bits & 1) != 0;
                        in.freshPlan = (bits & 2) != 0;
                        in.jobComing = (bits & 4) != 0;
                        in.lastRejected = (bits & 8) != 0;
                        in.lastFailed = (bits & 16) != 0;
                        in.idleForMs = wait;
                        BotGoals goals;
                        goals.noOptionRun = start;
                        Answer const got = answer(goals, in, static_cast<Applied>(a));
                        std::uint8_t const after = goals.noOptionRun;
                        bool ok = true;
                        if (got.action == IdleAction::Wait)  // 1: every wait ends
                            ok = ok && in.jobComing && wait < PLAN_WAIT_MS && after == start;
                        if (Unstarted(got.reason))  // planner-4 PW1: refused and stalled count with no-option ones
                            ok = ok && start + 1 < NO_OPTION_BOUND && after == start + 1;
                        else if (got.reason == Fallback::NoOptionStuck)
                            ok = ok && start + 1 >= NO_OPTION_BOUND && after == NO_OPTION_BOUND;
                        else if (got.started)  // 3: a started goal resets the count
                            ok = ok && after == 0;
                        else
                            ok = ok && after == start;
                        stuckSeen += got.reason == Fallback::NoOptionStuck;
                        ++states;
                        bad += !ok;
                    }
        std::printf("info: WN4 one answer: %zu states, %zu at the bound, %zu counterexamples\n", states, stuckSeen,
                    bad);
        Check(states == 2880 && bad == 0 && stuckSeen > 0,
              "one answer from every idle state: no-option, refused and stalled answers count to the bound and stay "
              "there, the bound's answer is fallback_no_option_stuck, a start resets, nothing else counts");

        // 2: every sequence of NO_OPTION_BOUND answers from every count. A bot that gets no work answers
        // fallback_no_option_stuck by its NO_OPTION_BOUND-th no-option answer at the latest, and from then on every
        // no-option answer is stuck until a goal starts
        struct Kind
        {
            IdleInput in;
            Applied applied{Applied::NoOptions};
        };
        auto const kindOf =
            [](bool fresh, bool coming, std::uint32_t wait, bool rejected, bool failed, bool ready, Applied applied)
        {
            Kind kind;
            kind.in.ready = ready;
            kind.in.freshPlan = fresh;
            kind.in.jobComing = coming;
            kind.in.idleForMs = wait;
            kind.in.lastRejected = rejected;
            kind.in.lastFailed = failed;
            kind.applied = applied;
            return kind;
        };
        std::vector<Kind> const kinds = {
            kindOf(false, false, 0, false, false, true, Applied::NoOptions),            // no plan, none coming
            kindOf(true, false, 0, false, false, true, Applied::NoOptions),             // a plan that ranked nothing
            kindOf(false, true, 0, false, false, true, Applied::NoOptions),             // a wait
            kindOf(false, true, PLAN_WAIT_MS, false, false, true, Applied::NoOptions),  // late
            kindOf(false, false, 0, true, false, true, Applied::NoOptions),             // rejected
            kindOf(false, false, 0, false, true, true, Applied::NoOptions),             // failed
            kindOf(false, false, 0, false, false, false, Applied::NoOptions),           // not ready
            kindOf(true, false, 0, false, false, true, Applied::CannotStart),           // cannot start
            kindOf(true, false, 0, false, false, true, Applied::Stalled),               // stalled
            kindOf(true, false, 0, false, false, true, Applied::Started),               // a goal starts
            kindOf(true, false, 0, false, false, true, Applied::Interlude)};            // an interlude starts
        std::size_t sequences = 0;
        std::size_t badSequences = 0;
        std::size_t total = 1;
        for (std::uint8_t i = 0; i < NO_OPTION_BOUND; ++i)
            total *= kinds.size();
        for (std::uint8_t start = 0; start <= NO_OPTION_BOUND; ++start)
            for (std::size_t code = 0; code < total; ++code)
            {
                BotGoals goals;
                goals.noOptionRun = start;
                std::uint32_t counted = start;  // no-option answers in a row, as the bound should see them
                bool stuck = start >= NO_OPTION_BOUND;
                bool ok = true;
                std::size_t rest = code;
                for (std::uint8_t step = 0; step < NO_OPTION_BOUND; ++step)
                {
                    Kind const& kind = kinds[rest % kinds.size()];
                    rest /= kinds.size();
                    Answer const got = answer(goals, kind.in, kind.applied);
                    bool const noOption = Unstarted(got.reason) || got.reason == Fallback::NoOptionStuck;
                    if (got.started)
                    {
                        counted = 0;
                        stuck = false;
                    }
                    else if (noOption)
                    {
                        ++counted;
                        // within the bound: the bound-th no-option answer in a row is stuck at the latest
                        ok = ok && (got.reason == Fallback::NoOptionStuck) == (counted >= NO_OPTION_BOUND);
                        // and once stuck, stuck until a start
                        ok = ok && (!stuck || got.reason == Fallback::NoOptionStuck);
                        stuck = stuck || got.reason == Fallback::NoOptionStuck;
                    }
                    ok = ok && goals.noOptionRun == std::min<std::uint32_t>(counted, NO_OPTION_BOUND);
                }
                ++sequences;
                badSequences += !ok;
            }
        std::printf("info: WN4 sequences: %zu sequences of %u answers from counts 0..%u, %zu counterexamples\n",
                    sequences, static_cast<unsigned>(NO_OPTION_BOUND), static_cast<unsigned>(NO_OPTION_BOUND),
                    badSequences);
        Check(sequences == total * (NO_OPTION_BOUND + 1) && badSequences == 0,
              "every sequence: the bound's word comes by the bound-th unstarted answer in a row (no option, cannot "
              "start, stalled: planner-4 PW1), stays until a goal or an interlude starts; late, failed, rejected and "
              "not ready neither count nor reset");
        BotGoals fromZero;
        Fallback last = Fallback::None;
        for (std::uint8_t i = 0; i < NO_OPTION_BOUND; ++i)
            last = BoundNoOption(fromZero, Fallback::NoOption);
        Check(last == Fallback::NoOptionStuck && std::string(FallbackWord(last)) == "fallback_no_option_stuck" &&
                  BoundNoOption(fromZero, Fallback::Rejected) == Fallback::Rejected,
              "from a fresh bot the bound-th no-option answer is fallback_no_option_stuck; a rejected answer stays");
    }
    // The executors: each quest option goes to what it names
    Reach const away;
    Reach there;
    there.there = true;
    Active const campMove = Typed(Goals::GoalKind::Quest, Goals::TargetType::Camp, "class_quest", 9);
    Active const route = Typed(Goals::GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0);
    Check(ExecutorFor(route, away) == Executor::Route && ExecutorFor(route, there) == Executor::Route,
          "the plan's own route runs the route executor");
    Check(ExecutorFor(campMove, away) == Executor::Travel, "a move to a camp (a class quest's giver) travels there");
    Check(ExecutorFor(campMove, there) == Executor::None,
          "a move that is there already does not start: the next plan's route stands for that place");
    {
        // PX8c: a held step whose need no node holds is worked by its own goal once the bot is there
        Active const step = Typed(Goals::GoalKind::Quest, Goals::TargetType::Step, "class_quest", 1689);
        Active const camp = Typed(Goals::GoalKind::Quest, Goals::TargetType::Camp, "class_quest", 1689);
        Goals::GoalPlan plan;
        plan.route.unreached = {{1513, 0, 1}, {1689, 0, 1}, {1689, ORDER_HAND_IN, 1}};
        auto const at = [&plan](Active const& goal, Reach reach)
        {
            reach.unplaced = !UnplacedNeeds(&plan, goal).empty();
            return ExecutorFor(goal, reach);
        };
        std::vector<QuestOrderNeed> const needs = UnplacedNeeds(&plan, step);
        Check(needs.size() == 2 && needs[0] == QuestOrderNeed{1689, 0} &&
                  needs[1] == QuestOrderNeed{1689, ORDER_HAND_IN} && UnplacedNeeds(nullptr, step).empty(),
              "a held step's unplaced needs are its own quest's, a hand-in too (mutant: every quest's)");
        Check(at(step, there) == Executor::Step, "a held step no node holds is worked at its place (mutant: None)");
        Check(at(step, away) == Executor::Travel,
              "away from its place it travels there first (mutant: the order from anywhere)");
        Check(at(camp, there) == Executor::None,
              "a move to a giver's camp is as before (mutant: the flag without the target type)");
        plan.route.unreached = {{1513, 0, 1}};
        Check(at(step, there) == Executor::None, "a step a node holds is the route's (mutant: every step there)");
    }
    Check(ExecutorFor(Typed(Goals::GoalKind::Money, Goals::TargetType::Node, "gold"), away) == Executor::Gather &&
              ExecutorFor(Typed(Goals::GoalKind::Money, Goals::TargetType::Spot, "gold"), away) == Executor::Grind,
          "money: gather at a node, grind at a spot");
    Active const zoneMove = Typed(Goals::GoalKind::MoveZone, Goals::TargetType::Camp, "next_zone");
    Active const elsewhere = Typed(Goals::GoalKind::TravelElsewhere, Goals::TargetType::Default, "x");
    Check(ExecutorFor(zoneMove, away) == Executor::Travel && ExecutorFor(elsewhere, away) == Executor::Travel,
          "moves to another zone travel by route");
    Check(ExecutorFor(Typed(Goals::GoalKind::Errand, Goals::TargetType::Default, "x"), away) == Executor::Errand &&
              ExecutorFor(Typed(Goals::GoalKind::BuyBag, Goals::TargetType::Default, "x"), away) == Executor::Errand &&
              ExecutorFor(Typed(Goals::GoalKind::Hearth, Goals::TargetType::Default, "x"), away) == Executor::Bind,
          "errands and bags start through the errand entry, a hearth through the bind entry (WT63d)");

    {
        // The bag capacity edge (WT63c): the first look records, a change is a changed situation, the same is none
        {
            BotGoals seen;
            bool const firstLook = BagSlotsChanged(seen, 16);
            bool const same = BagSlotsChanged(seen, 16);
            bool const grown = BagSlotsChanged(seen, 40);
            bool const lost = BagSlotsChanged(seen, 16);
            Check(!firstLook && !same && grown && lost && seen.bagSlotsSeen == 16,
                  "the bag capacity's change only is an edge (mutant: every look, or never)");
        }

        // NR3: recover's hand-over of a sick bot is an edge only where it turns open; a healthy look closes it, so the
        // next death's hand-over is an edge again
        {
            BotGoals seen;
            bool const closed = SickOpenChanged(seen, false);
            bool const opened = SickOpenChanged(seen, true);
            bool const still = SickOpenChanged(seen, true);
            bool const healthy = SickOpenChanged(seen, false);
            bool const again = SickOpenChanged(seen, true);
            Check(!closed && opened && !still && !healthy && again,
                  "NR3: the sick hand-over is told the planner once per opening (mutant: every check, or once ever)");
        }

        // A new plan is taken; a new goal starts its run anew
        BotGoals goals;
        auto const shared = std::make_shared<Goals::GoalPlan>();
        TakePlan(goals, shared, 1000);
        BeginRun(goals, 40, 5);
        TakePlan(goals, shared, 6000);
        Check(goals.planMs == 6000 && !goals.planUsed, "the new plan is taken");
        BeginRun(goals, 41, 5);
        Check(goals.run.startLog == 5 && goals.run.key == 41 && goals.run.running, "a new goal starts its run anew");
    }

    // The stall rule: a goal that ended without progress does not start again under its key while the log, level and
    // quest items stay the same
    {
        std::vector<QuestSlot> log(2);
        log[0].quest = 201;
        log[1].quest = 302;
        log[1].state = 1;
        std::vector<std::uint16_t> const items(12, 0);
        std::uint64_t const before = LogSignature(log, 10, items);
        Check(before == LogSignature(log, 10, items), "the same log and level: the same signature");
        std::vector<QuestSlot> counted = log;
        counted[0].counters[1] = 3;
        std::vector<QuestSlot> taken = log;
        taken.push_back({});
        taken.back().quest = 205;
        Check(LogSignature(counted, 10, items) != before && LogSignature(taken, 10, items) != before &&
                  LogSignature(log, 11, items) != before,
              "an objective counted, a quest taken or a level gained changes it");
        std::vector<std::uint16_t> collected = items;
        collected[7] = 1;
        Check(LogSignature(log, 10, collected) != before,
              "a quest item collected changes it (mutant: level and slots only); XP is no input, kills lift nothing");

        BotGoals goals;
        Check(MayStart(goals, 40), "no stall yet: the goal runs");
        BeginRun(goals, 40, before);
        EndRun(goals, before);
        Check(!goals.run.running && !MayStart(goals, 40), "the goal stalled: it does not run again");
        EndRun(goals, LogSignature(counted, 10, items));
        Check(!MayStart(goals, 40), "a goal whose run already ended marks and lifts nothing");
        // Two goals that leave the log as it was: each runs once, then both stay stalled
        Check(MayStart(goals, 41), "the next goal runs once");
        BeginRun(goals, 41, before);
        EndRun(goals, before);
        Check(!MayStart(goals, 41) && !MayStart(goals, 40),
              "back at the first goal both stay stalled (mutant: one stall entry, the bot bounces between them)");
        BeginRun(goals, 40, before);
        EndRun(goals, LogSignature(counted, 10, items));
        Check(MayStart(goals, 40) && !MayStart(goals, 41), "a goal that made progress lifts its own stall only (D1)");
    }

    // Change 2 (consolidation CS14e): the status core tells the run why its status ended (NoteStatusEnd). An end the
    // goal did not cause leaves its run unjudged; an end by itself is judged by the log as before
    {
        using StatusEnd::Outcome;
        constexpr std::uint64_t KEY = 50;
        constexpr std::uint64_t LOG = 7;
        auto const begun = [](bool xpCounts = false)
        {
            BotGoals goals;
            BeginRun(goals, KEY, LOG, 100, xpCounts);
            return goals;
        };
        // The run ends with the log unchanged (and the given XP): does its key stall?
        auto const stalls = [](BotGoals& goals, std::uint64_t xp = 100)
        {
            EndRun(goals, LOG, xp);
            return !goals.run.running && !MayStart(goals, KEY);
        };
        auto const endedBy = [&begun, &stalls](Outcome outcome)
        {
            BotGoals goals = begun();
            NoteStatusEnd(goals, outcome, true);
            return stalls(goals);
        };
        Check(!endedBy(Outcome::Interrupted), "ended from outside, the goal is not stalled: a planner switch");
        Check(!endedBy(Outcome::Ordered), "ended from outside, the goal is not stalled: a hold");
        Check(!endedBy(Outcome::Ordered), "ended from outside, the goal is not stalled: a pause");
        Check(!endedBy(Outcome::Ordered), "ended from outside, the goal is not stalled: an order");
        Check(!endedBy(Outcome::Sick), "ended from outside, the goal is not stalled: sickness");
        Check(endedBy(Outcome::Arrived) && endedBy(Outcome::Finished) && endedBy(Outcome::TimedOut) &&
                  endedBy(Outcome::Stuck) && endedBy(Outcome::Abandoned),
              "arrived, finished, timeout, stuck, abandoned with the log unchanged: stalled as before");
        {
            BotGoals goals = begun();
            NoteStatusEnd(goals, Outcome::Interrupted, true);
            NoteStatusEnd(goals, Outcome::Finished, true);
            Check(!stalls(goals), "the interrupter's own end does not judge the goal (the mark is sticky)");
        }
        {
            BotGoals goals = begun();
            NoteStatusEnd(goals, Outcome::Ordered, true);
            ContinueRun(goals);
            NoteStatusEnd(goals, Outcome::Finished, true);
            Check(stalls(goals), "interrupted, resumed, then ended by itself: stalled (mutant: the mark never clears)");
        }
        {
            BotGoals goals = begun(true);
            NoteStatusEnd(goals, Outcome::Arrived, true);
            NoteStatusEnd(goals, Outcome::TimedOut, true);
            Check(stalls(goals), "go grind arrived, then the wander timed out without XP: stalled as before");
            goals = begun(true);
            NoteStatusEnd(goals, Outcome::Arrived, true);
            NoteStatusEnd(goals, Outcome::TimedOut, true);
            Check(!stalls(goals, 101), "the same chain with XP gained: progress, no stall");
        }
        {
            BotGoals goals = begun();
            EndRun(goals, LOG);
            BeginRun(goals, KEY + 1, LOG);
            NoteStatusEnd(goals, Outcome::Interrupted, true);
            EndRun(goals, LOG + 1);
            Check(!MayStart(goals, KEY) && MayStart(goals, KEY + 1),
                  "an outside end with a changed log stalls nothing and lifts no other goal's stall");
            NoteStatusEnd(goals, Outcome::Interrupted, true);
            Check(!goals.run.outside, "an end while no run runs marks nothing");
            BeginRun(goals, KEY, LOG);
            goals.idleSinceMs = 5;
            goals.waitCounted = true;
            NoteStatusEnd(goals, Outcome::Finished, false);
            Check(goals.idleSinceMs == 5 && goals.waitCounted && !goals.run.outside,
                  "a judged end to a next status keeps the wait as it was");
            NoteStatusEnd(goals, Outcome::Finished, true);
            Check(goals.idleSinceMs == 0 && !goals.waitCounted, "an end to idle ends a wait for a plan");
        }
        // A start that replaces the goal's status (CS14f): an errand or inn start ends it as Interrupted, a sick start
        // as Sick, both to a next status: the run is marked, the wait stays as it was
        for (Outcome const outcome : {Outcome::Interrupted, Outcome::Sick})
        {
            BotGoals goals = begun();
            goals.idleSinceMs = 5;
            goals.waitCounted = true;
            NoteStatusEnd(goals, outcome, false);
            bool const sick = outcome == Outcome::Sick;
            Check(goals.run.outside && goals.idleSinceMs == 5 && goals.waitCounted,
                  sick ? "a sick start over the goal's status marks the run and keeps the wait"
                       : "an errand start over the goal's status marks the run and keeps the wait");
            NoteStatusEnd(goals, Outcome::Finished, true);
            Check(!stalls(goals), sick ? "the rest's own end then does not stall the goal"
                                       : "the errand trip's own end then does not stall the goal");
        }
    }

    // Keys: one per goal and executor
    {
        Active const step = Typed(Goals::GoalKind::Quest, Goals::TargetType::Step, "class_quest", 102);
        Active const otherStep = Typed(Goals::GoalKind::Quest, Goals::TargetType::Step, "class_quest", 103);
        Active const sameTargetMove = Typed(Goals::GoalKind::Quest, Goals::TargetType::Camp, "class_quest", 102);
        Active const grind = Typed(Goals::GoalKind::Grind, Goals::TargetType::Spot, "grind", 102);
        std::uint64_t const keys[] = {GoalKey(step, Executor::Step),      GoalKey(step, Executor::Travel),
                                      GoalKey(otherStep, Executor::Step), GoalKey(sameTargetMove, Executor::Travel),
                                      GoalKey(grind, Executor::Grind),    GoalKey(route, Executor::Route)};
        bool distinct = true;
        for (std::size_t i = 0; i < std::size(keys); ++i)
            for (std::size_t j = i + 1; j < std::size(keys); ++j)
                distinct = distinct && keys[i] != keys[j];
        Check(
            distinct,
            "a step's trip, its work there, moves, grinds and routes never share a key (mutant: key without executor; "
            "a move and a grind with the step's target: not its key)");
    }

    // Review 2's and 3's loops, one rule: at each idle the bot starts the first option that may start (its key not
    // stalled), else the counted fallback runs; every run here ends with the log unchanged (a grind without a kill,
    // a held step's trip that aborts)
    {
        auto const plan = std::make_shared<Goals::GoalPlan>();
        Active const grind = Typed(Goals::GoalKind::Grind, Goals::TargetType::Spot, "grind", 21);
        struct Tally
        {
            int runs = 0;
            int trips = 0;
            int fallbacks = 0;
        };
        // grindOnly: the mutant of fix 2's rule, where only the first kind of goal has a run
        auto const simulate =
            [&plan](std::vector<Active> const& ranked, Reach const& reach, std::uint64_t log, int idles, bool grindOnly)
        {
            BotGoals goals;
            TakePlan(goals, plan, 1000);
            Tally tally;
            for (int idle = 0; idle < idles; ++idle)
            {
                bool started = false;
                for (Active const& option : ranked)
                {
                    Executor const executor = ExecutorFor(option, reach);
                    if (executor == Executor::None)
                        continue;
                    bool const tracked = !grindOnly || executor == Executor::Grind;
                    std::uint64_t const key = GoalKey(option, executor);
                    if (tracked && !MayStart(goals, key))
                        continue;
                    if (tracked)
                        BeginRun(goals, key, log);
                    tally.runs += executor == Executor::Grind ? 1 : 0;
                    tally.trips += executor == Executor::Travel ? 1 : 0;
                    EndRun(goals, log);
                    started = true;
                    break;
                }
                tally.fallbacks += started ? 0 : 1;
            }
            return tally;
        };
        Active const step = Typed(Goals::GoalKind::Quest, Goals::TargetType::Step, "class_quest", 102);
        std::vector<Active> const ranked = {grind, step};
        Tally const one = simulate(ranked, away, 77, 6, false);
        Check(one.runs == 1 && one.trips == 1 && one.fallbacks == 4,
              "the stalled grind runs once, the trip that aborts once, then the counted fallback");
        Tally const old = simulate(ranked, away, 77, 6, true);
        Check(old.runs == 1 && old.trips == 5 && old.fallbacks == 0,
              "(mutant: only grinds stall) the aborted trip starts at every idle and never falls back");
        // A trip that arrived (at the step's place now, the log unchanged): the work there still starts
        Reach arrived = there;
        arrived.unplaced = true;
        BotGoals goals;
        TakePlan(goals, plan, 1000);
        BeginRun(goals, GoalKey(step, ExecutorFor(step, away)), 77);
        EndRun(goals, 77);
        Check(MayStart(goals, GoalKey(step, ExecutorFor(step, arrived))),
              "after the trip the step at its place starts (mutant: one key per goal blocks it)");
        // Interludes have no run: a rest during a run keeps it, so the run ends (and is judged) once
        Reach const restReach;
        Check(ExecutorFor(Typed(Goals::GoalKind::SickWait, Goals::TargetType::Default, "rest"), restReach) ==
                      Executor::Wait &&
                  Goals::IsInterlude(Goals::GoalKind::SickWait),
              "a rest is an interlude: it starts no run of its own");
        // Mutant: review 2's rules, one stall keyed by the option's target
        std::optional<std::uint32_t> stalledTarget;
        int mutantRuns = 0;
        for (int idle = 0; idle < 6; ++idle)
            for (Active const& option : ranked)
            {
                if (stalledTarget && *stalledTarget == option.target)
                    continue;
                ++mutantRuns;
                stalledTarget = option.target;
                break;
            }
        Check(mutantRuns == 6, "(mutant: stall by target) a goal runs at every idle");
    }

    // The same loops with the clock running
    StallsInTheBook();
    OrdersWithoutANode();

    // WT18a: the XP exemption. A grind, gather or money run that gained XP ends without a stall; a quest run's XP is no
    // progress (a kill on the way), and a grind with neither XP nor a log change stalls
    {
        BotGoals goals;
        BeginRun(goals, 50, 7, 1000, XpIsProgress(Goals::GoalKind::Grind));
        Check(goals.run.startXp == 1000 && goals.run.xpCounts, "a grind's run keeps its XP at the start");
        EndRun(goals, 7, 1400);
        Check(!goals.run.running && MayStart(goals, 50), "a grind that gained XP does not stall (mutant: XP ignored)");
        BeginRun(goals, 50, 7, 1400, true);
        EndRun(goals, 7, 1400);
        Check(!MayStart(goals, 50), "a grind without XP and without a log change stalls");
        BeginRun(goals, 51, 7, 1400, XpIsProgress(Goals::GoalKind::Gather));
        EndRun(goals, 7, 1500);
        Check(MayStart(goals, 51) && !MayStart(goals, 50),
              "a gather that gained XP does not stall, the grind's stall stays (mutant: XP lifts every stall)");
        BeginRun(goals, 52, 7, 1500, XpIsProgress(Goals::GoalKind::Quest));
        EndRun(goals, 7, 1900);
        Check(!MayStart(goals, 52), "a quest goal's XP is no progress: it stalls (mutant: XP counts for every kind)");
        Check(XpIsProgress(Goals::GoalKind::Money) && !XpIsProgress(Goals::GoalKind::TravelElsewhere) &&
                  !XpIsProgress(Goals::GoalKind::SickWait),
              "money counts its XP, a trip and a rest do not");
        std::uint64_t const levelUp = std::uint64_t{11} << 32;
        BeginRun(goals, 53, 7, (std::uint64_t{10} << 32) | 9000, true);
        EndRun(goals, 7, levelUp);
        Check(MayStart(goals, 53), "a level gained (XP back to 0) is still XP gained in the level and XP number");
    }

    // WT18a: the bridge's goal orders through the plausibility gate
    {
        // Every order but a quest's (OnlyQuestCheck)
        std::array<BridgeOrder, 8> const orders = {
            BridgeOrder::GoTo,       BridgeOrder::Errands, BridgeOrder::SetHearth, BridgeOrder::GrindHere,
            BridgeOrder::GatherHere, BridgeOrder::MeetAt,  BridgeOrder::Pause,     BridgeOrder::Resume};
        int searches = 0;
        bool found = true;
        BridgeFacts open;
        open.inScope = true;
        open.placeKnown = true;
        open.canGather = true;
        open.route = [&searches, &found]
        {
            ++searches;
            return found;
        };
        bool allPass = true;
        for (BridgeOrder order : orders)
            allPass = allPass && BridgeCheck(order, open) == BridgeAnswer::Done;
        Check(allPass && searches == 2, "every order passes in a plain case; only the two trips search a route");
        auto const answer = [&](BridgeOrder order, auto change)
        {
            BridgeFacts facts = open;
            change(facts);
            searches = 0;
            return BridgeCheck(order, facts);
        };
        bool scope = true;
        for (BridgeOrder order : orders)
        {
            scope = scope && answer(order, [](BridgeFacts& f) { f.inScope = false; }) == BridgeAnswer::NotPlanner &&
                    searches == 0;
        }
        Check(scope, "outside the planner's scope every order is not_planner, before a search (mutant: scope ignored)");
        Check(answer(BridgeOrder::GoTo, [](BridgeFacts& f)
                     { f.current = GoalOf(Goals::GoalKind::Grind, 3, Source::Bridge); }) == BridgeAnswer::Done &&
                  answer(BridgeOrder::GrindHere, [](BridgeFacts& f)
                         { f.current = GoalOf(Goals::GoalKind::Quest, 3, Source::Planner); }) == BridgeAnswer::Done,
              "the bridge's own goal and the planner's give way");
        for (BridgeOrder trip : {BridgeOrder::GoTo, BridgeOrder::MeetAt})
        {
            Check(answer(trip, [](BridgeFacts& f) { f.placeKnown = false; }) == BridgeAnswer::UnknownPlace &&
                      searches == 0,
                  "an unknown place is refused before a search (mutant: no unknown_place)");
            Check(answer(trip, [](BridgeFacts& f) { f.there = true; }) == BridgeAnswer::AlreadyThere && searches == 0,
                  "a bot at the place is already there (mutant: no already_there)");
            Check(answer(trip, [](BridgeFacts& f) { f.openWorld = false; }) == BridgeAnswer::CannotNow && searches == 0,
                  "no trip from inside an instance");
            found = false;
            Check(answer(trip, [](BridgeFacts&) {}) == BridgeAnswer::NoRoute && searches == 1,
                  "no route: no_route after one search (mutant: no no_route)");
            found = true;
            Check(answer(trip, [](BridgeFacts& f) { f.route = nullptr; }) == BridgeAnswer::NoRoute,
                  "without a route search no trip passes");
        }
        Check(answer(BridgeOrder::GrindHere, [](BridgeFacts& f) { f.canGrind = false; }) == BridgeAnswer::NothingHere &&
                  answer(BridgeOrder::GatherHere, [](BridgeFacts& f) { f.canGather = false; }) ==
                      BridgeAnswer::NothingHere,
              "nothing to grind in a town, nothing to gather without a skill (mutant: no nothing_here)");
        Check(
            answer(BridgeOrder::GrindHere, [](BridgeFacts& f) { f.openWorld = false; }) == BridgeAnswer::CannotNow &&
                answer(BridgeOrder::GatherHere, [](BridgeFacts& f) { f.openWorld = false; }) == BridgeAnswer::CannotNow,
            "no grind or gather inside an instance");

        Place const here{0, 1.0f, 2.0f, 3.0f};
        Place const at{1, 10.0f, 20.0f, 30.0f};
        Active const go = BridgeGoalFor(BridgeOrder::GoTo, here, at, 500);
        Active const meet = BridgeGoalFor(BridgeOrder::MeetAt, here, at, 500);
        Check(go.kind == Goals::GoalKind::TravelElsewhere && go.source == Source::Bridge && go.place.map == 1 &&
                  go.place.x == 10.0f && go.reason == "go_to" && go.startedMs == 500 &&
                  ExecutorFor(go, Reach{}) == Executor::Travel,
              "go_to: a bridge trip to the place (mutant: planner source)");
        Check(meet.kind == Goals::GoalKind::TravelElsewhere && meet.reason == "meet_at" && meet.place.map == 1,
              "meet_at: the same trip with the meeting as its reason");
        Active const grind = BridgeGoalFor(BridgeOrder::GrindHere, here, at, 500);
        Active const gather = BridgeGoalFor(BridgeOrder::GatherHere, here, at, 500);
        Check(grind.kind == Goals::GoalKind::Grind && grind.place.map == 0 && grind.place.x == 1.0f &&
                  ExecutorFor(grind, Reach{}) == Executor::Grind && gather.kind == Goals::GoalKind::Gather &&
                  ExecutorFor(gather, Reach{}) == Executor::Gather && grind.reason == "grind_here",
              "grind_here and gather_here: around the bot's own position");
        Check(Goals::IsInterlude(BridgeGoalFor(BridgeOrder::Errands, here, at, 0).kind) &&
                  BridgeGoalFor(BridgeOrder::SetHearth, here, at, 0).kind == Goals::GoalKind::Hearth &&
                  !BridgeGoalFor(BridgeOrder::Pause, here, at, 0).Is() &&
                  !BridgeGoalFor(BridgeOrder::Resume, here, at, 0).Is(),
              "errands and set_hearth are interludes; a pause and a resume set no goal");

        BotGoals goals;
        goals.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
        goals.paused = true;
        Check(TakeBridgeGoal(goals, grind) && goals.slot.Query().source == Source::Bridge && !goals.paused,
              "a bridge goal replaces the planner's and ends a pause");
        Check(!goals.slot.Cancel(Source::Planner) && goals.slot.Query().Is(), "the planner never cancels it");
        Check(TakeBridgeGoal(goals, go) && goals.slot.Query().kind == Goals::GoalKind::TravelElsewhere,
              "a new bridge goal replaces the bridge's");
        BotGoals errand;
        errand.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
        Check(TakeBridgeGoal(errand, BridgeGoalFor(BridgeOrder::Errands, here, at, 0)) && errand.slot.End(0) &&
                  errand.slot.Query().source == Source::Planner,
              "an errand trip interrupts the planner's goal, which goes on after it");

        BotGoals pausing;
        pausing.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
        BeginRun(pausing, 40, 5);
        Check(BridgePause(pausing, true, 1000) && !pausing.slot.Query().Is() && pausing.paused &&
                  !pausing.run.running && !Stalls(pausing),
              "a pause ends the planner's goal without a stall");
        Check(StillPaused(pausing, 1000 + PAUSE_MS - 1, false) && pausing.paused, "a paused bot waits");
        Check(!StillPaused(pausing, 1000 + PAUSE_MS, false) && !pausing.paused,
              "a pause ends by itself after PAUSE_MS");
        BotGoals wrapped;
        BridgePause(wrapped, true, 0xFFFFFF00u);
        Check(StillPaused(wrapped, 0xFFFFFF80u, false) && StillPaused(wrapped, 0x100u, false),
              "the pause's age survives the clock's wrap");

        // GC25: a "wait here" pauses the plan for as long as the bot stays, and only the stay's own end frees it
        BotGoals staying;
        staying.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
        BridgePause(staying, true, 1000);
        staying.stayPause = true;
        Check(StillPaused(staying, 1000 + 3 * PAUSE_MS, true) && staying.paused,
              "a stay's pause holds past ten minutes (mutant: the bot walks off a wait)");
        Check(!StillPaused(staying, 1001, false) && !staying.paused && !staying.stayPause,
              "a stay's pause ends with the strategy");
        BotGoals plain;
        BridgePause(plain, true, 1000);
        Check(!StillPaused(plain, 1000 + PAUSE_MS, true), "pause_plan ends after ten minutes also for a standing bot");
        BotGoals both;
        BridgePause(both, true, 1000);
        both.stayPause = true;
        BridgePause(both, true, 2000);
        Check(both.stayPause && StillPaused(both, 2000 + PAUSE_MS, true),
              "pause_plan told to a waiting bot keeps the stay's pause");
        BridgePause(both, false, 3000);
        Check(!both.paused && !both.stayPause, "a resume ends a stay's pause");
        BotGoals freed;
        BridgePause(freed, true, 1000);
        freed.stayPause = true;
        Check(TakeBridgeGoal(freed, go) && !freed.stayPause, "a goal order ends the stay's pause");
        EndStayPause(freed);
        Check(freed.slot.Query().source == Source::Bridge && freed.slot.Query().kind == go.kind,
              "a goal order after a stay keeps its new goal (mutant: the stay's end resumes and cancels it)");
        BotGoals released;
        BridgePause(released, true, 1000);
        released.stayPause = true;
        released.situationChanged = false;
        EndStayPause(released);
        Check(!released.paused && !released.stayPause && released.situationChanged,
              "a stay's end frees the plan and asks for a fresh one");
        BotGoals paused;
        BridgePause(paused, true, 1000);
        EndStayPause(paused);
        Check(paused.paused, "an order that ends no stay's pause leaves pause_plan alone");

        Check(!StayOver(true, true, 1000, 1000 + 3 * PAUSE_MS), "a wait asked from the group lasts while he is there");
        Check(StayOver(true, false, 1000, 1001), "it ends when he is offline or gone from the group");
        Check(!StayOver(false, false, 1000, 1000 + PAUSE_MS - 1) && StayOver(false, true, 1000, 1000 + PAUSE_MS),
              "a wait asked from outside the group lasts ten minutes at most");
        Check(StayOver(true, true, 1000, 1001, true) && StayOver(false, false, 1000, 1001, true),
              "groups-4 GD2a: the party's way out ends every wait");
        Check(!StayOver(false, false, 0xFFFFFF00u, 0x100u), "the wait's age survives the clock's wrap");

        Check(CallEndsStay(true, true), "groups-4 GD.1, DN24c: the call of its party's person frees it, wherever said");
        Check(!CallEndsStay(false, true), "a bot that does not wait keeps the call's own rules");
        Check(!CallEndsStay(true, false), "nobody else's call frees it: a stranger's, or one from another map");

        // The published view: OnIdle publishes a stale one, also for a bot that then waits for its plan
        BotGoals viewed;
        Check(!ViewStale(viewed), "a fresh bot's view is current");
        TakeBridgeGoal(viewed, grind);
        Check(ViewStale(viewed), "a bridge goal makes the view stale");
        MarkPublished(viewed);
        Check(!ViewStale(viewed) && !viewed.slot.Cancel(Source::Planner) && !ViewStale(viewed),
              "a published view is current; a refused cancel changes nothing");
        Check(!viewed.slot.End(0) && ViewStale(viewed),
              "a bridge goal's end makes the view stale (mutant: a waiting bot keeps showing its ended goal)");
        MarkPublished(viewed);
        viewed.slot.End(0);
        Check(!ViewStale(viewed), "an empty slot's end changes nothing");
        BridgePause(viewed, true, 100);
        MarkPublished(viewed);
        Check(StillPaused(viewed, 100 + PAUSE_MS - 1, false) && !ViewStale(viewed),
              "a pause that goes on keeps the view");
        Check(!StillPaused(viewed, 100 + PAUSE_MS, false) && ViewStale(viewed),
              "a pause's end by itself makes the view stale (mutant: the bot stays busy)");
        BotGoals resumed;
        TakeBridgeGoal(resumed, grind);
        MarkPublished(resumed);
        Check(BridgePause(resumed, false, 0) && ViewStale(resumed), "a resume's cancel of the bridge goal shows");
        BotGoals interlude;
        interlude.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
        TakeBridgeGoal(interlude, BridgeGoalFor(BridgeOrder::Errands, here, at, 0));
        MarkPublished(interlude);
        Check(interlude.slot.End(0) && ViewStale(interlude), "an interlude's end, its goal going on, shows");
        BotGoals resuming;
        TakeBridgeGoal(resuming, grind);
        BridgePause(resuming, true, 10);
        TakeBridgeGoal(resuming, grind);
        resuming.situationChanged = false;
        Check(BridgePause(resuming, false, 20) && !resuming.slot.Query().Is() && !resuming.paused &&
                  resuming.situationChanged,
              "a resume ends the bridge's goal and asks for a fresh plan");
        BotGoals own;
        own.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
        Check(!BridgePause(own, false, 0) && own.slot.Query().Is(), "a resume keeps the planner's own goal");
    }

    // The goal row: the started option first
    {
        Goals::Ranked ranked;
        ranked.ok = true;
        for (std::uint32_t i = 0; i < 3; ++i)
        {
            Goals::Option option;
            option.kind = Goals::GoalKind::Grind;
            option.target = i;
            ranked.options.push_back(option);
        }
        Goals::Ranked const rotated = ChosenFirst(ranked, 2);
        Check(rotated.options[0].target == 2 && rotated.options[1].target == 0 && rotated.options[2].target == 1,
              "the started option leads the row, the others keep their order");
    }

    // NeedShort: a window opens at the first short plan, stays open while plans stay short, closes at 0
    {
        BotGoals goals;
        bool const quiet = NoteShort(goals, 0, "") == ShortChange::None;
        bool const begins = NoteShort(goals, 120000, "Riding") == ShortChange::Begin && goals.shortOpen;
        bool const stays = NoteShort(goals, 90000, "Repair") == ShortChange::None && goals.shortKind == "Riding";
        bool const ends = NoteShort(goals, 0, "") == ShortChange::End && !goals.shortOpen;
        bool const endKind = goals.shortKind == "Riding";
        bool const again = NoteShort(goals, 0, "") == ShortChange::None &&
                           NoteShort(goals, 500, "Food") == ShortChange::Begin && goals.shortKind == "Food";
        Check(quiet && begins && stays && ends && endKind && again,
              "NeedShort: a begin at the first shortfall, none while it lasts (kind kept), an end at 0, then anew");
    }

    // A switch is one start (3.5, WT63b): StartActive with a fake executor. The fake plays the status core: a start
    // that works ends the running status as interrupted (OnStatusEnd -> NoteStatusEnd), one that fails ends nothing
    {
        using StatusEnd::Outcome;
        constexpr std::uint64_t OLD_KEY = 40;
        constexpr std::uint64_t NEW_KEY = 50;
        constexpr std::uint64_t LOG = 5;
        int ends = 0;
        int calls = 0;
        auto const running = []
        {
            BotGoals goals;
            goals.slot.Set(GoalOf(Goals::GoalKind::Grind, 1, Source::Planner));
            BeginRun(goals, OLD_KEY, LOG);
            goals.route.next = 1;
            return goals;
        };
        auto const startsOver = [&ends, &calls](BotGoals& goals) -> std::function<bool()>
        {
            return [&ends, &calls, &goals]
            {
                ++calls;
                ++ends;
                NoteStatusEnd(goals, Outcome::Interrupted, false);
                return true;
            };
        };
        std::function<bool()> const refuses = [&calls]
        {
            ++calls;
            return false;
        };
        auto const unchanged = [](BotGoals const& goals)
        {
            return goals.run.running && goals.run.key == OLD_KEY && !goals.run.outside && goals.route.next == 1 &&
                   goals.slot.Query().kind == Goals::GoalKind::Grind && !Stalls(goals);
        };

        BotGoals refused = running();
        bool const refusedOnce = StartActive(refused, Goals::GoalKind::Quest, Executor::Travel, {NEW_KEY, LOG, 0, true},
                                             refuses) == StartResult::Refused;
        bool const refusedBlocked = Stalls(refused) == 1 && !MayStart(refused, NEW_KEY) && refused.stallRow &&
                                    refused.stallRow->refused && refused.stallRow->kind == Goals::GoalKind::Quest;
        refused.failures = {};
        refused.stallRow.reset();
        Check(refusedOnce && calls == 1 && ends == 0 && unchanged(refused) && refusedBlocked,
              "a refused start ends nothing: the run, its progress and the slot as before (mutant: progress lost); "
              "it blocks its key, with a refused row (WQ6b)");
        calls = 0;
        BotGoals none = running();
        Check(StartActive(none, Goals::GoalKind::Errand, Executor::None, {NEW_KEY, LOG}, startsOver(none)) ==
                      StartResult::NoExecutor &&
                  calls == 0 && ends == 0 && unchanged(none),
              "an option without an executor is not started and ends nothing");
        BotGoals stalled = running();
        StallGoal(stalled, NEW_KEY, 0, 0);
        Check(StartActive(stalled, Goals::GoalKind::Grind, Executor::Grind, {NEW_KEY, LOG, 0, true},
                          startsOver(stalled)) == StartResult::Stalled &&
                  calls == 0 && ends == 0 && stalled.run.key == OLD_KEY && !stalled.run.outside,
              "a stalled option is not started and ends nothing");
        Check(StartActive(stalled, Goals::GoalKind::Grind, Executor::Grind, {NEW_KEY, LOG, 0, false},
                          startsOver(stalled)) == StartResult::Started,
              "the bridge's order skips the stall rule");

        ends = 0;
        BotGoals switched = running();
        bool const started = StartActive(switched, Goals::GoalKind::Grind, Executor::Grind, {NEW_KEY, LOG, 0},
                                         startsOver(switched)) == StartResult::Started;
        Check(started && ends == 1 && switched.run.running && switched.run.key == NEW_KEY && !switched.run.outside &&
                  switched.route.next == 0 && !Stalls(switched),
              "a switch that starts ends one status, closes the old run without a stall and begins the new one "
              "unmarked (mutant: the run begun before the start)");
        NoteStatusEnd(switched, Outcome::Finished, true);
        EndRun(switched, LOG);
        Check(Stalls(switched) == 1 && !MayStart(switched, NEW_KEY),
              "the switched-to goal's own end is judged: its key stalls, the old one does not");

        BotGoals changed = running();
        StallGoal(changed, 99, 0, 0);
        StallGoal(changed, OLD_KEY, 0, 0);
        StartActive(changed, Goals::GoalKind::Grind, Executor::Grind, {NEW_KEY, LOG + 1, 0}, startsOver(changed));
        Check(!MayStart(changed, 99) && MayStart(changed, OLD_KEY) && changed.run.startLog == LOG + 1,
              "closing the old run at a changed log forgets its own stall, not another goal's");

        // An errand order wins over a running goal: no run of its own, the goal resumes with its run
        BotGoals errand = running();
        Active const order = Typed(Goals::GoalKind::Errand, Goals::TargetType::Default, "stock_due");
        bool const errandStarted = StartActive(errand, order.kind, ExecutorFor(order, Reach{}), {NEW_KEY, LOG},
                                               startsOver(errand)) == StartResult::Started;
        errand.slot.Set(order);
        Check(errandStarted && errand.run.running && errand.run.key == OLD_KEY && errand.run.outside &&
                  errand.route.next == 1 && errand.slot.Query().kind == Goals::GoalKind::Errand,
              "an errand order starts as an interlude: the goal keeps its run (marked outside) and progress");
        NoteStatusEnd(errand, Outcome::Arrived, true);  // the trip's own end
        bool const resumed = errand.slot.End(0) && errand.slot.Query().kind == Goals::GoalKind::Grind;
        ContinueRun(errand);
        Check(resumed && errand.run.running && errand.run.key == OLD_KEY && !errand.run.outside,
              "after the errand the interrupted goal resumes with its run");
        BotGoals refusedErrand = running();
        Check(
            StartActive(refusedErrand, order.kind, Executor::Errand, {NEW_KEY, LOG}, refuses) == StartResult::Refused &&
                unchanged(refusedErrand),
            "an errand the entry refuses changes nothing");
        // NQ5: a start that cannot be tried this second calls no executor and notes nothing, plan after plan
        {
            StartFacts facts{NEW_KEY, LOG, 0, true, 1000};
            facts.notYet = true;
            BotGoals later = running();
            calls = 0;
            bool all = true;
            for (int plan = 0; plan < 100; ++plan)
                all =
                    all && StartActive(later, order.kind, Executor::Errand, facts, refuses) == StartResult::NotYet &&
                    StartActive(later, Goals::GoalKind::Hearth, Executor::Bind, facts, refuses) == StartResult::NotYet;
            Check(all && calls == 0 && unchanged(later) && !later.stallRow && !later.situationChanged &&
                      !WaitsFor(later, order, 1001),
                  "a start that cannot begin this second leaves no wait and no block and asks for no plan "
                  "(mutant: it counts as a refusal)");
        }

        // The bridge's errand goal starts through the entry, as an interlude
        Place const here{0, 1.0f, 2.0f, 3.0f};
        Active const bridged = BridgeGoalFor(BridgeOrder::Errands, here, here, 0);
        BotGoals bridge = running();
        ends = 0;
        bool const bridgeStarted = ExecutorFor(bridged, Reach{}) == Executor::Errand &&
                                   StartActive(bridge, bridged.kind, ExecutorFor(bridged, Reach{}),
                                               {NEW_KEY, LOG, 0, false}, startsOver(bridge)) == StartResult::Started;
        Check(bridgeStarted && ends == 1 && TakeBridgeGoal(bridge, bridged) && bridge.run.key == OLD_KEY &&
                  bridge.slot.End(0) && bridge.slot.Query().kind == Goals::GoalKind::Grind,
              "the bridge's errand goal starts through the errand entry and the planner's goal goes on after it");

        // WT63d: a bind order that wins starts through the bind entry as an interlude; the goal resumes after it
        BotGoals bind = running();
        Active const hearth = Typed(Goals::GoalKind::Hearth, Goals::TargetType::Default, "bind_far", 1405);
        ends = 0;
        bool const bindStarted =
            ExecutorFor(hearth, Reach{}) == Executor::Bind &&
            StartActive(bind, hearth.kind, Executor::Bind, {NEW_KEY, LOG}, startsOver(bind)) == StartResult::Started;
        bind.slot.Set(hearth);
        Check(bindStarted && ends == 1 && bind.run.running && bind.run.key == OLD_KEY && bind.run.outside &&
                  bind.route.next == 1 && bind.slot.Query().kind == Goals::GoalKind::Hearth &&
                  bind.slot.Query().target == 1405,
              "a bind order that wins starts as an interlude: the goal keeps its run and progress, the slot its inn");
        NoteStatusEnd(bind, Outcome::Arrived, true);  // the bind trip's own end (RPG_TRAVEL)
        bool const bindResumed = bind.slot.End(0) && bind.slot.Query().kind == Goals::GoalKind::Grind;
        ContinueRun(bind);
        Check(bindResumed && bind.run.running && bind.run.key == OLD_KEY && !bind.run.outside && !Stalls(bind),
              "after the bind the interrupted goal resumes with its run, unstalled");
        BotGoals refusedBind = running();
        Check(StartActive(refusedBind, hearth.kind, Executor::Bind, {NEW_KEY, LOG}, refuses) == StartResult::Refused &&
                  unchanged(refusedBind),
              "a bind the entry refuses (no inn in reach) changes nothing");

        // The bridge's set-hearth starts through the same bind entry; the goal is taken only when it started, a refusal
        // finds nothing to do here
        Active const setHearth = BridgeGoalFor(BridgeOrder::SetHearth, here, here, 0);
        BotGoals bridgeBind = running();
        ends = 0;
        bool const setStarted = ExecutorFor(setHearth, Reach{}) == Executor::Bind && setHearth.target == 0 &&
                                StartActive(bridgeBind, setHearth.kind, ExecutorFor(setHearth, Reach{}),
                                            {NEW_KEY, LOG, 0, false}, startsOver(bridgeBind)) == StartResult::Started;
        Check(setStarted && ends == 1 && TakeBridgeGoal(bridgeBind, setHearth) && bridgeBind.run.key == OLD_KEY &&
                  bridgeBind.slot.End(0) && bridgeBind.slot.Query().kind == Goals::GoalKind::Grind,
              "the bridge's set-hearth starts through the bind entry (no inn named: the entry picks) and the goal goes "
              "on");
        BotGoals bridgeRefused = running();
        Check(StartActive(bridgeRefused, setHearth.kind, Executor::Bind, {NEW_KEY, LOG, 0, false}, refuses) ==
                      StartResult::Refused &&
                  unchanged(bridgeRefused) && BridgeRefused(BridgeOrder::SetHearth) == BridgeAnswer::NothingHere &&
                  BridgeRefused(BridgeOrder::Errands) == BridgeAnswer::NothingHere &&
                  BridgeRefused(BridgeOrder::GoTo) == BridgeAnswer::Failed,
              "a set-hearth the entry refuses takes no goal and answers nothing here (mutant: failed)");
        Check(!Owns(true, false) && Owns(true, true),
              "a bot whose planner a test holds is not asked (mutant: Owns ignores the hold)");
        // NE3 cause A: a bind bumps the state version (Planner::SituationChanged, NewRpgRoute's bind on arrival), so
        // a plan taken while the bind was far fails its recheck after the bind
        Planner::Result taken;
        taken.stateVersion = 7;
        taken.takenMs = 1000;
        Planner::CurrentState now;
        now.stateVersion = taken.stateVersion + 1;
        Check(Planner::Recheck(taken, now) == Planner::Verdict::Version,
              "a plan taken before the bind fails its recheck after it (mutant: the version is not compared)");
    }

    // A failed interlude goes to the book (WT63c, 3.19 (6)): the planner passes it over until its pause ends, a success
    // forgets it, and the goal it interrupted resumes without a stall
    {
        using StatusEnd::Outcome;
        constexpr std::uint64_t QUEST_KEY = 11;
        constexpr std::uint64_t ERRAND_KEY = 12;
        constexpr std::uint64_t LOG = 22;
        constexpr std::uint32_t NOW = 1000;
        constexpr std::uint32_t RETRY = BLOCK;
        auto const starts = [] { return true; };
        BotGoals goals;
        Active const quest = GoalOf(Goals::GoalKind::Quest, 7, Source::Planner);
        bool const questStarted =
            StartActive(goals, quest.kind, Executor::Travel, {QUEST_KEY, LOG}, starts) == StartResult::Started;
        goals.slot.Set(quest);
        Active const errand = GoalOf(Goals::GoalKind::Errand, 77, Source::Planner);
        bool const errandStarted =
            StartActive(goals, errand.kind, Executor::Errand, {ERRAND_KEY, LOG}, starts) == StartResult::Started;
        NoteStatusEnd(goals, Outcome::Interrupted, false);  // the quest's status, cut by the errand's start
        goals.slot.Set(errand);
        NoteStatusEnd(goals, Outcome::TimedOut, true);
        NoteInterludeEnd(goals, errand.kind, Outcome::TimedOut, {NOW});
        Check(questStarted && errandStarted && WaitsFor(goals, errand, NOW + 1) &&
                  WaitsFor(goals, errand, NOW + RETRY - 1) && !WaitsFor(goals, errand, NOW + RETRY),
              "a failed errand is passed over for the retry time, then weighed again (mutant: no stamp)");
        Check(!WaitsFor(goals, GoalOf(Goals::GoalKind::Errand, 78, Source::Planner), NOW + 1) &&
                  !WaitsFor(goals, GoalOf(Goals::GoalKind::BuyBag, 77, Source::Planner), NOW + 1),
              "the failure holds back its own errand only (D5; mutant: the kind waits)");
        bool const resumed = goals.slot.End(0) && goals.slot.Query().kind == Goals::GoalKind::Quest;
        ContinueRun(goals);
        Check(resumed && goals.run.running && goals.run.key == QUEST_KEY && !goals.run.outside &&
                  MayStart(goals, QUEST_KEY),
              "after the failed errand the interrupted goal resumes with its run and does not stall");
        NoteInterludeEnd(goals, Goals::GoalKind::Errand, Outcome::Interrupted, {NOW + 5});
        Check(WaitsFor(goals, errand, NOW + 6), "an end from outside leaves the failure as it was");
        goals.slot.Set(errand);  // its next start (NQ20: one judged end per start)
        NoteInterludeEnd(goals, Goals::GoalKind::Errand, Outcome::Finished, {NOW + 10});
        Check(!WaitsFor(goals, errand, NOW + 11), "a finished errand forgets its failure");
        BotGoals other;
        NoteInterludeEnd(other, Goals::GoalKind::BuyBag, Outcome::Interrupted, {NOW});
        NoteInterludeEnd(other, Goals::GoalKind::Quest, Outcome::TimedOut, {NOW});
        Check(other.failures.entries.empty(), "an interrupted interlude and a goal that is no interlude write nothing");
        NoteInterludeEnd(other, Goals::GoalKind::SickWait, Outcome::TimedOut, {NOW});
        Check(other.failures.entries.empty(),
              "a rest that ran its time writes nothing (mutant: every rest waits out a pause)");
        // Planner PN11 (PN10's cause B1): a repair errand ended on its trip's third death is the camp repairer's
        // failure alone, so the other repairer starts at once; when that trip dies out too, both are held (D11)
        BotGoals camp;
        Active campRepair = GoalOf(Goals::GoalKind::Errand, 1669, Source::Planner);
        campRepair.SetErrand(Goals::ErrandPurpose::Repair);
        Active townRepair = GoalOf(Goals::GoalKind::Errand, 1668, Source::Planner);
        townRepair.SetErrand(Goals::ErrandPurpose::Repair);
        camp.slot.Set(campRepair);
        NoteInterludeEnd(camp, Goals::GoalKind::Errand, Outcome::Abandoned, {NOW, 19});
        bool const campOnly = WaitsFor(camp, campRepair, NOW + 1, 19) && !WaitsFor(camp, townRepair, NOW + 1, 19);
        camp.slot.Set(townRepair);
        NoteInterludeEnd(camp, Goals::GoalKind::Errand, Outcome::Abandoned, {NOW, 19});
        Check(campOnly && WaitsFor(camp, townRepair, NOW + 1, 19) && WaitsFor(camp, campRepair, NOW + 1, 19),
              "PN11: an abandoned errand holds its own stop only, and a second one is held beside it (mutants: the "
              "kind waits, one errand is kept)");
        // NQL4a (goal-train60-A): the plan taken during a trip ranked the trip first; at the trip's end the service
        // moves the state version on, so that plan is no longer fresh and the idle step waits for the end's own plan.
        // A quest order's end keeps the plan it runs on
        {
            auto const idleAfter = [](Goals::GoalKind kind)
            {
                std::uint32_t version = 4;
                std::uint32_t const planVersion = version;  // taken during the goal, unused (it kept the goal)
                if (EndChangesPlans(kind))  // however the trip ended: a visit may have come before its end
                    ++version;
                IdleInput in;
                in.ready = true;
                in.freshPlan = planVersion == version;
                in.jobComing = true;  // the end asked for a plan (ASK_STATUS_END)
                return DecideIdle(in).action;
            };
            Check(idleAfter(Goals::GoalKind::Errand) == IdleAction::Wait &&
                      idleAfter(Goals::GoalKind::BuyBag) == IdleAction::Wait &&
                      idleAfter(Goals::GoalKind::Quest) == IdleAction::Apply &&
                      idleAfter(Goals::GoalKind::Gather) == IdleAction::Apply,
                  "NQL4a: after an errand or a bag trip the plan from before it is not applied, the end's plan is "
                  "waited for (mutant: the trainer twice); a quest's or gather's end applies the held plan");
        }
        // WT63d: a bind that failed (the trip timed out, got stuck or was abandoned) waits; the goal it interrupted
        // resumes without a stall; a bind set (arrived) forgets it
        BotGoals hearth;
        Active const quest2 = GoalOf(Goals::GoalKind::Quest, 7, Source::Planner);
        StartActive(hearth, quest2.kind, Executor::Travel, {QUEST_KEY, LOG}, starts);
        hearth.slot.Set(quest2);
        Active const bind = GoalOf(Goals::GoalKind::Hearth, 1405, Source::Planner);
        bool const bindStarted =
            StartActive(hearth, bind.kind, Executor::Bind, {ERRAND_KEY, LOG}, starts) == StartResult::Started;
        NoteStatusEnd(hearth, Outcome::Interrupted, false);
        hearth.slot.Set(bind);
        bool allFailures = true;
        for (Outcome const outcome : {Outcome::TimedOut, Outcome::Stuck, Outcome::Abandoned})
        {
            BotGoals each;
            each.slot.Set(bind);
            NoteInterludeEnd(each, Goals::GoalKind::Hearth, outcome, {NOW});
            allFailures = allFailures && Waits(each, NOW + RETRY - 1) && !Waits(each, NOW + RETRY);
        }
        NoteStatusEnd(hearth, Outcome::Stuck, true);
        NoteInterludeEnd(hearth, hearth.slot.Query().kind, Outcome::Stuck, {NOW});
        bool const passedOver = Waits(hearth, NOW + 1);
        bool const bindResumed = hearth.slot.End(0) && hearth.slot.Query().kind == Goals::GoalKind::Quest;
        ContinueRun(hearth);
        Check(bindStarted && allFailures && passedOver && bindResumed && hearth.run.running &&
                  hearth.run.key == QUEST_KEY && MayStart(hearth, QUEST_KEY),
              "a failed bind waits and the interrupted goal resumes unstalled (mutant: no entry for a hearth)");
        hearth.slot.Set(bind);
        NoteInterludeEnd(hearth, Goals::GoalKind::Hearth, Outcome::Arrived, {NOW + 10});
        Check(!Waits(hearth, NOW + 11), "a bind set at the inn forgets the failure");
        // WT63d-b: an arrival at the inn whose bind did not take is no arrival: it failed, so the planner does not send
        // the bot to that inn again at once (lab14: a bot ordered the same inn six times in 54 s while its bind never
        // took); a bind that took forgets it
        auto const innEnd = [&bind](BotGoals& at, Outcome outcome, std::uint64_t ms)
        {
            at.slot.Set(bind);
            NoteInterludeEnd(at, Goals::GoalKind::Hearth, outcome, {ms});
        };
        BotGoals loop;
        innEnd(loop, WorldTravel::InnEndOf(false, WorldTravel::InnStep::Bind).outcome, NOW);
        BotGoals stuckOut;
        innEnd(stuckOut, WorldTravel::InnEndOf(false, WorldTravel::InnStep::Fail).outcome, NOW);
        BotGoals took;
        innEnd(took, Outcome::Abandoned, NOW);
        innEnd(took, WorldTravel::InnEndOf(true, WorldTravel::InnStep::Bind).outcome, NOW + 1);
        Check(Waits(loop, NOW + RETRY - 1) && Waits(stuckOut, NOW + 1) && !Waits(took, NOW + 2),
              "an unbound arrival at the inn fails, a bind that took forgets it (mutant: the unbound end arrives)");

        // NQ20: only the interlude's own end is judged: the walk away from the danger that ended the errand arrives,
        // another status ends, and the same errand still waits; a new start of it is judged again
        BotGoals fled;
        Active const sale = GoalOf(Goals::GoalKind::Errand, 77, Source::Planner);
        fled.slot.Set(sale);
        NoteInterludeEnd(fled, sale.kind, Outcome::Danger, {NOW});
        NoteInterludeEnd(fled, sale.kind, Outcome::Arrived, {NOW + 1});
        NoteInterludeEnd(fled, sale.kind, Outcome::Finished, {NOW + 2});
        bool const waits = Waits(fled, NOW + RETRY - 1);
        fled.slot.Set(sale);
        NoteInterludeEnd(fled, sale.kind, Outcome::Arrived, {NOW + RETRY});
        Check(waits && fled.failures.entries.empty(),
              "an errand ended by danger still waits after later statuses end; its next start is judged (mutant: any "
              "status end is the goal's)");
    }

    // A plan that arrives during a fallback status is taken at once; other goal-less statuses stay
    {
        BotGoals goals;
        goals.plan = std::make_shared<Goals::GoalPlan>();
        std::const_pointer_cast<Goals::GoalPlan>(goals.plan)->ranked.ok = true;
        Check(OnFreshPlan(goals, true) == FreshPlan::Keep,
              "a goal-less status that is no fallback (sickness, a command) keeps going");
        NoteFallback(goals, Fallback::NoOption, 100);
        Check(goals.lastFallback == Fallback::NoOption && goals.lastFallbackMs == 100 &&
                  OnFreshPlan(goals, true) == FreshPlan::Take,
              "during a fallback status a usable plan is taken at once (mutant: it waits for the status's end)");
        Check(OnFreshPlan(goals, false) == FreshPlan::Keep, "a fallback status that may not be cut stays");
        BotGoals unusable = goals;
        unusable.plan = std::make_shared<Goals::GoalPlan>();
        Check(OnFreshPlan(unusable, true) == FreshPlan::Keep, "a plan without a ranking is not taken");
        NoteStatusEnd(goals, StatusEnd::Outcome::Interrupted, false);
        Check(!goals.inFallback && OnFreshPlan(goals, true) == FreshPlan::Keep,
              "any end of the fallback status ends the fallback (mutant: the flag sticks)");
        goals.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
        Check(OnFreshPlan(goals, true) == FreshPlan::Replan && OnFreshPlan(goals, false) == FreshPlan::Keep,
              "a planner goal is replanned only in a status a switch may cut");
        goals.slot.Set(GoalOf(Goals::GoalKind::Grind, 1, Source::Bridge));
        Check(OnFreshPlan(goals, true) == FreshPlan::Keep, "an external goal is never switched");
    }

    // NR3: a goal-less sickness rest yields to a plan whose best option passed the sick gate (Ranked::sickGoal, set by
    // the goal model: GoalModelHarness SickSafeAreas); any other plan keeps it, as it keeps a command
    {
        BotGoals goals;
        std::shared_ptr<Goals::GoalPlan> const plan = std::make_shared<Goals::GoalPlan>();
        plan->ranked.ok = true;
        Goals::Option errand;
        errand.kind = Goals::GoalKind::Errand;
        errand.level = Goals::NeedLevel::Pressing;
        errand.SetErrand(Goals::ErrandPurpose::Repair);
        plan->ranked.options.push_back(errand);
        goals.plan = plan;
        Check(OnFreshPlan(goals, true) == FreshPlan::Keep,
              "a due errand of a plan not made for a sick bot does not cut a goal-less status (a command)");
        plan->ranked.sickGoal = true;
        Check(OnFreshPlan(goals, true) == FreshPlan::Take,
              "NR3: the sickness rest yields to the option the sick gate passed (mutant: kept, the bot rests out the "
              "sickness)");
        Check(OnFreshPlan(goals, false) == FreshPlan::Keep, "a status a switch may not cut stays");
        plan->ranked.options.front().level = Goals::NeedLevel::None;
        Check(OnFreshPlan(goals, true) == FreshPlan::Take,
              "NR3: an errand that is not due (full bags in a capital) replaces the sickness rest too");
        plan->ranked.sickGoal = false;
        plan->ranked.options.front().kind = Goals::GoalKind::SickWait;
        Check(OnFreshPlan(goals, true) == FreshPlan::Keep, "a sick plan whose best option is a rest keeps the rest");
    }

    // PN33: the four answers by state for a resting bot; a sickness rest of no goal becomes the plan's SickWait goal
    {
        BotGoals goals;
        std::shared_ptr<Goals::GoalPlan> const plan = std::make_shared<Goals::GoalPlan>();
        plan->ranked.ok = true;
        Goals::Option wait;
        wait.kind = Goals::GoalKind::SickWait;
        plan->ranked.options.push_back(wait);
        goals.plan = plan;
        Check(OnFreshPlan(goals, true, true) == FreshPlan::Adopt,
              "a sickness rest is adopted by a plan that ranks SickWait first (mutant: Keep, no goal row)");
        Check(OnFreshPlan(goals, true) == FreshPlan::Keep,
              "a goal-less rest that is no sickness rest is kept (mutant: any rest is adopted)");
        Check(OnFreshPlan(goals, false, true) == FreshPlan::Keep, "a status a switch may not cut is not adopted");
        plan->ranked.options.front().kind = Goals::GoalKind::Errand;
        Check(OnFreshPlan(goals, true, true) == FreshPlan::Keep,
              "a sickness rest is not adopted by a plan whose best option is no SickWait (mutant: it is)");
        plan->ranked.options.clear();
        Check(OnFreshPlan(goals, true, true) == FreshPlan::Keep, "a plan with no option adopts nothing");
        plan->ranked.options.push_back(wait);
        NoteFallback(goals, Fallback::NoOption, 100);
        Check(OnFreshPlan(goals, true, true) == FreshPlan::Take,
              "a fallback rest is taken, not adopted (mutant: the adopt test comes first)");
        goals.slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
        Check(OnFreshPlan(goals, true, true) == FreshPlan::Replan,
              "a goal in the slot is replanned, never adopted again (mutant: adopted on every plan)");
    }

    // Planner-4 PW4: a sickness rest always ends with its goal: the plan's SickWait is adopted wherever it ranks when
    // the plan starts nothing else. Shape 1 (the night's sick_area outside): the first option, an errand the sick gate
    // passed, cannot start; shape 2 (sick_area hub, nothing due): the slot empty, or holding the quest goal the
    // sickness interrupted while the replan stays (ne-sick-repair diag-quest-*: sick_answer replan quest no_trigger)
    {
        constexpr std::uint32_t NOW = 5000;
        Goals::Option wait;
        wait.kind = Goals::GoalKind::SickWait;
        Goals::Option errand;
        errand.kind = Goals::GoalKind::Errand;
        errand.level = Goals::NeedLevel::Pressing;
        errand.SetErrand(Goals::ErrandPurpose::SickHearth);
        auto const planOf = [](std::vector<Goals::Option> options, bool sickGoal, bool ok = true)
        {
            std::shared_ptr<Goals::GoalPlan> const plan = std::make_shared<Goals::GoalPlan>();
            plan->ranked.ok = ok;
            plan->ranked.sickGoal = sickGoal;
            plan->ranked.options = std::move(options);
            return plan;
        };
        BotGoals one;
        one.plan = planOf({errand, wait}, true);
        one.noOptionRun = 2;
        Check(OnFreshPlan(one, true, true) == FreshPlan::Take,
              "NR.4: the option the sick gate passed outranks the rest (the rest is its fallback)");
        Check(AdoptSickRest(one, true, true, false, NOW) && one.slot.Query().kind == Goals::GoalKind::SickWait &&
                  one.slot.Query().source == Source::Planner && one.noOptionRun == 0 && one.planUsed,
              "PW4 shape 1: the errand did not start, the rest becomes the SickWait goal behind it (mutant: front() "
              "only, the rest has no goal row)");
        BotGoals started;
        started.plan = planOf({errand, wait}, true);
        started.slot.Set(GoalOf(Goals::GoalKind::Errand, 3, Source::Planner));
        Check(!AdoptSickRest(started, true, true, true, NOW) && started.slot.Query().kind == Goals::GoalKind::Errand,
              "a goal the plan started stays (mutant: the adopt clears it)");
        BotGoals empty;
        empty.plan = planOf({wait}, false);
        Check(OnFreshPlan(empty, true, true) == FreshPlan::Adopt && AdoptSickRest(empty, true, true, false, NOW) &&
                  empty.slot.Query().kind == Goals::GoalKind::SickWait,
              "PW4 shape 2: nothing due and the slot empty: the rest is adopted (PN33)");
        BotGoals stale;
        stale.plan = planOf({wait}, false);
        stale.slot.Set(GoalOf(Goals::GoalKind::Quest, 7, Source::Planner));
        Check(OnFreshPlan(stale, true, true) == FreshPlan::Replan && AdoptSickRest(stale, true, true, false, NOW) &&
                  stale.slot.Query().kind == Goals::GoalKind::SickWait && stale.slot.Holds(Goals::GoalKind::Quest),
              "PW4 shape 2: over the quest goal the sickness interrupted, a replan that stays adopts the rest as an "
              "interlude (mutant: the slot's quest goal keeps the rest without a row)");
        Check(stale.slot.End(NOW + 1000) && stale.slot.Query().kind == Goals::GoalKind::Quest &&
                  stale.slot.Query().target == 7,
              "the adopted rest's end resumes the quest goal behind it");
        BotGoals stone;
        stone.plan = planOf({errand, wait}, true);
        stone.slot.Set(FromOption(errand, Source::Planner, NOW));
        Check(OnFreshPlan(stone, true, true) == FreshPlan::Replan && !AdoptSickRest(stone, true, true, false, NOW) &&
                  stone.slot.Query().errand == Goals::ErrandPurpose::SickHearth,
              "the stone's errand keeps its cast rest: a replan that stays adopts no rest over it, so it still ends at "
              "the bind (mutant: the rest adopted over the cast)");
        BotGoals behind;
        behind.plan = planOf({errand, wait}, false);
        Check(
            OnFreshPlan(behind, true, true) == FreshPlan::Adopt && OnFreshPlan(behind, true, false) == FreshPlan::Keep,
            "a SickWait behind an errand the sick gate did not pass is adopted; no rest without sickness (mutant: "
            "front() only)");
        Check(SickWaitIndex(behind.plan->ranked) == 1 && SickWaitIndex(planOf({errand}, false)->ranked) == 1,
              "the SickWait's place in the ranking, the options' count when there is none");

        // The search over answer states: for each state the fresh plan is answered as ConsiderSwitch does (Take and
        // Replan may start a goal, the adoption follows a plan that started nothing) and the slot after it is judged:
        // an external goal stays, a started goal stays, no sickness changes nothing, and a sick rest in a status a
        // switch may cut, with a usable plan that ranks a SickWait, always ends holding a goal: the started one or
        // the SickWait. Every other state keeps its slot (explained: not preemptible, plan not ok, no SickWait)
        using Adopts = bool (*)(BotGoals const&, bool, bool, bool);
        auto const search = [&](Adopts adopts)
        {
            std::size_t states = 0;
            std::size_t counterexamples = 0;
            Goals::Option quest;
            quest.kind = Goals::GoalKind::Quest;
            std::vector<std::vector<Goals::Option>> const rankings = {
                {}, {wait}, {errand}, {errand, wait}, {quest, wait}};
            for (int slot = 0; slot < 5; ++slot)
                for (std::vector<Goals::Option> const& options : rankings)
                    for (int bits = 0; bits < 64; ++bits)
                    {
                        bool const fallback = bits & 1;
                        bool const sickGoal = bits & 2;
                        bool const ok = bits & 4;
                        bool const sick = bits & 8;
                        bool const preemptible = bits & 16;
                        bool const startOk = bits & 32;
                        BotGoals goals;
                        goals.plan = planOf(options, sickGoal, ok);
                        goals.inFallback = fallback;
                        if (slot == 1)
                            goals.slot.Set(GoalOf(Goals::GoalKind::Quest, 1, Source::Planner));
                        else if (slot == 2)
                            goals.slot.Set(GoalOf(Goals::GoalKind::Errand, 2, Source::Planner));
                        else if (slot == 3)
                            goals.slot.Set(GoalOf(Goals::GoalKind::SickWait, 0, Source::Planner));
                        else if (slot == 4)
                            goals.slot.Set(GoalOf(Goals::GoalKind::Grind, 4, Source::Bridge));
                        Active const before = goals.slot.Query();
                        FreshPlan const fresh = OnFreshPlan(goals, preemptible, sick);
                        bool started = false;
                        if ((fresh == FreshPlan::Take || fresh == FreshPlan::Replan) && startOk && ok &&
                            !options.empty())
                        {
                            goals.slot.Set(GoalOf(Goals::GoalKind::Grind, 99, Source::Planner));
                            started = true;
                        }
                        // the adoption is asked after every answer, a Keep too: its own guards are what is judged
                        // (an adoption the slot refuses would still write its goal row and end the no-option run)
                        std::size_t const index = SickWaitIndex(goals.plan->ranked);
                        bool const adopted = adopts(goals, preemptible, sick, started) && index < options.size();
                        bool const taken = adopted && goals.slot.Set(FromOption(options[index], Source::Planner, NOW));
                        Active const& after = goals.slot.Query();
                        bool const same = after.Is() == before.Is() && after.kind == before.kind &&
                                          after.target == before.target && after.source == before.source;
                        bool const external = before.Is() && IsExternal(before.source);
                        bool const owed = sick && preemptible && ok && !external && index < options.size();
                        bool pass = adopted == taken;
                        if (external)
                            pass = pass && same;
                        else if (started)
                            pass = pass && after.kind == Goals::GoalKind::Grind && after.target == 99;
                        else if (owed)
                            pass = pass && after.Is() && after.kind == Goals::GoalKind::SickWait;
                        else
                            pass = pass && same;
                        ++states;
                        counterexamples += pass ? 0 : 1;
                    }
            return std::pair<std::size_t, std::size_t>{states, counterexamples};
        };
        auto const [states, found] =
            search([](BotGoals const& g, bool p, bool s, bool st) { return AdoptsSickRest(g, p, s, st); });
        std::printf("info: PW4 sick rest search: %zu states, %zu counterexamples\n", states, found);
        Check(states > 1000 && found == 0,
              "PW4: never a sick rest with no goal and none coming; nothing else changes (state search)");
        struct Mutant
        {
            char const* name;
            Adopts adopts;
        };
        Mutant const mutants[] = {
            {"PW4 mutant: the old front()-only adopt (slot empty, SickWait first) fails the search",
             [](BotGoals const& g, bool p, bool s, bool st)
             {
                 return !st && s && p && g.plan && g.plan->ranked.ok && !g.slot.Query().Is() &&
                        !g.plan->ranked.options.empty() &&
                        g.plan->ranked.options.front().kind == Goals::GoalKind::SickWait;
             }},
            {"PW4 mutant: an adopt over an external goal fails the search",
             [](BotGoals const& g, bool p, bool s, bool st)
             {
                 return !st && s && p && g.plan && g.plan->ranked.ok &&
                        g.slot.Query().kind != Goals::GoalKind::SickWait &&
                        SickWaitIndex(g.plan->ranked) < g.plan->ranked.options.size();
             }},
            {"PW4 mutant: an adopt without sickness fails the search",
             [](BotGoals const& g, bool p, bool, bool st) { return AdoptsSickRest(g, p, true, st); }},
            {"PW4 mutant: an adopt that clears a started goal fails the search",
             [](BotGoals const& g, bool p, bool s, bool)
             {
                 return s && p && g.plan && g.plan->ranked.ok && !g.slot.HasExternal() &&
                        SickWaitIndex(g.plan->ranked) < g.plan->ranked.options.size();
             }},
        };
        for (Mutant const& mutant : mutants)
        {
            auto const [mutantStates, mutantFound] = search(mutant.adopts);
            std::printf("info: %s: %zu counterexamples of %zu\n", mutant.name, mutantFound, mutantStates);
            Check(mutantFound > 0, mutant.name);
        }
    }

    // WT63e: a planned status ends by its order's condition (3.19 (4)): the end table per kind and the overrun bound
    {
        using Goals::GoalKind;
        using StatusEnd::Outcome;
        constexpr std::uint32_t START = 1000;
        constexpr std::uint32_t MINUTE = 60000;
        constexpr float MINUTES = 10.0f;
        constexpr std::uint32_t AT = START + 10 * MINUTE;
        std::uint32_t const OVER = START + static_cast<std::uint32_t>(ORDER_OVERRUN_FACTOR * MINUTES * MINUTE);
        auto const order = [](GoalKind kind, Source source = Source::Planner)
        {
            Active goal = GoalOf(kind, 1, source);
            goal.minutes = MINUTES;
            goal.startedMs = START;
            return goal;
        };
        auto const facts = [](std::uint32_t status, std::uint32_t nowMs)
        {
            PlannedFacts in;
            in.status = status;
            in.nowMs = nowMs;
            in.owns = true;
            return in;
        };
        auto const goes = [](PlannedAnswer const& a) { return a.planned && !a.ends; };
        auto const ends = [](PlannedAnswer const& a, Outcome outcome, char const* word)
        { return a.planned && a.ends && a.outcome == outcome && a.word && std::string(a.word) == word; };
        using namespace StatusEnd;

        // grind, money at a spot: the minutes at the spot, the overrun on the way
        for (GoalKind kind : {GoalKind::Grind, GoalKind::Money})
        {
            Active const goal = order(kind);
            Check(goes(PlannedEnd(goal, facts(STATUS_WANDER_RANDOM, AT - 1))) &&
                      ends(PlannedEnd(goal, facts(STATUS_WANDER_RANDOM, AT)), Outcome::Finished, "order_time"),
                  "a planned grind or money spot ends finished order_time when the order's minutes are over (mutant: "
                  "upstream's timer)");
            Check(goes(PlannedEnd(goal, facts(STATUS_GO_GRIND, AT))) &&
                      goes(PlannedEnd(goal, facts(STATUS_GO_GRIND, OVER - 1))) &&
                      ends(PlannedEnd(goal, facts(STATUS_GO_GRIND, OVER)), Outcome::TimedOut, "order_overrun"),
                  "on the way to the spot only the overrun ends it, timed out order_overrun at the factor times the "
                  "minutes");
        }
        // gather, money at a node: the executor's own ends (circuit_done, a stop's ends) and the overrun (WR13d-2)
        for (GoalKind kind : {GoalKind::Gather, GoalKind::Money})
            Check(goes(PlannedEnd(order(kind), facts(STATUS_DO_GATHER, AT))) &&
                      goes(PlannedEnd(order(kind), facts(STATUS_DO_GATHER, OVER - 1))) &&
                      ends(PlannedEnd(order(kind), facts(STATUS_DO_GATHER, OVER)), Outcome::TimedOut, "order_overrun"),
                  "a planned gather goes on past its minutes (its circuit ends it) and ends timed out order_overrun at "
                  "the factor times the minutes (mutant: order_time at the minutes)");
        Check(!PlannedEnd(order(GoalKind::Gather), facts(STATUS_WANDER_RANDOM, OVER)).planned &&
                  !PlannedEnd(order(GoalKind::Grind), facts(STATUS_DO_GATHER, OVER)).planned &&
                  !PlannedEnd(order(GoalKind::Grind), facts(STATUS_WANDER_NPC, OVER)).planned,
              "a status that does not carry the goal's kind out is not planned: upstream's timer");
        // the sick wait (NQ31: no planned rest is left): no rested end, no overrun; the sickness's end is its own
        Active const rest = order(GoalKind::SickWait);
        Check(
            !PlannedEnd(rest, facts(STATUS_REST, START)).planned && !PlannedEnd(rest, facts(STATUS_REST, OVER)).planned,
            "the sick wait is no planned order: neither rested nor overrun ends it (mutant: the old planned rest)");
        PlannedFacts sick = facts(STATUS_REST, START);
        sick.sick = true;
        Check(!PlannedEnd(rest, sick).planned, "a sick bot's rest is no planned end: Upkeep::RestEnds decides");
        // the kinds whose executors end them: never PlannedEnd, in any status
        bool none = true;
        for (GoalKind kind : {GoalKind::Quest, GoalKind::MoveZone, GoalKind::TravelElsewhere, GoalKind::Errand,
                              GoalKind::BuyBag, GoalKind::Hearth})
            for (std::uint32_t status = STATUS_IDLE; status < STATUS_COUNT; ++status)
                none = none && !PlannedEnd(order(kind), facts(status, OVER)).planned;
        Check(none,
              "quest, route, move, travel, errand, buy_bag and hearth keep their executors' ends "
              "and timers (mutant: PlannedEnd answers them)");
        // not planned: a bot the planner does not lead, a bridge goal, a fallback status, an order without minutes
        PlannedFacts notLed = facts(STATUS_WANDER_RANDOM, OVER);
        notLed.owns = false;
        PlannedFacts fallback = facts(STATUS_WANDER_RANDOM, OVER);
        fallback.inFallback = true;
        Active noMinutes = order(GoalKind::Grind);
        noMinutes.minutes = 0.0f;
        Check(!PlannedEnd(order(GoalKind::Grind), notLed).planned &&
                  !PlannedEnd(order(GoalKind::Grind, Source::Bridge), facts(STATUS_WANDER_RANDOM, OVER)).planned &&
                  !PlannedEnd(order(GoalKind::Grind), fallback).planned &&
                  !PlannedEnd(noMinutes, facts(STATUS_WANDER_RANDOM, OVER)).planned &&
                  !PlannedEnd(Active{}, facts(STATUS_WANDER_RANDOM, OVER)).planned,
              "a bot the planner does not lead, a bridge goal, a fallback status and an order without minutes keep "
              "upstream's timer");
    }

    // WT63e review: an interlude's time does not count against the order it interrupts (3.19 (6)): the resumed goal's
    // clock moves on by the interlude's length (Slot::End), so a resumed order ends by its own minutes
    {
        using Goals::GoalKind;
        using namespace StatusEnd;
        constexpr std::uint32_t MINUTE = 60000;
        constexpr std::uint32_t START = 1000;
        auto const grind = [](std::uint32_t startedMs)
        {
            Active goal = GoalOf(GoalKind::Grind, 1, Source::Planner);
            goal.minutes = 10.0f;
            goal.startedMs = startedMs;
            return goal;
        };
        auto const interlude = [](GoalKind kind, std::uint32_t startedMs)
        {
            Active goal = GoalOf(kind, 0, Source::Planner);
            goal.startedMs = startedMs;
            return goal;
        };
        auto const facts = [](std::uint32_t status, std::uint32_t nowMs)
        {
            PlannedFacts in;
            in.status = status;
            in.nowMs = nowMs;
            in.owns = true;
            return in;
        };
        auto const word = [](PlannedAnswer const& a, char const* w)
        { return a.planned && a.ends && a.word && std::string(a.word) == w; };
        auto const goes = [](PlannedAnswer const& a) { return a.planned && !a.ends; };

        // a walk of 3 minutes, a 20-minute errand trip, the walk resumed
        Slot walk;
        walk.Set(grind(START));
        walk.Set(interlude(GoalKind::Errand, START + 3 * MINUTE));
        std::uint32_t const back = START + 23 * MINUTE;
        bool const resumed = walk.End(back) && walk.Query().kind == GoalKind::Grind;
        Check(resumed && walk.Query().startedMs == START + 20 * MINUTE &&
                  goes(PlannedEnd(walk.Query(), facts(STATUS_GO_GRIND, back))),
              "a walk resumed after a 20-minute errand counts only its own 3 minutes: no order_overrun at once "
              "(mutant: the clock counts the interlude)");
        std::uint32_t const over =
            START + 20 * MINUTE + static_cast<std::uint32_t>(ORDER_OVERRUN_FACTOR * 10.0f * MINUTE);
        Check(goes(PlannedEnd(walk.Query(), facts(STATUS_GO_GRIND, over - 1))) &&
                  word(PlannedEnd(walk.Query(), facts(STATUS_GO_GRIND, over)), "order_overrun"),
              "its overrun comes the interlude's length later");

        // 9 of its 10 minutes at the spot, then a bag trip and the inn in a row (20 minutes), resumed at the spot
        Slot spot;
        spot.Set(grind(START));
        spot.Set(interlude(GoalKind::BuyBag, START + 9 * MINUTE));
        spot.Set(interlude(GoalKind::Hearth, START + 15 * MINUTE));
        std::uint32_t const again = START + 29 * MINUTE;
        Check(spot.End(again) && goes(PlannedEnd(spot.Query(), facts(STATUS_WANDER_RANDOM, again))) &&
                  goes(PlannedEnd(spot.Query(), facts(STATUS_WANDER_RANDOM, again + MINUTE - 1))) &&
                  word(PlannedEnd(spot.Query(), facts(STATUS_WANDER_RANDOM, again + MINUTE)), "order_time"),
              "an order resumed after 9 of its 10 minutes ends order_time after its remaining minute; two interludes "
              "in a row count from the first one's start");

        // no interlude: the clock as set; a new goal after an interlude starts its own clock
        Slot plain;
        plain.Set(grind(START));
        Check(plain.Query().startedMs == START &&
                  word(PlannedEnd(plain.Query(), facts(STATUS_WANDER_RANDOM, START + 10 * MINUTE)), "order_time"),
              "a goal no interlude cut keeps its clock");
        plain.Set(interlude(GoalKind::Errand, START + MINUTE));
        plain.Set(grind(START + 2 * MINUTE));
        plain.Set(interlude(GoalKind::SickWait, START + 3 * MINUTE));
        Check(plain.End(START + 5 * MINUTE) && plain.Query().startedMs == START + 4 * MINUTE,
              "a new goal after an interlude: only the interlude that cut it moves its clock");
        Check(!walk.Bounded() && !spot.Bounded() && !plain.Bounded(),
              "interludes within the bound (20 minutes in all, the errand deadline) hit no bound");

        // WT63e-d, the general bound: an order's interludes move its clock at most INTERLUDE_SHIFT_MAX_MS in all
        Slot past;
        past.Set(grind(START));
        past.Set(interlude(GoalKind::Errand, START + 3 * MINUTE));
        std::uint32_t const late = START + 3 * MINUTE + INTERLUDE_SHIFT_MAX_MS + 5 * MINUTE;
        Check(past.End(late) && past.Bounded() && past.Query().startedMs == START + INTERLUDE_SHIFT_MAX_MS &&
                  goes(PlannedEnd(past.Query(), facts(STATUS_GO_GRIND, late))),
              "an interlude 5 minutes past the bound: those 5 minutes count against the order (own 8 of 10 minutes)");
        Slot many;
        many.Set(grind(START));
        std::uint32_t at = START + MINUTE;
        bool hit = false;
        for (int i = 0; i < 1000; ++i)
        {
            many.Set(interlude(i % 2 ? GoalKind::SickWait : GoalKind::Errand, at));
            at += 20 * MINUTE;
            bool const resumed = many.End(at);
            hit = hit || (resumed && many.Bounded());
        }
        Check(hit && many.Query().kind == GoalKind::Grind && many.MinutesSince(at) >= ORDER_OVERRUN_FACTOR * 10.0f &&
                  word(PlannedEnd(many.Query(), facts(STATUS_WANDER_RANDOM, at)), "order_time") &&
                  word(PlannedEnd(many.Query(), facts(STATUS_GO_GRIND, at)), "order_overrun"),
              "1000 interludes of 20 minutes with no own time between them: the order ends, order_time at the spot "
              "and order_overrun on the walk (mutant: no bound, 1.00 own minute, never ends)");
        many.Set(grind(at));
        many.Set(interlude(GoalKind::Errand, at + MINUTE));
        Check(many.End(at + 21 * MINUTE) && !many.Bounded() && many.Query().startedMs == at + 20 * MINUTE,
              "a new goal gets the whole bound again");

        // the interlude does not stall the goal it interrupts: the resumed walk runs on
        BotGoals goals;
        goals.slot.Set(grind(START));
        BeginRun(goals, 40, 5, 100, true);
        NoteStatusEnd(goals, Outcome::Interrupted, false);  // the planner's switch ends the walk for the errand
        goals.slot.Set(interlude(GoalKind::Errand, START + 3 * MINUTE));
        NoteStatusEnd(goals, Outcome::Arrived, true);  // the errand trip's own end
        goals.slot.End(back);
        ContinueRun(goals);
        PlannedAnswer const first = PlannedEnd(goals.slot.Query(), facts(STATUS_GO_GRIND, back));
        if (first.ends)  // as the status core would: a judged end, then the run's end
        {
            NoteStatusEnd(goals, first.outcome, true, first.word);
            EndRun(goals, 5, 100);
        }
        Check(!first.ends && goals.run.running && !Stalls(goals) && !goals.stallRow,
              "the interrupted walk resumes and runs on: no judged end at once, no stall without XP (mutant: "
              "order_overrun at the resume stalls the key)");
    }

    // WT63e: the hearth's ends (WT63d-b) and the failures per interlude kind (3.19 (6)); a bag trip without its bag
    {
        using Goals::GoalKind;
        using StatusEnd::Outcome;
        constexpr std::uint32_t NOW = 5000;
        WorldTravel::InnEnd const bound = WorldTravel::InnEndOf(true, WorldTravel::InnStep::Bind);
        WorldTravel::InnEnd const unbound = WorldTravel::InnEndOf(false, WorldTravel::InnStep::Bind);
        WorldTravel::InnEnd const stuck = WorldTravel::InnEndOf(false, WorldTravel::InnStep::Fail);
        Check(bound.outcome == Outcome::Arrived && !bound.avoid && unbound.outcome == Outcome::Abandoned &&
                  unbound.avoid && stuck.outcome == Outcome::Stuck && !stuck.avoid,
              "the hearth's ends: bound arrived, unbound abandoned (the inn avoided), stuck stuck (not avoided)");
        auto const stamps = [](GoalKind kind, Outcome outcome, bool bagBought)
        {
            BotGoals goals;
            if (bagBought)
                goals.facts.Note(Goals::ErrandPurpose::Bag);
            goals.slot.Set(GoalOf(kind, 7, Source::Planner));
            NoteInterludeEnd(goals, kind, outcome, {NOW});
            return Waits(goals, NOW + 1);
        };
        auto const clears = [](GoalKind kind, Outcome outcome, bool bagBought)
        {
            BotGoals goals;
            goals.slot.Set(GoalOf(kind, 7, Source::Planner));
            NoteErrandFailed(goals, goals.slot.Query(), {NOW});
            if (bagBought)
                goals.facts.Note(Goals::ErrandPurpose::Bag);
            NoteInterludeEnd(goals, kind, outcome, {NOW + 1});
            return !Waits(goals, NOW + 2);
        };
        bool table = true;
        for (GoalKind kind : {GoalKind::Errand, GoalKind::BuyBag, GoalKind::Hearth})
        {
            for (Outcome failure : {Outcome::TimedOut, Outcome::Stuck, Outcome::Abandoned})
                table = table && stamps(kind, failure, true);
            table = table && clears(kind, Outcome::Arrived, true) && clears(kind, Outcome::Finished, true);
            for (Outcome outside : {Outcome::Interrupted, Outcome::Ordered, Outcome::Sick})
                table = table && !stamps(kind, outside, false) && !clears(kind, outside, true);
        }
        Check(table,
              "errand, buy_bag and hearth fail on timed out, stuck or abandoned, forget it on arrived or "
              "finished; an end from outside changes nothing");
        Check(stamps(GoalKind::BuyBag, Outcome::Finished, false) && !stamps(GoalKind::Errand, Outcome::Finished, false),
              "a bag trip that finished without its bag failed (mutant: any finish is a success)");
        // NE2 review: an errand that finished with its repair still due (a repairer dead or gone, a stand point off
        // the mesh) waits out the retry time, so the due repair, which ranks first, does not start the same trip again
        // at once; with the repair done it clears; an end from outside and a bag trip read nothing of it
        auto const repairEnd = [](GoalKind kind, Outcome outcome, bool repairDue, std::uint32_t at)
        {
            BotGoals goals;
            goals.facts.Note(Goals::ErrandPurpose::Bag);
            goals.facts.repair = repairDue ? Goals::NeedLevel::Pressing : Goals::NeedLevel::None;
            Active errand = GoalOf(kind, 7, Source::Planner);
            errand.SetErrand(kind == GoalKind::BuyBag ? Goals::ErrandPurpose::Bag : Goals::ErrandPurpose::Repair);
            goals.slot.Set(Active{errand});
            NoteInterludeEnd(goals, kind, outcome, {NOW});
            return Waits(goals, at);
        };
        constexpr std::uint32_t RETRY = BLOCK;
        Check(repairEnd(GoalKind::Errand, Outcome::Finished, true, NOW + RETRY - 1) &&
                  !repairEnd(GoalKind::Errand, Outcome::Finished, true, NOW + RETRY) &&
                  clears(GoalKind::Errand, Outcome::Finished, true),
              "an errand that finished with its repair still due waits out the retry time, one that repaired clears "
              "it (mutant: any finished errand clears, the due repair restarts the trip at once)");
        Check(!repairEnd(GoalKind::Errand, Outcome::Interrupted, true, NOW + 1) &&
                  !repairEnd(GoalKind::BuyBag, Outcome::Finished, true, NOW + 1),
              "a due repair stamps only a finished errand: an end from outside and a bag trip with its bag stamp "
              "nothing");
        // NQ23: an errand for full bags that finished with nothing sold misses, as a repair still due does: the same
        // full bags would start the same trip again at once
        auto const bagWaits = [](Goals::ErrandPurpose purpose, bool vendorNear, bool sold)
        {
            BotGoals goals;
            Goals::Option option;
            option.kind = GoalKind::Errand;
            option.SetErrand(purpose, vendorNear);
            Active const goal = FromOption(option, Source::Planner, NOW);
            goals.slot.Set(goal);
            if (sold)
                goals.facts.Note(Goals::ErrandPurpose::BagsFull);
            NoteInterludeEnd(goals, GoalKind::Errand, Outcome::Finished, {NOW + 1});
            return Waits(goals, NOW + 2);
        };
        bool bagRight = true;
        for (bool const near : {false, true})
            bagRight = bagRight && bagWaits(Goals::ErrandPurpose::BagsFull, near, false) &&
                       !bagWaits(Goals::ErrandPurpose::BagsFull, near, true);
        Check(bagRight,
              "a bag errand that finished with nothing sold waits and counts as the goal's miss, one that sold clears "
              "it (mutant: any finished errand clears)");
        Check(!bagWaits(Goals::ErrandPurpose::Repair, false, false), "another errand reads nothing of what was sold");
        {
            auto const bagsAt = [](std::uint32_t vendor, Goals::ErrandPurpose purpose, bool vendorNear = false)
            {
                Active goal = GoalOf(GoalKind::Errand, vendor, Source::Planner);
                goal.SetErrand(purpose, vendorNear);
                return goal;
            };
            BotGoals goals;
            goals.slot.Set(bagsAt(54, Goals::ErrandPurpose::BagsFull, true));
            NoteInterludeEnd(goals, GoalKind::Errand, Outcome::Stuck, {NOW});
            Check(WaitsFor(goals, bagsAt(54, Goals::ErrandPurpose::BagsFull), NOW + 1) &&
                      !WaitsFor(goals, bagsAt(55, Goals::ErrandPurpose::BagsFull), NOW + 1) &&
                      !WaitsFor(goals, bagsAt(54, Goals::ErrandPurpose::Repair), NOW + 1),
                  "a failed bag errand waits under both its words, another vendor or need does not (mutant: the plain "
                  "reason, the trip starts again once the bot is farther from the vendor)");
        }
        // NR14: an errand to a stop of its own (riding, training, the tame) that finished without what it went for
        // waits out the retry time as the due repair does: the due stop ranks first and would start the trip again
        auto const ownEnd = [](Goals::ErrandPurpose purpose, bool done, Outcome outcome)
        {
            BotGoals goals;
            Active errand = GoalOf(GoalKind::Errand, 4732, Source::Planner);
            errand.SetErrand(purpose);
            goals.slot.Set(std::move(errand));
            if (done)
                goals.facts.Note(purpose);
            NoteInterludeEnd(goals, GoalKind::Errand, outcome, {NOW});
            return Waits(goals, NOW + 1);
        };
        bool ownMissed = true;
        for (Goals::ErrandPurpose const reason :
             {Goals::ErrandPurpose::Training, Goals::ErrandPurpose::Riding, Goals::ErrandPurpose::Pet,
              Goals::ErrandPurpose::Rune, Goals::ErrandPurpose::Charter})
            ownMissed = ownMissed && ownEnd(reason, false, Outcome::Finished) &&
                        !ownEnd(reason, true, Outcome::Finished) && !ownEnd(reason, false, Outcome::Interrupted);
        Check(ownMissed && !ownEnd(Goals::ErrandPurpose::Repair, false, Outcome::Finished),
              "an errand to a stop of its own that finished without its result waits out the retry time, one that got "
              "it clears; an end from outside and another errand read nothing of it (mutant: any finish clears, the "
              "due stop restarts the trip at once)");
        // NR14c: the pause doubles per failure in a row: a due stop that keeps failing, or whose start keeps refusing,
        // is tried less and less often; its success or a new level starts the count anew
        {
            constexpr std::uint8_t LEVEL = 20;
            Active riding = GoalOf(GoalKind::Errand, 4732, Source::Planner);
            riding.SetErrand(Goals::ErrandPurpose::Riding);
            Active training = GoalOf(GoalKind::Errand, 911, Source::Planner);
            training.SetErrand(Goals::ErrandPurpose::Training);
            auto const missAt = [](BotGoals& goals, Active const& goal, std::uint64_t at)
            {
                goals.slot.Set(Active{goal});
                goals.facts = {};
                NoteInterludeEnd(goals, GoalKind::Errand, Outcome::Finished, {at, LEVEL});
            };
            // waits exactly `times` first pauses from `at`
            auto const waitsFor = [](BotGoals const& goals, Active const& goal, std::uint64_t at, std::uint64_t times)
            {
                return WaitsFor(goals, goal, at + times * RETRY - 1, LEVEL) &&
                       !WaitsFor(goals, goal, at + times * RETRY, LEVEL);
            };
            BotGoals goals;
            BotGoals refused;
            std::uint64_t at = NOW;
            bool grows = true;
            for (std::uint64_t const times : {1, 2, 4, 8, 8})
            {
                missAt(goals, riding, at);
                NoteRefused(refused, riding, {at, LEVEL});
                grows = grows && waitsFor(goals, riding, at, times) && waitsFor(refused, riding, at, times);
                at += times * RETRY;
            }
            Check(grows && !WaitsFor(goals, training, at - 1, LEVEL) && !WaitsFor(refused, training, at - 1, LEVEL),
                  "an errand that fails, or whose start is refused, in a row waits 10, 20, 40, 80 and again 80 min; "
                  "another one is free (mutants: no doubling; refusals write nothing)");
            Check(!WaitsFor(goals, riding, at - 1, LEVEL + 1), "a new level frees it: its due needs are new");
            missAt(goals, training, at);
            missAt(goals, riding, at);
            bool const both = WaitsFor(goals, training, at + 1, LEVEL) && WaitsFor(goals, riding, at + 1, LEVEL);
            goals.slot.Set(Active{riding});
            goals.facts.Note(Goals::ErrandPurpose::Riding);
            NoteInterludeEnd(goals, GoalKind::Errand, Outcome::Finished, {at + 1, LEVEL});
            bool const cleared = !WaitsFor(goals, riding, at + 2, LEVEL) && WaitsFor(goals, training, at + 2, LEVEL);
            missAt(goals, riding, at + 2);
            Check(both && cleared && waitsFor(goals, riding, at + 2, 1),
                  "two errands are held at once (D11), and an errand's success ends its own count (D7)");
            // CN.27: a map change (Planner::ResetPlanner keeps the book) frees no errand
            BotGoals moved;
            moved.failures = goals.failures;
            Check(WaitsFor(moved, riding, at + 3, LEVEL), "a failed errand outlives a map change (D10)");
            // CN24f (CN.64): the errand's trip crosses to another map. As the live code does: the reset
            // (Planner::ResetPlanner), the new zone's version and a plan taken on the way, the visit's end
            // (Planner::OnStatusEnd). The plan from before the visit is not applied, and an errand without its result
            // is a miss (mutant: the planner always Fresh, the trip starts again at once)
            struct Holder
            {
                std::uint32_t stateVersion{0};
                std::shared_ptr<BotGoals> goals;
            };
            auto const crosses = [&training](bool heldTrip, bool done)
            {
                Holder holder;
                holder.goals = std::make_shared<BotGoals>();
                holder.goals->slot.Set(Active{training});
                StatusEnd::ApplyReset(StatusEnd::ResetOf(true, heldTrip).planner, holder);
                if (!holder.goals)
                    holder.goals = std::make_shared<BotGoals>();
                holder.goals->planVersion = ++holder.stateVersion;
                if (done)
                    holder.goals->facts.Note(Goals::ErrandPurpose::Training);
                GoalKind const kind = holder.goals->slot.Query().kind;
                if (EndChangesPlans(kind))
                    ++holder.stateVersion;
                NoteInterludeEnd(*holder.goals, kind, Outcome::Finished, {NOW, LEVEL});
                IdleInput in;
                in.ready = true;
                in.freshPlan = holder.goals->planVersion == holder.stateVersion;
                in.jobComing = true;
                return std::pair{DecideIdle(in).action, WaitsFor(*holder.goals, training, NOW + 1, LEVEL)};
            };
            Check(crosses(true, true) == std::pair{IdleAction::Wait, false},
                  "CN24f: after a visit on another map the plan taken on the way is not applied");
            Check(crosses(true, false).second, "CN24f: an errand on another map without its result is a miss");
            Check(crosses(false, false) == std::pair{IdleAction::Apply, false},
                  "CN24f: a teleport without a held trip drops the goal");
            BotGoals rested;
            NoteRefused(rested, GoalOf(GoalKind::SickWait, 0, Source::Planner), {NOW, LEVEL});
            Active stone = GoalOf(GoalKind::Errand, 0, Source::Planner);
            stone.SetErrand(Goals::ErrandPurpose::SickHearth);
            NoteRefused(rested, stone, {NOW, LEVEL});
            Check(rested.failures.entries.empty(),
                  "a refused rest or sick hearth is tried again at the next plan (mutant: it waits 10 minutes)");
            // NQ33, CN.40: gold ends the pause of a trip that lacked it, time always does; a trip that failed with the
            // price in the purse waits its time
            constexpr std::uint32_t PRICE = 50;
            Active bag = GoalOf(GoalKind::BuyBag, 4500, Source::Planner);
            bag.reason = "bag_worth_price";
            bag.price = PRICE;
            Active other = bag;
            other.target = 4501;
            auto const bagMissed = [&bag](std::uint64_t gold)
            {
                BotGoals missing;
                missing.slot.Set(Active{bag});
                NoteInterludeEnd(missing, GoalKind::BuyBag, Outcome::Finished, {NOW, LEVEL, gold});
                return missing;
            };
            BotGoals const poor = bagMissed(PRICE - 1);
            BotGoals const rich = bagMissed(PRICE);
            Check(WaitsFor(poor, bag, NOW + 1, LEVEL, PRICE - 1) && !WaitsFor(poor, bag, NOW + 1, LEVEL, PRICE) &&
                      !WaitsFor(poor, bag, NOW + RETRY, LEVEL, 0) && !WaitsFor(poor, other, NOW + 1, LEVEL, 0),
                  "gold at the price ends the pause early, time ends it always (D6; mutant: a hold without end)");
            Check(WaitsFor(rich, bag, NOW + RETRY - 1, LEVEL, 2 * PRICE) &&
                      !WaitsFor(rich, bag, NOW + RETRY, LEVEL, 2 * PRICE),
                  "a trip that failed with the price in the purse waits its time (mutant: the price is always "
                  "written, a rich bot starts the same trip again at once)");
        }
        bool rest = true;
        for (Outcome outcome : {Outcome::TimedOut, Outcome::Stuck, Outcome::Abandoned, Outcome::Finished})
            rest = rest && !stamps(GoalKind::SickWait, outcome, false);
        Check(rest, "a rest writes nothing: its order_overrun is no failure to retry");
    }

    // CN21g (CN.89, CN.99, CN.100): every need of a trip is judged for itself. Generated trips of several needs, each
    // task tried or not and each purpose got or not, against the keys written out here
    {
        using Goals::ErrandPurpose;
        using Goals::GoalKind;
        using StatusEnd::Outcome;
        using WorldTravel::ErrandKind;
        using WorldTravel::ErrandStep;
        using WorldTravel::ErrandTask;
        using WorldTravel::TaskState;
        constexpr std::uint32_t NOW = 100000;
        struct Case
        {
            ErrandTask task;
            std::optional<ErrandPurpose> need;  // none: the task is no need
            std::uint32_t target;               // of the need's key
        };
        auto const task = [](ErrandStep step, ErrandKind kind, std::uint32_t entry, std::uint32_t id = 0)
        { return ErrandTask{.Step = step, .Kind = kind, .Entry = entry, .Id = id}; };
        ErrandTask passing = task(ErrandStep::Vendor, ErrandKind::Sell, 55);
        passing.Passing = true;
        std::vector<Case> const cases = {
            {task(ErrandStep::Vendor, ErrandKind::Sell, 54), ErrandPurpose::BagsFull, 54},
            {task(ErrandStep::Vendor, ErrandKind::Repair, 60), ErrandPurpose::Repair, 60},
            {task(ErrandStep::Vendor, ErrandKind::Shop, 61), ErrandPurpose::Stock, 61},
            {task(ErrandStep::Vendor, ErrandKind::BuyBag, 54, 4500), ErrandPurpose::Bag, 4500},
            {task(ErrandStep::Trainer, ErrandKind::Train, 912), ErrandPurpose::Training, 911},
            {task(ErrandStep::Trainer, ErrandKind::Ride, 4999), ErrandPurpose::Riding, 4732},
            {task(ErrandStep::Rune, ErrandKind::Craft, 0), ErrandPurpose::Rune, 53344},
            {task(ErrandStep::Stable, ErrandKind::Stable, 70, 1201), ErrandPurpose::Pet, 1201},
            {task(ErrandStep::Tame, ErrandKind::Tame, 1202), ErrandPurpose::Pet, 1202},
            {task(ErrandStep::GuildMaster, ErrandKind::Charter, 80), ErrandPurpose::Charter, 80},
            {passing, std::nullopt, 0},
            {task(ErrandStep::Mail, ErrandKind::Mail, 0), std::nullopt, 0},
            {task(ErrandStep::BankWithdraw, ErrandKind::BankWithdraw, 90), std::nullopt, 0},
            {task(ErrandStep::BankDeposit, ErrandKind::BankDeposit, 90), std::nullopt, 0},
            {task(ErrandStep::GuildBank, ErrandKind::GuildBank, 91), std::nullopt, 0},
            {task(ErrandStep::Auction, ErrandKind::Auction, 92), std::nullopt, 0},
            {task(ErrandStep::TurnIn, ErrandKind::TurnIn, 93, 11), std::nullopt, 0},
            {task(ErrandStep::Trainer, ErrandKind::Weapon, 94), std::nullopt, 0},
            {task(ErrandStep::Trainer, ErrandKind::Profession, 95), std::nullopt, 0},
            {task(ErrandStep::Vendor, ErrandKind::PvpGear, 96), std::nullopt, 0},
            {task(ErrandStep::Craft, ErrandKind::Craft, 0), std::nullopt, 0}};
        auto const keyOf = [](ErrandPurpose purpose, std::uint32_t target)
        {
            Active goal = GoalOf(GoalKind::Errand, target, Source::Planner);
            goal.SetErrand(purpose);
            if (purpose == ErrandPurpose::Bag)
                goal.kind = GoalKind::BuyBag;
            return goal;
        };
        auto const plan = std::make_shared<Goals::GoalPlan>();
        plan->lesson.trainer = 911;
        plan->ridingTrainer = 4732;
        plan->runeSpell = 53344;

        std::uint32_t seed = 0x2116u;
        auto const roll = [&seed](std::uint32_t below)
        {
            seed = seed * 1664525u + 1013904223u;
            return (seed >> 16) % below;
        };
        Outcome const outcomes[] = {Outcome::Finished,  Outcome::Arrived,     Outcome::TimedOut, Outcome::Stuck,
                                    Outcome::Abandoned, Outcome::Interrupted, Outcome::Ordered,  Outcome::Sick};
        bool judged = true;
        bool asked = true;
        std::size_t severalNeeds = 0;
        for (int round = 0; round < 40000; ++round)
        {
            std::vector<ErrandTask> tasks;
            std::vector<Case const*> drawn;
            for (std::uint32_t i = 0, count = 1 + roll(6); i < count; ++i)
            {
                drawn.push_back(&cases[roll(static_cast<std::uint32_t>(cases.size()))]);
                tasks.push_back(drawn.back()->task);
                tasks.back().State = roll(3) == 0 ? TaskState::ToDo : (roll(2) ? TaskState::Done : TaskState::Nothing);
            }
            Case const& first = cases[roll(10)];
            ErrandPurpose const purpose = *first.need;
            Outcome const outcome = outcomes[roll(8)];
            bool const spotFailed = roll(8) == 0;
            BotGoals goals;
            goals.plan = plan;
            goals.slot.Set(keyOf(purpose, first.target));
            goals.facts.got = roll(0x10000) | (roll(0x10000) << 16);
            goals.facts.repair = static_cast<Goals::NeedLevel>(roll(4));
            auto const gave = [&goals](ErrandPurpose of)
            {
                if (of != ErrandPurpose::Repair)
                    return goals.facts.Got(of);
                return goals.facts.repair < Goals::NeedLevel::Wanted ||
                       (goals.facts.repair < Goals::NeedLevel::Pressing && goals.facts.Got(of));
            };
            GoalKind const kind = goals.slot.Query().kind;
            NoteInterludeEnd(goals, kind, outcome, {NOW}, spotFailed, tasks);
            bool const success = outcome == Outcome::Arrived || (outcome == Outcome::Finished && gave(purpose));
            bool const counted = success || (StatusEnd::Judged(outcome) && !spotFailed);
            std::vector<std::uint64_t> waits;
            auto const add = [&waits](Active const& errand)
            {
                std::uint64_t const id = ErrandSubject(errand).id;
                if (std::find(waits.begin(), waits.end(), id) == waits.end())
                    waits.push_back(id);
            };
            if (counted && !success)
                add(keyOf(purpose, first.target));
            std::size_t others = 0;
            for (std::size_t i = 0; counted && i < tasks.size(); ++i)
                if (Case const& each = *drawn[i];
                    each.need && *each.need != purpose && tasks[i].State != TaskState::ToDo)
                {
                    ++others;
                    if (!gave(*each.need))
                        add(keyOf(*each.need, each.target));
                }
            severalNeeds += others > 1;
            std::vector<std::uint64_t> written;
            bool once = true;
            for (FailureBook::Entry const& entry : goals.failures.entries)
            {
                written.push_back(entry.subject.id);
                once = once && entry.repeats == 0;
            }
            std::sort(waits.begin(), waits.end());
            std::sort(written.begin(), written.end());
            judged = judged && once && written == waits;
            // CN.101: the plan asks the same keys
            auto const waiting = WaitingNeeds(goals, {NOW + 1});
            for (Case const& each : cases)
            {
                bool const held = each.need && std::binary_search(waits.begin(), waits.end(),
                                                                  ErrandSubject(keyOf(*each.need, each.target)).id);
                asked = asked && (waiting && waiting(each.task)) == held;
            }
        }
        Check(judged && severalNeeds > 1000,
              "a trip's end writes one failure for each tried need that got nothing, under the key of an errand for it "
              "alone (mutants: only the purpose judged, mail noted, the creature's entry as the lesson's key, a need "
              "never reached noted, a passing sale noted)");
        Check(asked,
              "the plan is told exactly the needs whose errand waits (CN.101; mutant: a need asked by its stop)");

        // A group's stop: the listed needs under its creature, whatever came; the trip's other needs by their tasks
        std::vector<ErrandTask> tasks = {cases[0].task, cases[1].task, cases[4].task};
        for (ErrandTask& each : tasks)
            each.State = TaskState::Nothing;
        BotGoals member;
        member.plan = plan;
        member.facts.repair = Goals::NeedLevel::Pressing;
        QuestOrder order;
        order.services = Goals::ErrandBit(ErrandKind::Sell);
        order.serviceEntry = 3000;
        NoteServiceErrand(member, order, {.gameMs = NOW, .level = 20});
        NoteTripNeeds(member, tasks, ListedPurposes(order.services), {NOW, 20});
        Check(member.failures.entries.size() == 3 &&
                  WaitsFor(member, keyOf(ErrandPurpose::BagsFull, 3000), NOW + 1, 20) &&
                  WaitsFor(member, keyOf(ErrandPurpose::Repair, 60), NOW + 1, 20) &&
                  WaitsFor(member, keyOf(ErrandPurpose::Training, 911), NOW + 1, 20) &&
                  !WaitsFor(member, keyOf(ErrandPurpose::BagsFull, 54), NOW + 1, 20),
              "a member's trip: the listed sale waits under the stop's creature, the repair and the lesson it took "
              "along under their own (mutant: only the listed needs judged)");
        BotGoals nothingTried = {};
        nothingTried.plan = plan;
        for (ErrandTask& each : tasks)
            each.State = TaskState::ToDo;
        NoteTripNeeds(nothingTried, tasks, 0, {NOW, 20});
        Check(nothingTried.failures.entries.empty() && !WaitingNeeds(nothingTried, {NOW}),
              "a trip that broke off before its stops says nothing of their needs (CN.100)");
    }

    // WT63e: the run keeps its last judged outcome and note; a stall's row carries them (3.19 (6))
    {
        using Goals::GoalKind;
        using StatusEnd::Outcome;
        constexpr std::uint64_t KEY = 9;
        constexpr std::uint64_t LOG = 7;
        auto const start = [](BotGoals& goals, GoalKind kind)
        {
            goals.slot.Set(GoalOf(kind, 1, Source::Planner));
            return StartActive(goals, kind, Executor::Grind, {KEY, LOG, 100}, [] { return true; });
        };
        BotGoals judged;
        start(judged, GoalKind::Grind);
        NoteStatusEnd(judged, Outcome::Arrived, false);
        NoteStatusEnd(judged, Outcome::Finished, true, "order_time");
        EndRun(judged, LOG, 100);
        Check(judged.stallRow && judged.stallRow->kind == GoalKind::Grind && judged.stallRow->judged &&
                  judged.stallRow->outcome == Outcome::Finished && std::string(judged.stallRow->note) == "order_time",
              "a judged end with the log as at the start stalls, and the stall's row carries the kind, the last "
              "outcome and its note");
        BotGoals defaulted;
        start(defaulted, GoalKind::Grind);
        NoteStatusEnd(defaulted, Outcome::Stuck, true);
        EndRun(defaulted, LOG, 100);
        Check(defaulted.stallRow && std::string(defaulted.stallRow->note) == "stuck",
              "an end without a note carries the outcome's word");
        bool outside = true;
        for (Outcome from : {Outcome::Interrupted, Outcome::Ordered, Outcome::Sick})
        {
            BotGoals goals;
            start(goals, GoalKind::Grind);
            NoteStatusEnd(goals, Outcome::TimedOut, false, "timeout");
            NoteStatusEnd(goals, from, true);
            outside = outside && goals.run.judged && goals.run.lastOutcome == Outcome::TimedOut;
            EndRun(goals, LOG, 100);
            outside = outside && !goals.stallRow && !Stalls(goals);
        }
        Check(outside,
              "an end from outside (interrupted, ordered, sick) stalls nothing and keeps the earlier judged "
              "outcome");
        BotGoals interlude;
        start(interlude, GoalKind::Grind);
        NoteStatusEnd(interlude, Outcome::Arrived, false, "arrived");
        interlude.slot.Set(GoalOf(GoalKind::Errand, 2, Source::Planner));
        NoteStatusEnd(interlude, Outcome::Finished, true, "finished");
        Check(interlude.run.lastOutcome == Outcome::Arrived && std::string(interlude.run.lastNote) == "arrived",
              "an interlude's end is not the interrupted goal's outcome");
        BotGoals progressed;
        start(progressed, GoalKind::Grind);
        NoteStatusEnd(progressed, Outcome::Finished, true, "order_time");
        EndRun(progressed, LOG, 150);
        BotGoals unjudged;
        start(unjudged, GoalKind::Quest);
        EndRun(unjudged, LOG);
        Check(!progressed.stallRow && unjudged.stallRow && !unjudged.stallRow->judged,
              "XP gained writes no stall; a run that ended with no judged end stalls with no outcome");
        BotGoals empty;
        start(empty, GoalKind::Fish);
        EndRun(empty, LOG, 100);
        BotGoals catching;
        start(catching, GoalKind::Fish);
        GoalApply::NoteCatch(catching);
        EndRun(catching, LOG, 100);
        bool const fishing = empty.stallRow && !MayStart(empty, KEY) && !catching.stallRow && !MayStart(catching, KEY);
        bool steady = true;
        std::uint64_t ms = 0;
        catching.failures = {};
        for (int trip = 0; trip < 5; ++trip, ms += BLOCK)
        {
            BeginRun(catching, KEY, LOG, 100);
            catching.run.kind = GoalKind::Fish;
            GoalApply::NoteCatch(catching);
            GoalApply::EndRun(catching, LOG, 100, ms, 0);
            steady = steady && !catching.stallRow && !GoalApply::MayStart(catching, KEY, ms + BLOCK - 1, 0) &&
                     GoalApply::MayStart(catching, KEY, ms + BLOCK, 0);
        }
        catching.failures = {};
        start(catching, GoalKind::Grind);
        GoalApply::NoteCatch(catching);
        EndRun(catching, LOG, 100);
        Check(fishing && steady && catching.stallRow,
              "a fishing run with a catch pauses its water, the first pause each time, and writes no stall row; "
              "without one it writes it; the "
              "next run forgets the catch and another kind takes none (PX.11)");
    }

    // AW38b (awareness, Batch K3): a run whose status ended with Danger (a risen bot gave up its goal and left) blocks
    // its goal for the block time, whatever it gained and whatever ended its later statuses; the mark ends with the run
    {
        using Goals::GoalKind;
        using StatusEnd::Outcome;
        constexpr std::uint64_t KEY = 9;
        constexpr std::uint64_t NEXT = 10;
        constexpr std::uint64_t LOG = 7;
        auto const start = [](BotGoals& goals, GoalKind kind, std::uint64_t key, std::uint64_t gain = 0)
        {
            goals.slot.Set(GoalOf(kind, static_cast<std::uint32_t>(key), Source::Planner));
            StartFacts facts{key, LOG, 100};
            facts.gain = gain;
            return StartActive(goals, kind, Executor::Grind, facts, [] { return true; });
        };
        // The leaving as live (Jaidan, lab10): the work ends with danger, the walk out's start interrupts the next
        // status, the walk arrives; on the way the bot gained XP
        auto const left = [](BotGoals& goals)
        {
            NoteStatusEnd(goals, Outcome::Danger, false, "danger");
            NoteStatusEnd(goals, Outcome::Interrupted, false);
            NoteStatusEnd(goals, Outcome::Arrived, true);
        };
        BotGoals grind;
        start(grind, GoalKind::Grind, KEY);
        left(grind);
        EndRun(grind, LOG, 150);
        bool const grindBlocked = !MayStart(grind, KEY) && grind.stallRow && grind.stallRow->judged &&
                                  grind.stallRow->outcome == Outcome::Danger &&
                                  std::string(grind.stallRow->note) == "danger";
        BotGoals gather;
        start(gather, GoalKind::Gather, KEY, 20);
        left(gather);
        GoalApply::EndRun(gather, LOG, 150, 0, 0, 25);
        Check(grindBlocked && !MayStart(gather, KEY),
              "a run ended by danger blocks its goal despite XP and loot gained and a later interrupted and arrived "
              "end; its row carries danger and its note (mutants: outside or progress read first, the later end "
              "overwrites the outcome)");
        BotGoals later;
        start(later, GoalKind::Grind, KEY);
        NoteStatusEnd(later, Outcome::Danger, false, "abort:danger");
        NoteStatusEnd(later, Outcome::TimedOut, true, "timeout");
        EndRun(later, LOG, 150);
        BotGoals resumed;
        start(resumed, GoalKind::Grind, KEY);
        NoteStatusEnd(resumed, Outcome::Danger, false);
        ContinueRun(resumed);
        NoteStatusEnd(resumed, Outcome::Finished, true);
        EndRun(resumed, LOG, 150);
        BotGoals relogged;
        start(relogged, GoalKind::Grind, KEY);
        NoteStatusEnd(relogged, Outcome::Danger, true);
        EndRun(relogged, LOG + 1, 150);
        Check(!MayStart(later, KEY) && later.stallRow && std::string(later.stallRow->note) == "abort:danger" &&
                  !MayStart(resumed, KEY) && !MayStart(relogged, KEY),
              "the danger mark holds through a later judged end and a resumed executor (ContinueRun), and a "
              "changed log still blocks the goal at the new log (mutant: ContinueRun clears it)");
        BotGoals plain;
        start(plain, GoalKind::Grind, KEY);
        NoteStatusEnd(plain, Outcome::Interrupted, false);
        NoteStatusEnd(plain, Outcome::Arrived, true);
        EndRun(plain, LOG, 150);
        BotGoals interlude;
        start(interlude, GoalKind::Grind, KEY);
        interlude.slot.Set(GoalOf(GoalKind::Errand, 2, Source::Planner));
        NoteStatusEnd(interlude, Outcome::Danger, true);
        Check(!Stalls(plain) && !plain.stallRow && !interlude.run.danger,
              "without a danger end of its own a run ends as before: XP gained, no stall; an interlude's danger "
              "end marks nothing");
        BotGoals next;
        start(next, GoalKind::Grind, KEY);
        left(next);
        start(next, GoalKind::Grind, NEXT);
        bool const fresh = next.run.running && next.run.key == NEXT && !next.run.danger && !MayStart(next, KEY);
        next.stallRow.reset();
        NoteStatusEnd(next, Outcome::Arrived, true);
        EndRun(next, LOG, 150);
        bool const nextFree = MayStart(next, NEXT) && !next.stallRow;
        BotGoals route;
        std::uint64_t const routeKey = (static_cast<std::uint64_t>(Executor::Route) << 56) | 1;
        start(route, GoalKind::Quest, routeKey);
        NoteStatusEnd(route, Outcome::Danger, true);
        EndRun(route, LOG);
        Check(fresh && nextFree && MayStart(route, routeKey),
              "the mark does not carry into the next run (blocked goal stays blocked, the next one gains and is "
              "free); a route's run never stalls, its order fails instead (FailsOrder)");

        // Planner-3 PV3 (PV.1, replacing landing K's count of danger ends, WQ42): a danger end is no end in place.
        // The first at a spot remembers its node; one within IN_PLACE_YD of the last at this log is the same danger,
        // which remembers its node too (planner-5 PY17b) and ends the route's run with its key free (EndRunHere), so
        // the next plan takes the next quest. Invariant: N danger ends in a row at one spot shut N nodes and no quest
        // (CN.26), never give the row abandoned/in_place, and leave the route startable. The calls in the order of
        // Planner::OnOrderFailed: AnswerSpot (SpotEndOf), the node, then EndAtSpot
        constexpr std::uint32_t NOW = 2000;
        std::vector<QuestOrder> orders;
        for (std::int32_t cell = 0; cell < 8; ++cell)
            orders.push_back(
                OrderAt(cell * 3, 0, QuestOrderWord::Field, {{static_cast<std::uint32_t>(cell + 1), 0, 3}}));
        std::uint64_t const hubRoute =
            GoalKey(Typed(GoalKind::Quest, Goals::TargetType::Route, Goals::ROUTE_REASON, 0), Executor::Route);
        BotSpot const rise{0, 100.0f, 100.0f};
        BotSpot const elsewhere{0, 130.0f, 100.0f};
        auto const plan = [&orders, hubRoute](BotGoals& goals)
        {
            TakePlan(goals, RouteOf(orders), 1000);
            BeginRun(goals, hubRoute, LOG);
        };
        auto const onRoute = [&plan]()
        {
            BotGoals goals;
            goals.slot.Set(GoalOf(GoalKind::Quest, 1, Source::Planner));
            plan(goals);
            return goals;
        };
        // One route order begun at `begun`, failed by `outcome` at `ended`; `refused`: a live entry refuses a start
        // there. A run ended here is started again from the next plan, as the idle step would
        std::uint64_t clockMs = 5'000'000;  // Planner-4 PW2: game time of the next end (the lapse's clock)
        std::uint32_t nodeNowMs = NOW;      // the node memory's clock
        auto const leaves = [&plan, &clockMs, &nodeNowMs](BotGoals& goals, BotSpot const& begun, BotSpot const& ended,
                                                          Outcome outcome, bool refused, std::vector<StallRow>& rows)
        {
            if (!goals.run.running)
                plan(goals);
            NodeMemory const memory = AloneAt(goals, nodeNowMs);
            RouteNext const next = NextOrder(goals, [](QuestOrderNeed const&) { return true; }, memory);
            if (next.step != RouteStep::Order)
                return;
            QuestOrder const order = *next.order;
            NoteRouteStart(goals, begun, LOG);
            bool const route = IsRouteOrder(goals, order);
            SpotEnd const end = SpotEndOf(goals, FailOfOutcome(outcome), refused, order.node, ended, LOG, clockMs);
            if (FailRouteOrder(goals, order, outcome, StatusEnd::Word(outcome), FailedWhen(LOG, nodeNowMs),
                               RemembersNode(end, false)))
                rows.push_back(*std::exchange(goals.stallRow, std::nullopt));
            if (route && CountsInPlace(end) &&
                EndInPlace(goals, order, NodesAt(goals, nodeNowMs), ended, LOG, nodeNowMs, 0))
                rows.push_back(*std::exchange(goals.stallRow, std::nullopt));
            if (EndsRunHere(end))
                EndRunHere(goals);
            NoteStatusEnd(goals, outcome, false, StatusEnd::Word(outcome));
        };
        auto const inPlaceRow = [](std::vector<StallRow> const& rows)
        {
            return std::any_of(rows.begin(), rows.end(),
                               [](StallRow const& row) { return std::string(row.note) == IN_PLACE_WORD; });
        };
        BotGoals looped = onRoute();
        std::vector<StallRow> rows;
        for (int end = 0; end < 5; ++end)
            leaves(looped, rise, rise, Outcome::Danger, false, rows);
        auto const noQuest = [](BotGoals const& goals)
        {
            return std::all_of(goals.failures.entries.begin(), goals.failures.entries.end(),
                               [](FailureBook::Entry const& entry)
                               { return entry.subject.kind == FailureBook::SubjectKind::Node; });
        };
        bool const sameDanger = rows.size() == 5 && rows[0].outcome == Outcome::Danger &&
                                looped.failures.entries.size() == 5 && noQuest(looped) && !inPlaceRow(rows) &&
                                GoalApply::MayStart(looped, hubRoute, NOW, 0);
        BotGoals moved = onRoute();
        std::vector<StallRow> movedRows;
        leaves(moved, rise, rise, Outcome::Danger, false, movedRows);
        leaves(moved, elsewhere, elsewhere, Outcome::Danger, false, movedRows);
        bool const anew = moved.run.running && movedRows.size() == 2;
        Check(sameDanger && anew,
              "PV3: five danger ends at one spot shut five nodes and no quest (CN.26), with no abandoned/in_place row "
              "and the route still startable; a danger end 30 yd "
              "away is a first one again (mutants: SpotEndOf without SameDanger, RemembersNode without SameDanger)");

        // Planner-5 PY17b: the second danger end at a spot shuts its node too. A second quest there, held in the log
        // (a field order), is no next stop for the block time; after it, it is one again. CN.26: a hand-in or a take
        // there stays open
        bool shutBoth = true;
        for (QuestOrderWord const word : {QuestOrderWord::Field, QuestOrderWord::HandIn})
        {
            QuestOrder const second = OrderAt(0, 0, word, {{20, 0, 3}});
            BotGoals twice = onRoute();
            TakePlan(twice, RouteOf({orders[1], orders[0], second}), 1000);
            std::vector<StallRow> twiceRows;
            leaves(twice, rise, rise, Outcome::Danger, false, twiceRows);
            leaves(twice, rise, rise, Outcome::Danger, false, twiceRows);
            TakePlan(twice, RouteOf({second, orders[2]}), 2000);
            auto const nextNode = [&twice](std::uint32_t at)
            {
                BotGoals probe = twice;
                NodeMemory const memory = AloneAt(probe, at);
                RouteNext const next = NextOrder(probe, [](QuestOrderNeed const&) { return true; }, memory);
                return next.step == RouteStep::Order ? next.order->node : 0u;
            };
            std::uint32_t const within = word == QuestOrderWord::Field ? orders[2].node : second.node;
            shutBoth = shutBoth && noQuest(twice) && nextNode(NOW + BLOCK - 1) == within &&
                       nextNode(NOW + BLOCK) == second.node;
        }
        Check(shutBoth,
              "PY17b: after two danger ends at a spot no plan of the block time works at the second end's node, a "
              "hand-in there goes on (mutant: RemembersNode without SameDanger)");

        // Planner-4 PW2, bot 694's shape: danger ended every order of the log within minutes. The bot runs out of
        // orders after one end each, and once the pauses passed the route has its quests again
        BotGoals lost = onRoute();
        std::vector<StallRow> lostRows;
        for (int end = 0; end < 9; ++end)
        {
            leaves(lost, rise, rise, Outcome::Danger, false, lostRows);
            clockMs += 20000;
        }
        auto const noOption = [&lost, &nodeNowMs]()
        {
            NodeMemory const memory = AloneAt(lost, nodeNowMs);
            return NextOrder(lost, [](QuestOrderNeed const&) { return true; }, memory).step != RouteStep::Order;
        };
        bool const allShut = lostRows.size() == orders.size() && noOption();
        nodeNowMs = NOW + BLOCK;
        plan(lost);
        Check(allShut && !noOption(),
              "PW2: a log whose every place one danger shut within minutes leaves no order, and after the pause the "
              "route has its quests again");
        nodeNowMs = NOW;

        // Planner-3 PV3 (PV.1): a refused start is no end in place. Three route orders in a row whose start a live
        // entry refuses where they began remember no node, count nothing and end the run with the route's key free
        // (the route starts again once the refusal lapsed: StartOption's NotYet); the same three ends with no
        // refusal there remember their nodes, which the book holds, so the route goes on (CN.69), and a walk that
        // failed far from where it began is no refused start
        BotGoals refusedBot = onRoute();
        std::vector<StallRow> refusedRows;
        for (int end = 0; end < 3; ++end)
            leaves(refusedBot, rise, rise, Outcome::Abandoned, true, refusedRows);
        BotGoals ranBot = onRoute();
        std::vector<StallRow> ranRows;
        for (int end = 0; end < 3; ++end)
            leaves(ranBot, rise, rise, Outcome::Abandoned, false, ranRows);
        BotGoals far = onRoute();
        far.spotEnds.begun = elsewhere;
        bool const farCounted = SpotEndOf(far, OrderFail::Unreached, true, 0, rise, LOG, clockMs) == SpotEnd::Counted;
        Check(refusedRows.empty() && !Stalls(refusedBot) && GoalApply::MayStart(refusedBot, hubRoute, NOW, 0) &&
                  ranRows.size() == 3 && !inPlaceRow(ranRows) && ranBot.run.running && farCounted,
              "PV3: three refused starts in a row block no node and not the route (the route is startable), three "
              "failed walks that ran block three nodes and not the route, and a failed walk 30 yd "
              "from its start is counted (mutant: SpotEndOf ignores refusedHere)");

        // Planner-8 PQ14 (PQ.10): the walk ended where every way out is refused. The order began 30 yd away, so PV3's
        // rule would count it; the spot failed, so no node is remembered, the route may start again and a goal of
        // another executor closes without a stall. Nothing that goes somewhere starts there meanwhile
        BotGoals shutIn = onRoute();
        shutIn.spotEnds.begun = elsewhere;
        SpotEnd const shutEnd = SpotEndOf(shutIn, OrderFail::Unreached, true, 7, rise, LOG, clockMs, true);
        SpotEnd const shutDanger = SpotEndOf(shutIn, OrderFail::Danger, true, 7, rise, LOG, clockMs, true);
        std::uint64_t const moveKey = GoalKey(GoalOf(GoalKind::MoveZone, 5, Source::Planner), Executor::Travel);
        auto const movesAndFails = [moveKey](bool shut)
        {
            BotGoals goals;
            goals.slot.Set(GoalOf(GoalKind::MoveZone, 5, Source::Planner));
            BeginRun(goals, moveKey, LOG);
            NoteStatusEnd(goals, Outcome::Abandoned, true, "abort:no_route", shut);
            EndRun(goals, LOG);
            return Stalls(goals);
        };
        Check(shutEnd == SpotEnd::Refused && !RemembersNode(shutEnd, false) && EndsRunHere(shutEnd) &&
                  shutDanger == SpotEnd::Danger && !movesAndFails(true) && movesAndFails(false),
              "PQ14: a walk that ends where every way out is refused books no node and no goal, wherever it began "
              "(mutant: SpotEndOf or NoteStatusEnd ignores shutIn)");
        // An errand asked from there is not booked either; one that ends so elsewhere is
        auto const errandBooked = [clockMs](Outcome outcome, char const* note, bool shut)
        {
            BotGoals goals;
            goals.slot.Set(GoalOf(GoalKind::Errand, 77, Source::Planner));
            NoteInterludeEnd(goals, GoalKind::Errand, outcome, {clockMs}, GoalApply::SpotFailed(outcome, note, shut));
            return !goals.failures.entries.empty();
        };
        Check(!errandBooked(Outcome::Abandoned, "abort:no_route", true) &&
                  !errandBooked(Outcome::Danger, "abort:way_blocked", true) &&
                  errandBooked(Outcome::Abandoned, "abort:no_route", false) &&
                  errandBooked(Outcome::Danger, "abort:danger", true) &&
                  errandBooked(Outcome::TimedOut, "timeout", true),
              "PQ14: an errand whose walk ends where every way out is refused is not booked (mutant: NoteInterludeEnd "
              "ignores spotFailed)");
        Check(GoalApply::WaitsForWayOut(Executor::Route, Goals::ErrandPurpose::None) &&
                  GoalApply::WaitsForWayOut(Executor::Travel, Goals::ErrandPurpose::None) &&
                  GoalApply::WaitsForWayOut(Executor::Grind, Goals::ErrandPurpose::None) &&
                  GoalApply::WaitsForWayOut(Executor::Errand, Goals::ErrandPurpose::Repair) &&
                  !GoalApply::WaitsForWayOut(Executor::Wait, Goals::ErrandPurpose::None) &&
                  !GoalApply::WaitsForWayOut(Executor::Ask, Goals::ErrandPurpose::None) &&
                  !GoalApply::WaitsForWayOut(Executor::Errand, Goals::ErrandPurpose::SickHearth) &&
                  !GoalApply::WaitsForWayOut(Executor::Errand, Goals::ErrandPurpose::BoundHearth),
              "PQ14: a goal that goes somewhere waits for the way out; a rest, a request and the stone home do not");

        // Planner-8 PQ14b (PQ.10): an order whose walk was given up at a creature. Its place was not reached until
        // travel's entry for that way ends, the same wait however often it is given up; no danger at the place, and
        // no end in place. As Planner::OnOrderEnd: the order's own end (danger) or a trip's word (OnOrderFailed)
        {
            constexpr std::uint32_t LINK_MS = 4 * 60 * 1000;
            constexpr FailureBook::Cause NOT_REACHED = FailureBook::Cause::NotReached;
            QuestOrder nodeless = orders[0];
            nodeless.node = 0;
            nodeless.word = QuestOrderWord::HandIn;
            auto const waits = [&onRoute](QuestOrder const& order, bool ownEnd)
            {
                BotGoals goals = onRoute();
                std::uint32_t nowMs = NOW;
                for (int round = 0; round < 3; ++round)
                {
                    TakePlan(goals, RouteOf({order}), 1000 + round);
                    auto const offered = [&goals](std::uint32_t at)
                    {
                        BotGoals probe = goals;
                        NodeMemory const memory = AloneAt(probe, at);
                        return NextOrder(
                                   probe, [](QuestOrderNeed const&) { return true; }, memory)
                                   .step == RouteStep::Order;
                    };
                    if (!offered(nowMs))
                        return false;
                    NextOrder(goals, [](QuestOrderNeed const&) { return true; }, AloneAt(goals, nowMs));
                    FailedAt at = FailedWhen(LOG, nowMs);
                    at.wayBlocked = true;
                    at.endsMs = at.gameMs + LINK_MS;
                    bool const row = ownEnd ? EndRouteOrder(goals, order, QuestOrderEnd::Danger, at, true)
                                            : FailRouteOrder(goals, order, Outcome::Danger, "abort:way_blocked", at);
                    TakePlan(goals, RouteOf({order}), 2000 + round);
                    if (!row || !SaysWayBlocked(goals.stallRow->note) || offered(nowMs + LINK_MS - 1) ||
                        !offered(nowMs + LINK_MS) || goals.failures.entries.size() != 1 ||
                        (order.node && goals.failures.entries[0].cause != NOT_REACHED))
                        return false;
                    nowMs += LINK_MS + 1000;
                }
                // A failure of another kind after it is a first one
                NextOrder(goals, [](QuestOrderNeed const&) { return true; }, AloneAt(goals, nowMs));
                EndRouteOrder(goals, order, QuestOrderEnd::Time, FailedWhen(LOG, nowMs), false);
                return goals.failures.entries.size() == 1 && goals.failures.entries[0].untilMs == nowMs + BLOCK;
            };
            Check(waits(orders[0], true) && waits(orders[0], false) && waits(nodeless, true),
                  "PQ14b: an order given up at a creature is offered again at the end of travel's entry for that way, "
                  "three times in a row with the same wait, one at no node too (mutant: RememberOrder without given)");
            SpotEnd const blocked =
                SpotEndOf(shutIn, FailOfEnd(QuestOrderEnd::Danger, true, true), false, 7, rise, LOG, clockMs);
            BotGoals goal;
            goal.slot.Set(GoalOf(GoalKind::MoveZone, 5, Source::Planner));
            BeginRun(goal, moveKey, LOG);
            BotGoals fought = goal;
            NoteStatusEnd(goal, Outcome::Danger, true, "abort:way_blocked", true);
            NoteStatusEnd(fought, Outcome::Danger, true, "abort:danger", true);
            EndRun(goal, LOG);
            EndRun(fought, LOG);
            Check(blocked == SpotEnd::Counted && RemembersNode(blocked, true) &&
                      FailOfEnd(QuestOrderEnd::Danger, true) == OrderFail::Danger &&
                      FailOfEnd(QuestOrderEnd::Dry, true, true) == OrderFail::Dry &&
                      FailOfOutcome(Outcome::Danger) == OrderFail::Danger && !Stalls(goal) && Stalls(fought),
                  "PQ14b: a way given up is a place not reached, a fight's danger stays danger, and a shut-in search "
                  "after a way given up stalls no goal (mutants: FailOfEnd or NoteStatusEnd ignores the word)");
            Check(SaysWayBlocked("way_blocked") && SaysWayBlocked("abort:way_blocked") &&
                      SaysWayBlocked("refused:way_blocked") && !SaysWayBlocked("abort:danger") &&
                      !SaysWayBlocked(nullptr),
                  "PQ14b: the words of a walk given up at a creature");
        }

        // Planner-3 PV3 (PV.1): a fallback status asks a plan every FALLBACK_ASK_MS, and a blocked key that lapsed
        // can start at the next one
        BotGoals idle = onRoute();
        StallGoal(idle, hubRoute, NOW, 0);
        NoteFallback(idle, Fallback::Stalled, NOW);
        Check(!FallbackAskDue(false, 60000) && !FallbackAskDue(true, FALLBACK_ASK_MS - 1) &&
                  FallbackAskDue(idle.inFallback, FALLBACK_ASK_MS) && FALLBACK_ASK_MS < FALLBACK_STATUS_MS &&
                  !GoalApply::MayStart(idle, hubRoute, NOW + FALLBACK_ASK_MS, 0) &&
                  GoalApply::MayStart(idle, hubRoute, NOW + BLOCK + FALLBACK_ASK_MS, 0),
              "PV3: a bot in a fallback status asks a plan from FALLBACK_ASK_MS after its last job, well before the "
              "status's bound, and its route starts at the first ask after the block lapsed (mutant: no ask)");
    }

    // WT63e: the planner's bag order buys once (WT63c review: an order bought at every stop) and alone
    {
        BotGoals goals;
        Active bag = GoalOf(Goals::GoalKind::BuyBag, 4498, Source::Planner);
        goals.slot.Set(bag);
        bool const ordered = OrderedBagOf(goals) == 4498;
        goals.facts.Note(Goals::ErrandPurpose::Bag);
        Check(ordered && OrderedBagOf(goals) == 0,
              "after its purchase the order names no bag (mutant: every stop "
              "buys)");
        BotGoals bridge;
        bridge.slot.Set(GoalOf(Goals::GoalKind::BuyBag, 4498, Source::Bridge));
        BotGoals grind;
        grind.slot.Set(GoalOf(Goals::GoalKind::Grind, 4498, Source::Planner));
        Check(OrderedBagOf(bridge) == 0 && OrderedBagOf(grind) == 0, "only the planner's bag purchase orders a bag");
    }

    std::printf("goal apply selftest: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
