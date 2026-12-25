/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Consolidation-4 CN25e: one far trip (GoalInterface.h, NextFar) against the two machines of before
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

// A far step's answer: D done, O the order, S a hand-in, T the trip, F failed (a member's)
struct Given
{
    char step{'D'};
    std::uint32_t node{0};
    std::optional<QuestOrder> order;
    bool arrivedNow{false};
    std::uint8_t trips{0};
};

std::int64_t HashOf(std::string const& text) { return static_cast<std::int64_t>(std::hash<std::string>{}(text)); }

// The newest failure row; its three words are what the ruling keeps apart for the two kinds
template <typename Goals>
std::int64_t StallOf(Goals const& goals)
{
    if (!goals.stallRow)
        return 0;
    return HashOf(goals.stallRow->note + std::to_string(static_cast<int>(goals.stallRow->outcome)) + " " +
                  std::to_string(goals.stallRow->node) + (goals.stallRow->judged ? "j" : ""));
}

std::int64_t EntryOf(FailureBook::Entry const& entry)
{
    return HashOf(std::to_string(static_cast<int>(entry.cause)) + " " + std::to_string(entry.subject.id) + " " +
                  std::to_string(entry.repeats) + " " + std::to_string(entry.untilMs));
}

char LetterOf(int step) { return "DOTSF"[step]; }

namespace Before
{
using namespace Planner::OldApply;

bool LoneTrip(BotGoals const& goals) { return goals.route.farOrder.has_value(); }
std::uint32_t& LeftTrip(BotGoals& goals) { return goals.route.tripLeft; }
void NoteReplacedEnd(BotGoals const&, bool) {}
void StopTripNotStarted(BotGoals& goals) { FarStopTripNotStarted(goals); }

Given StepAlone(BotGoals& goals, std::uint32_t node, NodeMemory const& memory, bool there, FailedAt const& at)
{
    std::uint8_t const trips = goals.route.farTrips;  // StartFar read it before the step
    RouteNext const next = NextFar(goals, node, memory, [there](QuestOrder const&) { return there; }, at);
    Given given;
    given.step = LetterOf(static_cast<int>(next.step));
    if (next.order)
        given.order = *next.order;
    given.arrivedNow = next.step == RouteStep::Order;
    given.trips = given.arrivedNow ? trips : next.step == RouteStep::Trip ? goals.route.farTrips : 0;
    given.node = given.order ? given.order->node : 0;
    return given;
}

Given StepToStop(BotGoals& goals, QuestOrder const& order, bool there, FailedAt const&)
{
    FarStopNext const next = NextFarStop(goals, order, there);
    char const step = next.step == FarStopStep::Trip ? 'T' : next.step == FarStopStep::Order ? 'O' : 'F';
    return {step, order.node, order, next.arrivedNow, next.trips};
}

void AddTrip(BotGoals const& goals, std::vector<std::int64_t>& answers)
{
    RouteGoal const& route = goals.route;
    bool const lone = route.farOrder.has_value();
    answers.insert(answers.end(),
                   {lone ? route.farTrips : route.farStopTrips, !lone && route.farStopArrived,
                    lone ? route.farOrder->node : 0, static_cast<std::int64_t>(lone ? route.farStop : 0),
                    static_cast<std::int64_t>(lone ? route.farStops.size() : 0), lone ? route.stopGiven : 0});
}

#include "OrderCompareChain.h"
}  // namespace Before

