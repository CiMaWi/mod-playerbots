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
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GoalModel.h"
#include "NodeOffers.h"
#include "NodeRoute.h"
#include "NodeTargets.h"
#include "PlannerRouteCost.h"
#include "PlannerSnapshot.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestPlanTypes.h"
#include "QuestRoute.h"
#include "QuestTakeRules.h"

// The quest route for a plan of goals (questing plan WQ18a, WQ.43 point 4): what Goals::PlanGoals calls to build the
// route. It stands after GoalModel.h and NodeRoute.h, which the goal model
// cannot include. From the snapshot's log and the quests the take rules allow the bot on its map it asks
// NodeRoute::Build over the travel graph's node targets (questing-2 QS24c), each step's search the job's, and hands the
// plan on as the goal model's plain data; the planner job calls it and the cost bench times it (QS24d). Pure rules for
// a planner worker: no game header, no config, no state. tests/node-route-selftest.cpp proves the build,
// tests/quest-route-bench-selftest.cpp measures it
namespace Planner
{
namespace GoalRoute
{
// Questing-4 QU23b (QU.37): the crowd the route's offers read (NodeRoute::Ask::crowd), sorted by node, from the bots
// the world thread's pass counted on a field order at each node (CrowdingSnapshot::fieldBots). The bot's own running
// field order at `ownNode` is left out; the snapshot may predate it, so the count errs low, the safe side. Players
// hold no order and are never counted
inline std::vector<NodeCrowd> CrowdOf(std::unordered_map<std::uint32_t, std::uint32_t> const& fieldBots,
                                      std::uint32_t ownNode)
{
    std::vector<NodeCrowd> crowd;
    crowd.reserve(fieldBots.size());
    for (auto const& [node, bots] : fieldBots)
    {
        std::uint32_t const others = node == ownNode && bots ? bots - 1 : bots;
        if (node && others)
            crowd.push_back({node, others});
    }
    std::sort(crowd.begin(), crowd.end(), [](NodeCrowd const& a, NodeCrowd const& b) { return a.node < b.node; });
    return crowd;
}

// A part of the build as its caller times it (questing WQ18b part 3: the service's PerfMonitor rows, where a goals
// job's route time goes; a harness hands none in and no clock is read). Questing-2 QS21: the stops' part split by
// NodeRoute::Meter, each reported once per build
using PartTimer = std::function<void(char const* part, std::uint64_t micros)>;
constexpr char const* PART_NEEDS = "planner route needs";    // the log's needs and the takes listed
constexpr char const* PART_STOPS = "planner route stops";    // the stops chosen, with their searches
constexpr char const* PART_LIST = "planner route list";      // of the stops: the needs' nodes listed
constexpr char const* PART_OFFERS = "planner route offers";  // of the stops: the nodes' offers
constexpr char const* PART_CHOOSE = "planner route choose";  // of the stops: the choice and the log advanced
constexpr char const* PART_SEARCH = "planner route search";  // of the stops: the steps' searches (QS24c)
constexpr char const* PART_FAR = "planner route far";        // the far lane's routes and moves (questing-3 QT3c)

// Questing-2 QS24c: on nodes the takes are listed from every giver of the bot's map, more yards than a map spans
// (QuestIndex::GiversNear keeps to the map's giver bounds): the search's bound decides which of them are reached
constexpr float WHOLE_MAP_YARDS = 40000.0f;

// Questing-2 QS24d: the route's depth, today's constants unless a test asks another (decision QS.17); the planner job
// hands in none
struct Depth
{
    std::size_t maxStops{Route::MAX_STOPS};
    float horizonMinutes{Route::HORIZON_MINUTES};  // a stop is added while the route before it is shorter
    float boundMinutes{NodeRoute::BOUND_MINUTES};  // each step's search
    std::size_t firstStops{Route::FIRST_STOPS};    // questing-3 QT28 (QT.17): a whole route begun at each
    QuestFields::RoughFigures rough{};             // questing-3 QT33: the bench's rough figures (Pricing::rough)
    float tieMargin{NodeRoute::TIE_MARGIN};        // questing-3 QT34: a test input (NodeRoute::Ask::tieMargin)
    UnderWay underWay{};       // questing-3 QT36b: the bench's stop under way; node 0: the situation's (QT37)
    std::size_t farPlaces{0};  // questing-3 QT2: a test input (NodeRoute::Ask::farPlaces); 0: no far lane
    // questing-3 QT45 (QT.35, QT.36): the zones' taste in the prices (QuestFields::Pricing::taste), a harness's until
    // the user has set its numbers; null: none, today's prices. A bot without traits has none (neutral, as
    // Goals::Weights)
    FarTaste::Numbers const* taste{nullptr};
    // questing-3 QT45b (QT.38): with the taste, the far places are picked by the bot's own factors (NodeRoute::FarPick)
    // over each node's zone and the zones the bot has seen (sorted); no zones: today's pick
    NodeZones const* zones{nullptr};
    std::span<std::uint32_t const> seenZones{};
    // questing-4 QU48 (QU.36): the draw among equal new starts in the bot's zone (NodeRoute::Draw) over each node's
    // zone; no zones: no draw, today's route
    NodeZones const* drawZones{nullptr};
    float drawMargin{NodeRoute::DRAW_MARGIN};
    std::uint32_t drawControlPercent{NodeRoute::DRAW_CONTROL_PERCENT};
};

// The bot's prices, the route's (Build) and a zone's content's (QuestFields::ZoneContents) alike
inline QuestFields::Pricing PricingOf(Snapshot const& bot, RouteContext const& context, Depth const& depth = {})
{
    return {.weights = context.weights,
            .unlockBonus = context.unlockBonus,
            .level = bot.level,
            .race = bot.race,
            .cls = bot.cls,
            .upgrades = bot.upgrades,
            .rough = depth.rough,
            .taste = bot.traits ? depth.taste : nullptr,
            .tasteBot = FarTaste::BotOf(bot.bot, bot.traits, bot.race, bot.level),
            .chainUpgrades = bot.chainUpgrades,
            .gearBehind = Strength::LevelOf(Strength::Part::Gear, bot.strength) != Strength::PartLevel::Fine};
}

// Questing-3 QT3a (design 4): the worth of the needs the bot holds (the log's open objectives and ready quests, no
// take), each in every zone of the nodes that list it, once per zone (ZoneContents' `held`)
inline std::vector<QuestFields::ZoneWorth> HeldByZone(TravelGraph const& graph, NodeTargets const& targets,
                                                      NodeZones const& zones, std::span<QuestFields::Need const> needs)
{
    std::vector<QuestFields::ZoneWorth> held;
    std::vector<std::uint32_t> needZones;
    for (QuestFields::Need const& need : needs)
    {
        float const worth = need.worthPerCredit * static_cast<float>(need.left);
        if (need.objective == QuestFields::TAKE || worth <= 0.0f)
            continue;
        needZones.clear();
        for (std::uint32_t const id : NodeRoute::NodesOfNeed(targets, need).nodes)
            if (std::uint32_t const zone = zones.ZoneOf(graph.IndexOfId(id)))
                needZones.push_back(zone);
        std::sort(needZones.begin(), needZones.end());
        needZones.erase(std::unique(needZones.begin(), needZones.end()), needZones.end());
        for (std::uint32_t const zone : needZones)
            held.push_back({zone, worth});
    }
    return held;
}

// Questing-3 QT3a (QT.31, QT.36, design 4): each far route's move (Goals::FarMove): the zone of its far stop's node,
// the trip (that stop's walk), whether the bot has not seen the zone, the zone's content (ZoneContents with the held
// needs), the bot's taste for the zone and FarTaste::WorthOfMove at the route's rate from arrival (RateOf), by the
// depth's numbers (the first ones without) and the bot's factors. Without the nodes' zones no move is worth anything.
// QT5a (QT.46 a): the zone the bot stands in (`standZone`, the snapshot's; 0 unknown) divides the destination's bias
inline void PriceMoves(std::vector<Goals::RoutePlan>& farRoutes, TravelGraph const& graph, NodeTargets const& targets,
                       QuestIndex const& index, Take::Facts const& facts, QuestFields::Pricing const& pricing,
                       std::span<QuestFields::Need const> needs, Depth const& depth, std::uint32_t standZone)
{
    if (farRoutes.empty() || !depth.zones)
        return;
    FarTaste::Numbers const& numbers = depth.taste ? *depth.taste : FarTaste::FIRST_NUMBERS;
    std::vector<QuestFields::ZoneWorth> const held = HeldByZone(graph, targets, *depth.zones, needs);
    std::vector<QuestFields::ZoneWorth> const contents = QuestFields::ZoneContents(index, facts, pricing, held);
    for (Goals::RoutePlan& route : farRoutes)
    {
        if (route.orders.empty())
            continue;
        QuestOrder const& first = route.orders.front();
        Goals::FarMove& move = route.move;
        move.zone = first.node ? depth.zones->ZoneOf(graph.IndexOfId(first.node)) : 0;
        move.tripMinutes = first.walkMinutes;
        move.unseen = move.zone && !std::binary_search(depth.seenZones.begin(), depth.seenZones.end(), move.zone);
        move.content = QuestFields::ContentOf(contents, move.zone);
        move.taste = pricing.taste ? FarTaste::Taste(pricing.tasteBot, move.zone, *pricing.taste) : 1.0f;
        FarTaste::MoveWorth const worth =
            FarTaste::WorthOfMove({.rate = FarTaste::RateOf(route.worth, route.minutes, move.tripMinutes),
                                   .content = move.content,
                                   .tripMinutes = move.tripMinutes,
                                   .unseen = move.unseen,
                                   .zone = move.zone,
                                   .standZone = standZone},
                                  pricing.tasteBot, numbers);
        move.standZone = standZone;
        move.countedTrip = worth.countedTrip;
        move.contentMinutes = worth.contentMinutes;
        move.zoneFactor = worth.zoneFactor;
        move.explorer = worth.explorer;
        move.standBias = worth.standBias;
        move.plainPerMinute = worth.plainPerMinute;
        move.perMinute = worth.perMinute;
    }
}

// Questing-2 QS24c: the route of the bot on its map over the travel graph's nodes (NodeRoute::Build; decisions QS.16,
// QS.17). The needs are the log's open objectives and ready quests and the takes the take rules allow the bot of every
// quest given on its map (no radius: a node beyond each step's bound is no stop of the route). Questing-3 QT2 (QT.31,
// QT.32): a depth with far places adds the takes of the game's answer given on other maps, at their givers there, and
// the result carries the far places' routes; a sick bot gets none. Each step's search is the caller's, from the bot at
// its point and height, then from the stop before; the ask's run speed is the one the search walks at, so the ender at
// place reads the search's seconds as yards (NodeSearchSpeed). The gap is `unreached`; no risk is read (DP.23: the
// danger is the search's and awareness's). The meter, the caller's or one of its own, counts the steps' loops, the
// takes asked and the nodes refused for their ground; with a timer the needs, the search, the listing, the offers and
// the choice are timed and each reported once per build (this build's share of a caller's meter). A failed first search
// or no search gives no route, a later failed search one cut short. The depth is the stops, horizon, bound and first
// stops. A sick bot's needs are its safe visits (QuestFields::SafeVisits). The situation's stop under way (questing-3
// QT37) comes after work at hand in the tie's order (NodeRoute::TieKey)
inline Goals::RoutePlan Build(TravelGraph const& graph, NodeTargets const& targets, NodeRoute::Search const& search,
                              Snapshot const& bot, RouteContext const& context, Goals::Situation const& situation,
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
    std::uint64_t const farBefore = meter->farNanos;
    std::uint32_t const deadlyBefore = meter->deadlyNodes;
    std::optional<Meter::Clock::time_point> begun;
    if (timer)
        begun = Meter::Clock::now();
    QuestIndex const& index = *context.quests;
    QuestFields::Pricing const pricing = PricingOf(bot, context, depth);
    // Questing-4 QU36: the quests the planner set aside give no need either, for the route alone (the takes and the
    // class quests read givenUpQuests)
    std::vector<std::uint32_t> notWorked;
    std::set_union(situation.givenUpQuests.begin(), situation.givenUpQuests.end(), situation.setAsideQuests.begin(),
                   situation.setAsideQuests.end(), std::back_inserter(notWorked));
    std::vector<QuestFields::Need> needs =
        QuestFields::Needs(index, bot.quests, bot.team, pricing, bot.groupSize, notWorked);

    std::vector<std::uint32_t> inLog;
    for (QuestSlot const& slot : bot.quests)
        if (slot.quest)
            inLog.push_back(slot.quest);
    std::sort(inLog.begin(), inLog.end());
    NodeMemory remembered = situation.remembered;
    std::sort(remembered.dry.begin(), remembered.dry.end());
    std::sort(remembered.shut.begin(), remembered.shut.end());
    std::sort(remembered.emptied.begin(), remembered.emptied.end(),
              [](EmptiedNode const& a, EmptiedNode const& b) { return a.node < b.node; });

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
    ask.givenUp = notWorked;
    ask.dryNodes = remembered.dry;
    ask.shutNodes = remembered.shut;
    ask.emptiedNodes = remembered.emptied;
    // Questing-4 QU23b: the other bots ordered to each node, as the job's snapshot counted them
    std::vector<NodeCrowd> const crowd =
        context.crowding ? CrowdOf(context.crowding->fieldBots, situation.fieldOrderNode) : std::vector<NodeCrowd>{};
    ask.crowd = crowd;
    ask.pricing = pricing;
    ask.meter = meter;
    ask.services = situation.wantedServices;
    ask.maxStops = depth.maxStops;
    ask.horizonMinutes = depth.horizonMinutes;
    ask.boundMinutes = depth.boundMinutes;
    ask.firstStops = depth.firstStops;
    ask.tieMargin = depth.tieMargin;
    // Questing-3 QT37 (QT.25): the stop the bot is walking to, the bench's where its depth names one
    ask.underWay = depth.underWay.node ? depth.underWay : situation.underWay;
    ask.farPlaces = situation.sickSafePlace ? 0 : depth.farPlaces;
    // Questing-4 QU39 (QU.33): a sick bot's takes open only safe visits
    ask.safe = situation.sickSafePlace ? &situation.sickSafePlace : nullptr;
    // Questing-3 QT45b (QT.38): a bot with a taste and the nodes' zones picks its far places by its own factors, one in
    // each zone other than its own (QT.39)
    NodeRoute::FarPick farPick;
    if (pricing.taste && depth.zones)
    {
        farPick = {.bot = pricing.tasteBot,
                   .numbers = *pricing.taste,
                   .zones = depth.zones,
                   .seenZones = depth.seenZones,
                   .zone = bot.zone};
        ask.farPick = &farPick;
    }
    // Questing-4 QU48 (QU.36): the bot's draw by its guid in the zone it is in
    NodeRoute::Draw draw;
    if (depth.drawZones && bot.zone && !situation.noDraw)
    {
        draw = {.guid = bot.bot,
                .zone = bot.zone,
                .zones = depth.drawZones,
                .margin = depth.drawMargin,
                .controlPercent = depth.drawControlPercent};
        ask.draw = &draw;
    }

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
    // Questing-3 QT2: the far lane's takes are the quests of the game's answer that no giver of the bot's map gives
    // (one given there is today's take, or none), at their givers on every map; after today's, so the near route's
    // needs are today's. QT3a: a giver the bot's side cannot use gives nothing (EnderUsable, as TakeNeed)
    if (ask.farPlaces)
    {
        auto const givenHere = [&index, map = ask.mapId, team = bot.team](QuestRecord const& quest)
        {
            return std::any_of(quest.givers.begin(), quest.givers.end(),
                               [&index, map, team](std::uint32_t at)
                               {
                                   return at < index.places.size() && index.places[at].mapId == map &&
                                          EnderUsable(index.places[at], team);
                               });
        };
        std::vector<std::uint32_t> rest;
        for (std::uint32_t const id : bot.takeable)
            if (QuestRecord const* quest = index.Find(id))
                if (!givenHere(*quest))
                    rest.push_back(id);
        for (QuestFields::Need& take : QuestFields::TakeNeeds(index, facts, std::nullopt, rest, pricing))
            needs.push_back(std::move(take));
        meter->takes += static_cast<std::uint32_t>(rest.size());
    }
    // Questing-3 QT8 (NR.4): a sick bot's route holds only what needs no fight in its safe area, the hand-ins and
    // takes at givers and enders its walk reaches inside it (the situation's test); nothing left: no route
    if (situation.sickSafePlace)
    {
        needs = QuestFields::SafeVisits(index, std::move(needs), bot.team, situation.sickSafePlace);
        result.safeVisits = true;
    }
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
    result.unreached = std::move(plan.unreached);
    result.tie = static_cast<std::uint8_t>(plan.tie);
    // A failed first search leaves no stop; a later one keeps the stops found and marks the route cut short
    bool const failed = plan.failure != TravelRoute::Failure::None;
    result.noWay = failed && result.orders.empty();
    result.cutShort = failed && !result.orders.empty();
    result.deadlyFields = meter->deadlyNodes - deadlyBefore;
    for (NodeRoute::Plan& farPlan : plan.farRoutes)
    {
        Goals::RoutePlan& farRoute = result.farRoutes.emplace_back();
        for (Route::Stop& stop : farPlan.stops)
            farRoute.orders.push_back(std::move(stop.order));
        farRoute.worth = farPlan.worth;
        farRoute.minutes = farPlan.minutes;
        farRoute.walkCalls = farPlan.searches;
        farRoute.cutShort = farPlan.failure != TravelRoute::Failure::None;
    }
    std::optional<Meter::Clock::time_point> pricingMoves;
    if (timer && ask.farPlaces)
        pricingMoves = Meter::Clock::now();
    PriceMoves(result.farRoutes, graph, targets, index, facts, pricing, needs, depth, bot.zone);
    if (pricingMoves)
        meter->farNanos += static_cast<std::uint64_t>(std::max<long long>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Meter::Clock::now() - *pricingMoves).count(), 0));
    if (timer)
    {
        auto const micros = [&](Meter::Part part) { return (meter->nanos[part] - nanosBefore[part]) / 1000; };
        timer(PART_NEEDS, needsMicros);
        timer(PART_STOPS, micros(Meter::SEARCH) + micros(Meter::LIST) + micros(Meter::OFFERS) + micros(Meter::CHOOSE));
        timer(PART_SEARCH, micros(Meter::SEARCH));
        timer(PART_LIST, micros(Meter::LIST));
        timer(PART_OFFERS, micros(Meter::OFFERS));
        timer(PART_CHOOSE, micros(Meter::CHOOSE));
        if (ask.farPlaces)
            timer(PART_FAR, (meter->farNanos - farBefore) / 1000);
    }
    return result;
}

