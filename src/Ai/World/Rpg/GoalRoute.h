/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALROUTE_H
#define _PLAYERBOT_GOALROUTE_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "FieldMap.h"
#include "GoalModel.h"
#include "NodeOffers.h"
#include "NodeRoute.h"
#include "NodeTargets.h"
#include "PlannerRouteCost.h"
#include "PlannerSnapshot.h"
#include "QuestCircuit.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestRoute.h"
#include "QuestTakeRules.h"

// The quest route for a plan of goals (questing plan WQ18a, WQ.43 point 4): what Goals::PlanGoals calls to build the
// route of a bot that is not held on the circuit. It stands after GoalModel.h and QuestRoute.h, which the goal model
// cannot include (QuestFields.h includes it). From the snapshot's log and the quests the take rules allow the bot on
// its map it asks Route::Build over the job's field map, far stops priced by the job's route search, and hands the
// plan on as the goal model's plain data with the risk of its first stop. Questing-2 QS24c: the build on the travel
// graph's nodes beside it (NodeRoute::Build, each step's search the job's), which the planner job calls and the cost
// bench times (QS24d); the cells' build stays until QS27 deletes the cell code. Pure rules for a planner worker: no
// game header, no config, no state. tests/node-route-selftest.cpp proves the node build,
// tests/quest-route-bench-selftest.cpp measures it
namespace Planner
{
namespace GoalRoute
{
// A part of the build as its caller times it (questing WQ18b part 3: the service's PerfMonitor rows, where a goals
// job's route time goes; a harness hands none in and no clock is read). Questing-2 QS21: the stops' part split in
// four (QuestFields::RouteMeter), each reported once per build
using PartTimer = std::function<void(char const* part, std::uint64_t micros)>;
constexpr char const* PART_NEEDS = "planner route needs";    // the log's needs and the takes listed
constexpr char const* PART_STOPS = "planner route stops";    // the stops chosen, with their walk searches
constexpr char const* PART_LIST = "planner route list";      // of the stops: the centres listed
constexpr char const* PART_OFFERS = "planner route offers";  // of the stops: the centres' offers and ranking
constexpr char const* PART_PRICE = "planner route price";    // of the stops: the candidates priced, searches in
constexpr char const* PART_CHOOSE = "planner route choose";  // of the stops: the choice and the log advanced
constexpr char const* PART_SEARCH = "planner route search";  // of the stops on nodes: the steps' searches (QS24c)

// Questing-2 QS24c: on nodes the takes are listed from every giver of the bot's map, more yards than a map spans
// (QuestIndex::GiversNear keeps to the map's giver bounds): the search's bound decides which of them are reached
constexpr float WHOLE_MAP_YARDS = 40000.0f;

// The job's route search as the route's walk function: both ends at the bot's height (an order names the middle of a
// cell, which has none; the search snaps its ends to the graph). None for no way and for a place past the job's
// searches; the latter are counted in `capped`
inline Route::Walk WalkOf(TravelCost const& travel, std::uint32_t mapId, float z, std::uint32_t& capped)
{
    if (!travel)
        return {};
    return [&travel, mapId, z, &capped](float fromX, float fromY, float toX, float toY) -> std::optional<float>
    {
        float const seconds = travel({mapId, fromX, fromY, z}, {mapId, toX, toY, z});
        if (std::isfinite(seconds) && seconds >= 0.0f)
            return seconds / QuestFields::SECONDS_PER_MINUTE;
        capped += seconds == TRAVEL_CAPPED ? 1 : 0;
        return std::nullopt;
    };
}

// The route of the bot on its map. The needs are the log's open objectives and ready quests and the takes
// of the quests given on the map that the take rules allow the bot (no elite or group quest,
// none it gave up): within the route's near radius, or within its far reach when the job prices far stops. The closed
// cells are the situation's. The walk function's calls are the first of the job's searches after the class quests'.
// WQ18b part 3: of the takes beyond the near radius only those QuestFields::FarTakeCandidates lists.
// QS21: with a timer or a meter the build's parts are timed (the meter's, else one of its own) and the timer gets each
// part once; with neither no clock is read
inline Goals::RoutePlan Build(FieldMap const& map, Snapshot const& bot, CircuitContext const& context,
                              Goals::Model const& model, Goals::Situation const& situation, PartTimer const& timer = {},
                              QuestFields::RouteMeter* meter = nullptr)
{
    using Meter = QuestFields::RouteMeter;
    Goals::RoutePlan result;
    if (!context.quests || !Goals::Finite(bot.position))
        return result;
    std::optional<Meter> own;
    if (!meter && timer)
        meter = &own.emplace();
    if (meter)
        meter->Start();
    QuestIndex const& index = *context.quests;
    float const questItemShare =  // questing WQ44
        bot.bagSlots ? static_cast<float>(std::min(bot.questItemSlots, bot.bagSlots)) / bot.bagSlots : 0.0f;
    QuestFields::Pricing const pricing{context.weights, context.unlockBonus, questItemShare, bot.level, bot.race,
                                       bot.cls,         bot.upgrades};
    std::vector<QuestFields::Need> needs =
        QuestFields::Needs(index, bot.quests, bot.team, pricing, bot.groupSize, situation.givenUpQuests);

    std::vector<std::uint32_t> inLog;
    for (QuestSlot const& slot : bot.quests)
        if (slot.quest)
            inLog.push_back(slot.quest);
    std::sort(inLog.begin(), inLog.end());
    std::vector<std::uint64_t> closed = situation.closedCells;
    std::sort(closed.begin(), closed.end());
    std::uint32_t cappedWalks = 0;

    Route::Ask ask;
    ask.mapId = bot.position.map;
    ask.x = bot.position.x;
    ask.y = bot.position.y;
    ask.level = bot.level;
    ask.team = bot.team;
    ask.deadly = &context.deadly;
    ask.runSpeed = model.runSpeed;
    ask.caution = model.cautionWeight;
    ask.groupSize = bot.groupSize;
    ask.givenUp = situation.givenUpQuests;
    ask.closed = closed;
    ask.pricing = pricing;
    ask.walk = WalkOf(context.travel, ask.mapId, bot.position.z, cappedWalks);

    Take::Facts const facts{.race = bot.race,
                            .level = bot.level,
                            .eliteGroup = false,
                            .rewarded = bot.rewardedQuests,
                            .inLog = inLog,
                            .givenUp = situation.givenUpQuests,
                            .takeable = bot.takeable};
    std::vector<std::uint32_t> candidates = QuestFields::TakeCandidates(index, ask.mapId, ask.x, ask.y, ask.radius);
    if (ask.walk)
    {
        std::vector<std::uint32_t> const beyond =
            QuestFields::FarTakeCandidates(index, facts, ask.mapId, ask.x, ask.y, ask.radius, candidates, pricing);
        candidates.insert(candidates.end(), beyond.begin(), beyond.end());
    }
    for (QuestFields::Need& take : QuestFields::TakeNeeds(index, facts, ask.mapId, candidates, pricing))
        needs.push_back(std::move(take));
    if (meter)
    {
        meter->Lap(Meter::NEEDS);
        meter->logSlots += static_cast<std::uint32_t>(inLog.size());
        meter->needs += static_cast<std::uint32_t>(needs.size());
        meter->takeCandidates += static_cast<std::uint32_t>(candidates.size());
        ask.meter = meter;
    }

    Route::Plan const built = Route::Build(map, index, needs, ask);
    result.orders.reserve(built.stops.size());
    for (Route::Stop const& stop : built.stops)
        result.orders.push_back(stop.order);
    result.worth = built.worth;
    result.minutes = built.minutes;
    result.walkCalls = built.walkCalls;
    // A place past the job's searches is no gap of the map: the route counts it with what its own budget left out
    std::uint32_t const gaps = static_cast<std::uint32_t>(built.gaps.size());
    result.gaps = gaps - std::min(gaps, cappedWalks);
    result.capped = built.capped + cappedWalks;
    result.deadlyFields = built.deadly;
    if (!built.stops.empty())
    {
        if (meter)
            meter->Lap(Meter::CHOOSE);
        result.risk =
            QuestFields::FieldOffer(map, needs, built.stops.front().order.cell, Route::Detail::AskAt(ask, ask.x, ask.y))
                .risk;
        if (meter)
        {
            meter->Lap(Meter::OFFERS);
            ++meter->offers;
        }
    }
    if (meter)
    {
        meter->Lap(Meter::CHOOSE);
        meter->stops += static_cast<std::uint32_t>(built.stops.size());
    }
    if (timer)
    {
        timer(PART_NEEDS, meter->Micros(Meter::NEEDS));
        timer(PART_STOPS, meter->StopsMicros());
        timer(PART_LIST, meter->Micros(Meter::LIST));
        timer(PART_OFFERS, meter->Micros(Meter::OFFERS));
        timer(PART_PRICE, meter->Micros(Meter::PRICE));
        timer(PART_CHOOSE, meter->Micros(Meter::CHOOSE));
    }
    return result;
}

// Questing-2 QS24d: the route's depth, today's constants unless the cost bench asks another to print what depth buys
// (decision QS.17); the planner job hands in none
struct Depth
{
    std::size_t maxStops{Route::MAX_STOPS};
    float horizonMinutes{Route::HORIZON_MINUTES};  // a stop is added while the route before it is shorter
    float boundMinutes{NodeRoute::BOUND_MINUTES};  // each step's search
};

// Questing-2 QS24c: the route of the bot on its map over the travel graph's nodes (NodeRoute::Build; decisions QS.16,
// QS.17). The needs are the log's open objectives and ready quests and the takes the take rules allow the bot of every
// quest given on its map (no radius and no far list: a node beyond each step's bound is no candidate). Each step's
// search is the caller's, from the bot at its point and height, then from the stop before; the ask's run speed is the
// one the search walks at, so the ender at place reads the search's seconds as yards (NodeSearchSpeed). The gap is
// `unreached`; no risk is read (DP.23: the danger is the search's and awareness's). The meter, the caller's or one of
// its own, counts the steps' loops, the takes asked and the nodes refused for their ground; with a timer the needs,
// the search, the listing, the offers and the choice are timed and each reported once per build (this build's share
// of a caller's meter). A failed first search or no search gives no route, a later failed search one cut short. The
// depth is the stops, horizon and bound
inline Goals::RoutePlan Build(TravelGraph const& graph, NodeTargets const& targets, NodeRoute::Search const& search,
                              Snapshot const& bot, CircuitContext const& context, Goals::Situation const& situation,
                              PartTimer const& timer = {}, NodeRoute::Meter* meter = nullptr, Depth const& depth = {})
{
    using Meter = NodeRoute::Meter;
    Goals::RoutePlan result;
    if (!context.quests || !search || !Goals::Finite(bot.position))
        return result;
    Meter own;
    if (!meter)
        meter = &own;
    std::array<std::uint64_t, Meter::PARTS> const nanosBefore = meter->nanos;
    std::uint32_t const deadlyBefore = meter->deadlyNodes;
    std::optional<Meter::Clock::time_point> begun;
    if (timer)
        begun = Meter::Clock::now();
    QuestIndex const& index = *context.quests;
    float const questItemShare =  // questing WQ44
        bot.bagSlots ? static_cast<float>(std::min(bot.questItemSlots, bot.bagSlots)) / bot.bagSlots : 0.0f;
    QuestFields::Pricing const pricing{context.weights, context.unlockBonus, questItemShare, bot.level, bot.race,
                                       bot.cls,         bot.upgrades};
    std::vector<QuestFields::Need> needs =
        QuestFields::Needs(index, bot.quests, bot.team, pricing, bot.groupSize, situation.givenUpQuests);

    std::vector<std::uint32_t> inLog;
    for (QuestSlot const& slot : bot.quests)
        if (slot.quest)
            inLog.push_back(slot.quest);
    std::sort(inLog.begin(), inLog.end());
    std::vector<std::uint64_t> closed = situation.closedCells;
    std::sort(closed.begin(), closed.end());

    NodeRoute::Ask ask;
    ask.mapId = bot.position.map;
    ask.x = bot.position.x;
    ask.y = bot.position.y;
    ask.z = bot.position.z;
    ask.level = bot.level;
    ask.team = bot.team;
    ask.deadly = &context.deadly;
    ask.runSpeed = NodeSearchSpeed(bot.route);
    ask.groupSize = bot.groupSize;
    ask.givenUp = situation.givenUpQuests;
    ask.closed = closed;
    ask.pricing = pricing;
    ask.meter = meter;
    ask.maxStops = depth.maxStops;
    ask.horizonMinutes = depth.horizonMinutes;
    ask.boundMinutes = depth.boundMinutes;

    Take::Facts const facts{.race = bot.race,
                            .level = bot.level,
                            .eliteGroup = false,
                            .rewarded = bot.rewardedQuests,
                            .inLog = inLog,
                            .givenUp = situation.givenUpQuests,
                            .takeable = bot.takeable};
    std::vector<std::uint32_t> const candidates =
        QuestFields::TakeCandidates(index, ask.mapId, ask.x, ask.y, WHOLE_MAP_YARDS);
    for (QuestFields::Need& take : QuestFields::TakeNeeds(index, facts, ask.mapId, candidates, pricing))
        needs.push_back(std::move(take));
    meter->takes += static_cast<std::uint32_t>(candidates.size());
    std::uint64_t needsMicros = 0;
    if (begun)
        needsMicros = static_cast<std::uint64_t>(std::max<long long>(
            std::chrono::duration_cast<std::chrono::microseconds>(Meter::Clock::now() - *begun).count(), 0));

    NodeRoute::Plan plan = NodeRoute::Build(graph, targets, index, needs, ask, search);
    result.orders.reserve(plan.stops.size());
    for (Route::Stop& stop : plan.stops)
        result.orders.push_back(std::move(stop.order));
    result.worth = plan.worth;
    result.minutes = plan.minutes;
    result.walkCalls = plan.searches;
    result.gaps = static_cast<std::uint32_t>(plan.unreached.size());
    result.unreached = std::move(plan.unreached);
    // A failed first search leaves no stop; a later one keeps the stops found and marks the route cut short
    bool const failed = plan.failure != TravelRoute::Failure::None;
    result.noWay = failed && result.orders.empty();
    result.cutShort = failed && !result.orders.empty();
    result.deadlyFields = meter->deadlyNodes - deadlyBefore;
    if (timer)
    {
        auto const micros = [&](Meter::Part part) { return (meter->nanos[part] - nanosBefore[part]) / 1000; };
        timer(PART_NEEDS, needsMicros);
        timer(PART_STOPS, micros(Meter::SEARCH) + micros(Meter::LIST) + micros(Meter::OFFERS) + micros(Meter::CHOOSE));
        timer(PART_SEARCH, micros(Meter::SEARCH));
        timer(PART_LIST, micros(Meter::LIST));
        timer(PART_OFFERS, micros(Meter::OFFERS));
        timer(PART_CHOOSE, micros(Meter::CHOOSE));
    }
    return result;
}

// Goals::PlanGoals' build function over the job's field map; none while the map is not built
inline Goals::RouteBuild Builder(std::shared_ptr<FieldMap const> map, PartTimer timer = {})
{
    if (!map)
        return {};
    return [map = std::move(map), timer = std::move(timer)](
               Snapshot const& bot, CircuitContext const& context, Goals::Model const& model,
               Goals::Situation const& situation) { return Build(*map, bot, context, model, situation, timer); };
}

// Questing-2 QS24c: Goals::PlanGoals' build function over the travel graph's node targets, each step's search the
// job's (PlannerRouteCost.h's NodeSearch over the bot's route snapshot); none while the targets are not published or
// there is no search (the graph not ready). The graph and a meter handed in outlive the build function
inline Goals::RouteBuild Builder(TravelGraph const& graph, std::shared_ptr<NodeTargets const> targets,
                                 NodeRoute::Search search, PartTimer timer = {}, NodeRoute::Meter* meter = nullptr)
{
    if (!targets || !search)
        return {};
    return
        [&graph, targets = std::move(targets), search = std::move(search), timer = std::move(timer), meter](
            Snapshot const& bot, CircuitContext const& context, Goals::Model const&, Goals::Situation const& situation)
    { return Build(graph, *targets, search, bot, context, situation, timer, meter); };
}
}  // namespace GoalRoute
}  // namespace Planner

#endif