namespace After
{
using namespace Planner::GoalApply;

enum Branch : std::size_t
{
    HAND_IN_GIVEN,
    HAND_IN_PASSED,
    HAND_IN_THRICE,
    LONE_BY_STATUS,
    LONE_BY_YARDS,
    LONE_FAILED_SHORT,
    LONE_FAILED_BOUND,
    LONE_NOT_TAKEN,
    LONE_REPLACED_END,
    STOP_BY_STATUS,
    STOP_BY_YARDS,
    STOP_THERE_AGAIN,
    STOP_FAILED_SHORT,
    STOP_FAILED_BOUND,
    STOP_NOT_STARTED,
    STOP_NEW_NODE,
    STOP_REPLACED,
    BRANCHES
};
constexpr std::array<char const*, BRANCHES> BRANCH_NAMES{"hand-in given",
                                                         "hand-in passed over",
                                                         "hand-in given 3 times",
                                                         "alone: arrived by status",
                                                         "alone: arrived by yards",
                                                         "alone: failed short",
                                                         "alone: failed at the bound",
                                                         "alone: not taken",
                                                         "alone: a hand-in ended as replaced",
                                                         "group: arrived by status",
                                                         "group: arrived by yards",
                                                         "group: there again",
                                                         "group: failed short",
                                                         "group: failed at the bound",
                                                         "group: trip not started",
                                                         "group: a new stop",
                                                         "group: replaced with trips given"};
std::array<std::uint64_t, BRANCHES> met{};

bool LoneTrip(BotGoals const& goals) { return goals.route.trip.alone; }
std::uint32_t& LeftTrip(BotGoals& goals) { return goals.route.trip.left; }
void NoteReplacedEnd(BotGoals const& goals, bool replaced)
{
    met[LONE_REPLACED_END] += replaced && goals.route.trip.alone;
    met[STOP_REPLACED] += replaced && !goals.route.trip.alone && goals.route.trip.trips > 0;
}
void StopTripNotStarted(BotGoals& goals)
{
    ++met[STOP_NOT_STARTED];
    FarTripNotStarted(goals);
}

Given GivenOf(RouteNext const& next)
{
    Given given;
    given.step = LetterOf(static_cast<int>(next.step));
    if (next.order)
        given.order = *next.order;
    given.node = given.order ? given.order->node : 0;
    given.arrivedNow = next.arrivedNow;
    given.trips = next.trips;
    return given;
}

Given StepAlone(BotGoals& goals, std::uint32_t node, NodeMemory const& memory, bool there, FailedAt const& at)
{
    if (!goals.route.trip.alone && !TakeFarOrder(goals, node, memory))
    {
        ++met[LONE_NOT_TAKEN];
        return {};
    }
    FarTrip const before = goals.route.trip;
    Given const given = GivenOf(NextFar(goals, memory, there, at));
    FarTrip const& trip = goals.route.trip;
    met[HAND_IN_GIVEN] += given.step == 'S' && trip.handInGiven == 1;
    met[HAND_IN_THRICE] += given.step == 'S' && trip.handInGiven == 3;
    met[HAND_IN_PASSED] += trip.nextHandIn > before.nextHandIn + (given.step == 'S');
    met[LONE_BY_STATUS] += given.step == 'O' && !there;
    met[LONE_BY_YARDS] += given.step == 'O' && there;
    met[LONE_FAILED_SHORT] += given.step == 'D' && before.trips < 3;
    met[LONE_FAILED_BOUND] += given.step == 'D' && before.trips == 3;
    return given;
}

Given StepToStop(BotGoals& goals, QuestOrder const& order, bool there, FailedAt const& at)
{
    FarTrip const before = goals.route.trip;
    met[STOP_NEW_NODE] += before.order && before.order->node != order.node && (before.trips || before.arrived);
    TakeFarStop(goals, order);
    Given given = GivenOf(NextFar(goals, {}, there, at));
    if (given.step == 'F')  // the caller has the order itself
    {
        given.order = order;
        given.node = order.node;
    }
    met[STOP_BY_STATUS] += given.step == 'O' && !there;
    met[STOP_BY_YARDS] += given.step == 'O' && there && given.arrivedNow;
    met[STOP_THERE_AGAIN] += given.step == 'O' && !given.arrivedNow;
    met[STOP_FAILED_SHORT] += given.step == 'F' && given.trips < 3;
    met[STOP_FAILED_BOUND] += given.step == 'F' && given.trips == 3;
    return given;
}

void AddTrip(BotGoals const& goals, std::vector<std::int64_t>& answers)
{
    FarTrip const& trip = goals.route.trip;
    answers.insert(answers.end(), {trip.trips, trip.arrived, trip.alone ? trip.order->node : 0,
                                   static_cast<std::int64_t>(trip.nextHandIn),
                                   static_cast<std::int64_t>(trip.handIns.size()), trip.handInGiven});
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
    int unmet = 0;
    for (std::size_t branch = 0; branch < After::BRANCHES; ++branch)
    {
        std::printf("  %s: %llu\n", After::BRANCH_NAMES[branch], static_cast<unsigned long long>(After::met[branch]));
        unmet += After::met[branch] < 100;
    }
    int const failed = (wrong != 0) + (unfit != 0) + (unmet != 0);
    std::printf("%d passed, %d failed\n", 3 - failed, failed);
    return failed ? 1 : 0;
}
