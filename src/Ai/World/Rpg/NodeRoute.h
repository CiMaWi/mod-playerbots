/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NODEROUTE_H
#define _PLAYERBOT_NODEROUTE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "FieldMap.h"
#include "NodeOffers.h"
#include "NodeTargets.h"
#include "QuestCircuit.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestOrderTypes.h"
#include "QuestRoute.h"
#include "RouteRules.h"
#include "TravelGraph.h"

// The quest route on travel graph nodes (questing-2 QS24b; decisions QS.17, QS.20, QS.23, QS.24, QS.25): from the
// log's needs and the takes, a short list of orders for the bot's next half hour. Each step runs one search from where
// the bot then is (the bot first, then the node of the stop before, at its point and height) and takes the node with
// the most worth per minute of walk and stay, its walk the search's seconds; the offers are those of NodeOffers.h,
// listed need-first once for the route and computed again only for the nodes of the needs a stop served. A node with
// no seconds within the bound is no candidate: there is no radius and no walk budget. A stop's expected credits come
// off the needs (Route::Advance), so a target two nodes hold is taken once; no node is a stop twice; no stop lies in a
// closed square or beside one. The first stop hands in a ready quest when its ender is at place from the bot (150 yd
// at run speed), however little it is worth. The route's rules otherwise are Route's (QuestRoute.h): the horizon, the
// stop limit, the stay, the worth per minute that ends a route. Pure rules for a planner worker: no game header, no
// config, no state (the search is injected). tests/node-route-selftest.cpp proves them on planted graphs
namespace Planner
{
namespace NodeRoute
{
constexpr float AT_PLACE_YARDS = 150.0f;  // QS.23: the reach (100 walked yd) and 50

// What a route is asked for: the bot at its point and height, the route's tuning values, and what the plan needs to
// see the log as it will be
struct Ask
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    std::uint8_t level{1};
    std::uint8_t team{0};             // 0 Alliance, 1 Horde
    DeadlyAt const* deadly{nullptr};  // awareness's ground at a node's point and height; null: none is deadly
    float runSpeed{0.0f};             // yards per second for the ender at place; 0: Circuit::DEFAULT_RUN_SPEED
    std::uint8_t groupSize{0};
    std::span<std::uint32_t const> givenUp;  // sorted: the bot's given-up quests, which give no need
    float stayMinutes{Route::STAY_MINUTES};
    float horizonMinutes{BOUND_MINUTES};  // the search's bound is the route's horizon (QS24d)
    float boundMinutes{BOUND_MINUTES};    // each step's search
    std::size_t maxStops{Route::MAX_STOPS};
    float allowanceYards{Route::ALLOWANCE_YARDS};
    std::span<std::uint64_t const> closed;  // squares closed to the bot, sorted (FieldMap.h's keys)
    QuestFields::Pricing pricing{};
    Route::StopRule stopRule{Route::StopRule::RateHolds};
    Meter* meter{nullptr};  // null: nothing is counted and no clock is read
};

struct Plan
{
    std::vector<Route::Stop> stops;
    float worth{0.0f};    // the sum of the stops' worth
    float minutes{0.0f};  // the sum of the walks and the stays
    // The gap `unreached`: the bot's open needs that are not wide and that no node holds, each quest and objective
    // once, with its count left
    std::vector<QuestOrderNeed> unreached;
    std::uint32_t searches{0};  // one per step
    // A search failed: at the first step the plan is empty, at a later one the route ends with the stops before it
    TravelRoute::Failure failure{TravelRoute::Failure::None};
};

// A candidate as the next stop: its worth per minute of the search's walk and its stay
struct Choice
{
    Candidate candidate;
    float value{0.0f};
};

inline void Price(Plan& plan)
{
    plan.worth = 0.0f;
    plan.minutes = 0.0f;
    for (Route::Stop const& stop : plan.stops)
    {
        plan.worth += stop.worth;
        plan.minutes += stop.order.walkMinutes + stop.order.minutes;
    }
}

inline float WorthPerMinute(Plan const& plan) { return plan.minutes > 0.0f ? plan.worth / plan.minutes : 0.0f; }

namespace Detail
{
inline Route::Ask RouteAskOf(Ask const& ask)
{
    Route::Ask route;
    route.mapId = ask.mapId;
    route.x = ask.x;
    route.y = ask.y;
    route.level = ask.level;
    route.team = ask.team;
    route.deadly = ask.deadly;
    route.runSpeed = ask.runSpeed;
    route.groupSize = ask.groupSize;
    route.givenUp = ask.givenUp;
    route.stayMinutes = ask.stayMinutes;
    route.horizonMinutes = ask.horizonMinutes;
    route.maxStops = ask.maxStops;
    route.allowanceYards = ask.allowanceYards;
    route.closed = ask.closed;
    route.pricing = ask.pricing;
    route.stopRule = ask.stopRule;
    return route;
}

inline OfferAsk OfferAskOf(Ask const& ask)
{
    OfferAsk offers;
    offers.mapId = ask.mapId;
    offers.level = ask.level;
    offers.team = ask.team;
    offers.deadly = ask.deadly;
    offers.stayMinutes = ask.stayMinutes;
    offers.meter = ask.meter;
    return offers;
}

inline bool HandsIn(Offer const& offer, std::span<Need const> needs)
{
    return std::any_of(offer.needs.begin(), offer.needs.end(),
                       [&needs](NeedCredits const& one) { return needs[one.need].kind == NeedKind::HandIn; });
}
}  // namespace Detail

// The choices for the next stop from one search's candidates: best worth per minute of walk and stay first, ties by
// node id. None beyond the ask's bound, none the route used, none whose point lies in a closed square or beside one
inline std::vector<Choice> Choices(std::span<Candidate const> candidates, Ask const& ask,
                                   std::span<std::uint32_t const> used = {})
{
    float const bound = ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE;
    std::vector<Choice> choices;
    for (Candidate const& candidate : candidates)
    {
        if (!(candidate.seconds <= bound) || std::find(used.begin(), used.end(), candidate.node) != used.end() ||
            Route::Detail::NearClosed(ask.closed, FieldCellKeyAt(ask.mapId, candidate.x, candidate.y)))
            continue;
        Offer const& offer = *candidate.offer;
        float const value =
            Route::StopValue(offer.worth, candidate.seconds / QuestFields::SECONDS_PER_MINUTE, offer.minutes);
        if (value > 0.0f)
            choices.push_back({candidate, value});
    }
    std::sort(choices.begin(), choices.end(), [](Choice const& a, Choice const& b)
              { return a.value != b.value ? a.value > b.value : a.candidate.node < b.candidate.node; });
    return choices;
}

// The first stop's exception: the best choice that hands in a ready quest within AT_PLACE_YARDS of the bot at run
// speed, or none
inline Choice const* AtHand(std::span<Choice const> choices, std::span<Need const> needs, Ask const& ask)
{
    float const speed = ask.runSpeed > 0.0f ? ask.runSpeed : Circuit::DEFAULT_RUN_SPEED;
    float const within = AT_PLACE_YARDS / speed;
    for (Choice const& choice : choices)
        if (choice.candidate.seconds <= within && Detail::HandsIn(*choice.candidate.offer, needs))
            return &choice;
    return nullptr;
}

// A choice as an order, without leaveBelow (the stop after it sets it): the node and its point with its height, the
// point's square as `cell`, the offer's credits rounded as Route takes them, hand-ins first. A stop of hand-ins and
// takes alone lasts their seconds
inline QuestOrder OrderOf(Choice const& choice, std::span<Need const> needs, Ask const& ask)
{
    Candidate const& candidate = choice.candidate;
    Offer const& offer = *candidate.offer;
    QuestOrder order;
    std::vector<QuestOrderNeed> rest;
    for (NeedCredits const& one : offer.needs)
    {
        Need const& need = needs[one.need];
        QuestFields::NeedOffer credited;
        credited.need = one.need;
        credited.credits = one.credits;
        QuestOrderNeed const expected{need.quest, need.objective, Route::Detail::Taken(need, credited)};
        (need.kind == NeedKind::HandIn ? order.expected : rest).push_back(expected);
    }
    order.expected.insert(order.expected.end(), rest.begin(), rest.end());
    order.word = offer.visitOnly ? QuestOrderWord::HandIn : QuestOrderWord::Field;
    order.end = QuestOrderEnd::Done;
    order.mapId = ask.mapId;
    order.x = candidate.x;
    order.y = candidate.y;
    order.cell = FieldCellKeyAt(ask.mapId, candidate.x, candidate.y);
    order.allowanceYards = ask.allowanceYards;
    order.walkMinutes = candidate.seconds / QuestFields::SECONDS_PER_MINUTE;
    order.minutes = offer.minutes;
    order.worthPerMinute = Route::StopValue(offer.worth, 0.0f, order.minutes);
    order.node = candidate.node;
    order.z = candidate.z;
    return order;
}

// The route. Each step: one search from where the bot then is, the listed offers it prices, the choices. The first
// stop is the best choice, or the one that hands in at place (AtHand). A further stop is added while the route before
// it is shorter than the horizon, the stops are fewer than the limit and the stop's worth per minute is not below the
// route's (StopRule::HorizonOnly drops this test). Each stop's order ends when its expected needs are done or its stay
// has passed, and leaving it pays below the next stop's worth per minute (0 at the last). After a stop the log is
// advanced as the plan expects it; the offers of the needs it changed are computed anew and the needs it opened are
// listed. A failed search at the first step gives an empty plan; at a later one the route ends with the stops found,
// whose walks their own searches priced (QS24c), and names the failure. No search function gives an empty plan
inline Plan Build(TravelGraph const& graph, NodeTargets const& targets, QuestIndex const& index,
                  std::span<Need const> needs, Ask const& ask, Search const& search)
{
    Plan plan;
    if (!search)
        return plan;
    if (ask.meter)
        ask.meter->Start();
    Route::Log log{std::vector<Need>(needs.begin(), needs.end())};
    Route::Ask const advance = Detail::RouteAskOf(ask);
    Offers offers(targets, graph, Detail::OfferAskOf(ask));
    offers.List(log.needs);
    std::vector<std::uint32_t> used;
    std::vector<std::uint32_t> left;
    Place from{ask.mapId, ask.x, ask.y, ask.z};
    float const bound = ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE;
    while (plan.stops.size() < ask.maxStops && plan.minutes < ask.horizonMinutes)
    {
        TravelRoute::NodeCosts const costs = search(from, bound);
        ++plan.searches;
        if (ask.meter)
        {
            ++ask.meter->searches;
            ask.meter->Lap(Meter::SEARCH);
        }
        if (costs.failure != TravelRoute::Failure::None)
        {
            if (!plan.stops.empty())
            {
                plan.failure = costs.failure;
                break;
            }
            Plan failed;
            failed.searches = plan.searches;
            failed.failure = costs.failure;
            return failed;
        }
        std::vector<Candidate> const candidates = offers.Priced(log.needs, costs);
        std::vector<Choice> const choices = Choices(candidates, ask, used);
        if (choices.empty())
            break;
        Choice const* next = plan.stops.empty() ? AtHand(choices, log.needs, ask) : nullptr;
        if (!next)
            next = &choices.front();
        if (!plan.stops.empty())
        {
            if (ask.stopRule == Route::StopRule::RateHolds && next->value < WorthPerMinute(plan))
                break;
            plan.stops.back().order.leaveBelow = next->value;
        }
        Route::Stop stop{OrderOf(*next, log.needs, ask), next->candidate.offer->worth};
        if (ask.meter && !next->candidate.offer->visitOnly)
        {
            ++ask.meter->fieldStops;
            if (next->candidate.offer->seconds < stop.order.minutes * QuestFields::SECONDS_PER_MINUTE)
                ++ask.meter->shortStays;
        }
        left.clear();
        for (Need const& need : log.needs)
            left.push_back(need.left);
        Route::Advance(index, advance, log, stop.order);
        for (std::uint32_t i = 0; i < left.size(); ++i)
            if (log.needs[i].left != left[i])
                offers.Changed(i);
        if (ask.meter)
            ask.meter->Lap(Meter::CHOOSE);
        offers.List(log.needs);
        used.push_back(stop.order.node);
        from = {ask.mapId, stop.order.x, stop.order.y, stop.order.z};
        plan.stops.push_back(std::move(stop));
        Price(plan);
    }
    for (std::uint32_t const at : offers.Unreached(std::span<Need const>(log.needs.data(), needs.size())))
        plan.unreached.push_back({log.needs[at].quest, log.needs[at].objective, needs[at].left});
    if (ask.meter)
        ask.meter->Lap(Meter::CHOOSE);
    return plan;
}

// QS24d: an open need that no order of a route expects and that is no gap: a wide one, or one a node holds and the
// route did not take (not worth its stop, beyond the bound, on deadly ground, on another map)
struct LeftOut
{
    std::uint32_t need{0};      // into the needs
    std::uint32_t mapNodes{0};  // the nodes of the route's map that hold it; 0: held on other maps only, or wide
    bool wide{false};           // QS.24: in no offer
};

// The needs left out, each quest and objective once, in the needs' order: with the orders' expected needs and the
// gap `unreached` they are every open need. For a console print: it walks each need's nodes, no planner job calls it
inline std::vector<LeftOut> LeftOutNeeds(NodeTargets const& targets, TravelGraph const& graph,
                                         std::span<Need const> needs, std::span<QuestOrder const> orders,
                                         std::uint32_t mapId)
{
    std::vector<LeftOut> left;
    std::vector<QuestOrderNeed> seen;
    for (QuestOrder const& order : orders)
        seen.insert(seen.end(), order.expected.begin(), order.expected.end());
    for (std::uint32_t i = 0; i < needs.size(); ++i)
    {
        Need const& need = needs[i];
        QuestOrderNeed const key{need.quest, need.objective, need.left};
        if (!need.left || std::find(seen.begin(), seen.end(), key) != seen.end())
            continue;
        LeftOut one{i, 0, need.wide};
        if (!need.wide)
        {
            std::vector<std::uint32_t> const nodes = NodesOfNeed(targets, need).nodes;
            if (nodes.empty())
                continue;  // `unreached`
            for (std::uint32_t const id : nodes)
            {
                std::uint32_t const index = graph.IndexOfId(id);
                one.mapNodes += index != TravelGraph::NO_NODE && graph.GetNode(index).mapId == mapId ? 1 : 0;
            }
        }
        seen.push_back(key);
        left.push_back(one);
    }
    return left;
}
}  // namespace NodeRoute
}  // namespace Planner

#endif
