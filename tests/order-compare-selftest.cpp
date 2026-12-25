/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Consolidation-4 CN25c2: the route goal with one state (GoalInterface.h) against the notes of before
// (OrderCompareOld.h, a copy of that header under Planner::OldApply). Both sides play the same random chains, and every
// reader's answer is compared after each step. Deleted with the next commit

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "GoalInterface.h"
#include "OrderCompareOld.h"

namespace
{
using namespace Planner;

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

namespace Before
{
using namespace Planner::OldApply;

std::int64_t lastLook = 0;  // the readers' answer right after the newest plan's take

bool AtTargetEnd(BotGoals const& goals) { return goals.route.toTargetEnd && goals.route.held && goals.route.running; }
bool Waits(BotGoals const& goals) { return goals.route.awaits; }
void EndTarget(BotGoals& goals) { TargetEnded(goals.route); }
void Break(BotGoals& goals) { BreakOrder(goals.route); }
void Begin(BotGoals& goals, bool again, bool asked, bool moved) { NoteOrderBegun(goals.route, again, asked, moved); }
void TripBegun(BotGoals&) {}
void Drop(BotGoals& goals) { goals.route.running.reset(); }
RouteGoal& Dues(BotGoals& goals) { return goals.route; }
void Take(BotGoals& goals, std::shared_ptr<Goals::GoalPlan const> plan, OrderAtPlan at)
{
    TakePlan(goals, std::move(plan), 1000, std::move(at));
    RouteGoal const& route = goals.route;
    lastLook = static_cast<std::int64_t>(route.given) * 1000 + route.goesOn * 500 +
               static_cast<std::int64_t>(KeptBy(goals)) * 100 +
               static_cast<std::int64_t>(KeptMinutes(goals).value_or(0.0f));
}

#include "OrderCompareChain.h"
}  // namespace Before

namespace After
{
using namespace Planner::GoalApply;

std::int64_t lastLook = 0;

bool AtTargetEnd(BotGoals const& goals) { return goals.route.state.leave == OrderLeave::AtTargetEnd; }
bool Waits(BotGoals const& goals) { return goals.route.state.AwaitsPlan(); }
void EndTarget(BotGoals& goals) { TargetEnded(goals); }
void Break(BotGoals& goals) { BreakOrder(goals); }
void Begin(BotGoals& goals, bool again, bool asked, bool moved) { NoteOrderBegun(goals, again, asked, moved); }
void TripBegun(BotGoals& goals) { TellOrder(goals, OrderEvent::TripStarted); }
void Drop(BotGoals& goals) { DropOrder(goals); }
RouteDues& Dues(BotGoals& goals) { return goals.routeDues; }
void Take(BotGoals& goals, std::shared_ptr<Goals::GoalPlan const> plan, OrderAtPlan at)
{
    PlanLook const look = TakePlan(goals, std::move(plan), 1000, std::move(at));
    lastLook = static_cast<std::int64_t>(look.given) * 1000 + look.goesOn * 500 +
               static_cast<std::int64_t>(KeptBy(goals, look)) * 100 +
               static_cast<std::int64_t>(KeptMinutes(goals, look).value_or(0.0f));
}

#include "OrderCompareChain.h"
}  // namespace After
}  // namespace

int main()
{
    constexpr std::uint32_t SEEDS = 6000;
    constexpr std::uint32_t STEPS = 500;
    std::uint64_t steps = 0;
    std::uint64_t wrong = 0;
    std::uint64_t unfit = 0;
    std::string first;
    for (std::uint32_t seed = 1; seed <= SEEDS; ++seed)
    {
        Before::Chain before(seed);
        After::Chain after(seed);
        for (std::uint32_t step = 0; step < STEPS; ++step)
        {
            before.Step();
            after.Step();
            ++steps;
            for (GoalApply::UnfitEvent const& event : after.goals.unfitEvents)
            {
                ++unfit;
                if (first.empty())
                    first =
                        std::string("unfit ") + OrderEventName(event.event) + " from " + OrderPhaseName(event.phase);
            }
            after.goals.unfitEvents.clear();
            std::vector<std::int64_t> const old = Before::AnswersOf(before);
            std::vector<std::int64_t> const now = After::AnswersOf(after);
            if (old == now)
                continue;
            ++wrong;
            if (first.empty())
                for (std::size_t index = 0; index < old.size(); ++index)
                    if (old[index] != now[index])
                        first += " answer " + std::to_string(index) + ": " + std::to_string(old[index]) + " now " +
                                 std::to_string(now[index]);
            break;  // the chains have parted
        }
    }
    std::printf("order compare selftest: %llu steps, %llu chains part, %llu unfit events%s\n",
                static_cast<unsigned long long>(steps), static_cast<unsigned long long>(wrong),
                static_cast<unsigned long long>(unfit), first.c_str());
    std::printf("%d passed, %d failed\n", (wrong == 0) + (unfit == 0), (wrong != 0) + (unfit != 0));
    return wrong || unfit ? 1 : 0;
}