// Questing-2 QS24c: Goals::PlanGoals' build function over the travel graph's node targets, each step's search the
// job's (PlannerRouteCost.h's NodeSearch over the bot's route snapshot); none while the targets are not published or
// there is no search (the graph not ready). The graph and a meter handed in outlive the build function. Questing-3
// QT3b (design 1): with the nodes' zones, a bot whose far route is its way on (Situation::routeMoves) gets the far
// lane: LIVE_FAR_PLACES places by its own factors, the taste's first numbers and the zones it has seen
constexpr std::size_t LIVE_FAR_PLACES = 4;  // QT.38

inline Goals::RouteBuild Builder(TravelGraph const& graph, std::shared_ptr<NodeTargets const> targets,
                                 std::shared_ptr<NodeZones const> zones, NodeRoute::Search search, PartTimer timer = {},
                                 NodeRoute::Meter* meter = nullptr,
                                 std::uint32_t drawControlPercent = NodeRoute::DRAW_CONTROL_PERCENT)
{
    if (!targets || !search)
        return {};
    return [&graph, targets = std::move(targets), zones = std::move(zones), search = std::move(search),
            timer = std::move(timer), meter, drawControlPercent](Snapshot const& bot, RouteContext const& context,
                                                                 Goals::Model const&, Goals::Situation const& situation)
    {
        Depth depth;
        // Questing-4 QU49 (QU.36): the draw runs wherever the zones are known, apart from the far lane
        if (zones)
        {
            depth.drawZones = zones.get();
            depth.drawControlPercent = drawControlPercent;
        }
        if (zones && situation.routeMoves)
        {
            depth.farPlaces = LIVE_FAR_PLACES;
            depth.taste = &FarTaste::FIRST_NUMBERS;
            depth.zones = zones.get();
            depth.seenZones = situation.seenZones;
        }
        return Build(graph, *targets, search, bot, context, situation, timer, meter, depth);
    };
}
}  // namespace GoalRoute
}  // namespace Planner

#endif
