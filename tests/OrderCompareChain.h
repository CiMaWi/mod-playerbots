/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The chain of tests/order-compare-selftest.cpp, included once for each side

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
        else if (goals.route.running && (LoneTrip(goals) || goals.route.state.AwaitsPlan()) && random.Percent(10))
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
    bool GroupTrip() const { return runs && trip && goals.route.running && !LoneTrip(goals); }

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
        if (goals.route.running && !LoneTrip(goals) && random.Percent(40))  // plans often keep the order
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
            if (LeftTrip(goals) && route.running && random.Percent(70))  // EndLeftTrip
            {
                LeftTrip(goals) = 0;
                NoteReplacedEnd(goals, true);
                QuestOrder const order = *route.running;
                EndRouteOrder(goals, order, QuestOrderEnd::Replaced, Now(), false);
            }
            goals.run.outside = random.Percent(55);
            goals.run.judged = !goals.run.outside;
            goals.run.danger = random.Percent(20);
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
            // A hand-in of the bot's own far goal can end as replaced too: a status that ended without its own word
            bool const replaced = OrderReplaced(goals) || (LoneTrip(goals) && random.Percent(20));
            NoteReplacedEnd(goals, replaced);
            QuestOrderEnd const end = replaced ? QuestOrderEnd::Replaced : ENDS[random.Below(ENDS.size())];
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
        if (LoneTrip(goals))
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
        Given const next = said = StepToStop(goals, order, random.Percent(30), Now());
        if (next.step == 'F')
        {
            EndRouteOrder(goals, order, QuestOrderEnd::Time, Now(), false);
            return;
        }
        bool const onTrip = next.step == 'T';
        if (random.Percent(15))
        {
            if (onTrip)
                StopTripNotStarted(goals);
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
            Given const next = said = StepAlone(goals, FAR_PLACES + 1, memory, there, Now());
            if (next.step == 'D')
                return;
            bool const refused = random.Percent(20);
            if (next.step == 'T')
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
            if (next.step == 'O')
                return;
        }
    }

    Given said;  // the last far step
    Random random;
    BotGoals goals;
    std::uint32_t map{0};
    std::uint32_t openQuests{(1U << QUESTS) - 1};
    bool runs{false};             // a status holds the running order or the trip
    bool trip{false};             // that status is a far goal's or the group's trip
    std::uint64_t asideWrong{0};  // orders left and not set aside, or begun and still set aside
};

// What the readers say after a step
std::vector<std::int64_t> AnswersOf(Chain& chain)
{
    BotGoals& goals = chain.goals;
    auto const& route = goals.route;
    auto const node = [](std::optional<QuestOrder> const& order)
    { return order ? static_cast<std::int64_t>(order->node * 64 + static_cast<unsigned>(order->stop)) : -1; };
    std::int64_t needs = 0;
    if (route.running)
        for (QuestOrderNeed const& need : route.running->expected)
            needs = needs * 31 + need.quest;
    UnderWay const way = UnderWayOf(goals, {chain.runs, false, false});
    std::vector<std::int64_t> answers{node(route.running),
                                      needs,
                                      static_cast<std::int64_t>(route.next),
                                      static_cast<std::int64_t>(route.why),
                                      route.left.has_value(),
                                      route.provisional,
                                      static_cast<std::int64_t>(route.heldAt),
                                      OrderUnderWay(goals),
                                      OrderReplaced(goals),
                                      static_cast<std::int64_t>(route.state.goal),
                                      static_cast<std::int64_t>(route.state.order),
                                      static_cast<std::int64_t>(route.state.leave),
                                      route.state.aside,
                                      goals.run.judged,
                                      goals.run.danger,
                                      goals.ownEnd ? static_cast<std::int64_t>(*goals.ownEnd) : -1,
                                      goals.ownEndReached,
                                      static_cast<std::int64_t>(goals.unfitEvents.size()),
                                      AwaitsPlan(goals),
                                      OnFarTrip(goals),
                                      LeftTrip(goals),
                                      EndsLeftTrip(goals, LeftTrip(goals), false),
                                      FieldOrderNode(goals),
                                      way.node,
                                      goals.planUsed,
                                      goals.orderEnded,
                                      goals.checkpoint,
                                      goals.slot.Query().target,
                                      static_cast<std::int64_t>(goals.run.key),
                                      goals.routeDues.rowDue,
                                      goals.routeDues.switchWaits,
                                      static_cast<std::int64_t>(goals.failures.entries.size()),
                                      StallOf(goals),
                                      static_cast<std::int64_t>(chain.asideWrong),
                                      chain.runs,
                                      chain.trip,
                                      chain.map,
                                      static_cast<std::int64_t>(chain.random.state)};
    answers.insert(answers.end(), {chain.said.step, chain.said.node, chain.said.arrivedNow, chain.said.trips});
    for (auto const& entry : goals.failures.entries)
        answers.push_back(static_cast<std::int64_t>(EntryOf(entry)));
    AddTrip(goals, answers);
    std::optional<QuestOrderEnd> const ownEnd = std::exchange(goals.ownEnd, QuestOrderEnd::Done);
    goals.ownEndReached = true;
    answers.push_back(AsksAtStatusEnd(goals, StatusEnd::Outcome::Finished));
    goals.ownEnd = ownEnd;
    return answers;
}
