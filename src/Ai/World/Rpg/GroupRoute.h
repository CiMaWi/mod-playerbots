/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPROUTE_H
#define _PLAYERBOT_GROUPROUTE_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GoalModel.h"
#include "GoalRoute.h"
#include "NodeRoute.h"
#include "PlannerRouteCost.h"
#include "PlannerSnapshot.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestOrderTypes.h"
#include "QuestPlanTypes.h"
#include "QuestRoute.h"
#include "QuestTakeRules.h"

// Groups-guilds WS2a (plan 3.9 points 2 and 5; decisions WS.3, WS.23, WS.35): the one plan of a quest group, no
// member's over another's. Each member's needs and takes are listed as its own route lists them (GoalRoute::ListNeeds,
// by its own prices and facts), the quests another member holds and may share are its own at once, the lists are
// merged (QuestFields::MergeHolders: a kill several hold is one need, a take or hand-in of one quest is done side by
// side; items, objects, uses and marks stay each member's) and routed by one NodeRoute::Build with the group's ask.
// Each stop is then projected to each member: its own needs there or, where it has none, a help order. A group of one
// is the bot's own route. Pure rules for a planner worker: no game header, no config, no state.
// tests/group-route-selftest.cpp proves them
namespace Planner
{
namespace GroupRoute
{
constexpr std::size_t MAX_MEMBERS = 4;  // WS.3: a quest group is at most four
static_assert(MAX_MEMBERS <= QuestFields::MEMBER_BITS);

// A member as the plan reads it: its snapshot, its route context (prices, the quest index, the crowd), its situation
// and its walk's search (MemberSearch); they outlive the build
struct Member
{
    Snapshot const* bot{nullptr};
    RouteContext const* context{nullptr};
    Goals::Situation const* situation{nullptr};
    NodeRoute::Search search;
};

// A member's search in a group of `members`: NodeSearch over its route snapshot, without its hearthstone in a group of
// more than one (WS.35: the group's walks count none); alone its own route's, hearthstone and all
inline NodeCostSearch MemberSearch(TravelGraph const& graph, TravelRoute::Snapshot route, RouteCostInputs inputs,
                                   std::size_t members)
{
    if (members > 1)
        route.hasHearthstone = false;
    return NodeSearch(graph, route, std::move(inputs));
}

// A quest a member takes from another who holds it (plan 3.9 point 5): shared at the first stop, where both stand
struct SharedQuest
{
    std::uint32_t quest{0};
    std::uint8_t from{0};  // the member who holds it
};

// A member's part of a route: per stop its order, with its own needs there and its credits by its own log, or, where
// it has none, a help order (help[i]): the stop's place and stay, its kill objectives as what the member seeks, with
// no credit. Its worth is its share of each stop's (the worth of its own credits by its own prices, of all members'),
// its minutes the route's: the group walks and stays together
struct MemberRoute
{
    std::vector<QuestOrder> orders;
    std::vector<bool> help;
    float worth{0.0f};
    float minutes{0.0f};
};

struct MemberShare
{
    MemberRoute route;
    std::vector<MemberRoute> far;     // per far route of the group's
    std::vector<SharedQuest> shares;  // the quests shared to it
};

// The group's plan: its route (each order's needs marked with their members, QuestOrderNeed::members), the group's
// ask's figures and each member's share, in the members' order. WS2b reads each member's worth and minutes here and
// alone (GoalRoute::Build over its own search), the route's end and its stops
struct Plan
{
    Goals::RoutePlan route;
    std::vector<MemberShare> members;
    std::uint8_t level{0};       // the lowest member's
    float runSpeed{0.0f};        // the slowest member's, yd/s
    std::size_t slowest{0};      // the member whose place the route starts at and whose walks its later steps are
    std::size_t mergedNeeds{0};  // the members' needs merged into another's (shared kills, takes and hand-ins)
};

namespace Detail
{
inline std::uint8_t Bit(std::size_t member) { return static_cast<std::uint8_t>(1u << member); }

// WS.35: the crowd without the group's members: each member's running field order leaves out one bot at its node
inline std::vector<NodeCrowd> CrowdOf(std::unordered_map<std::uint32_t, std::uint32_t> const& fieldBots,
                                      std::span<std::uint32_t const> ownNodes)
{
    std::vector<NodeCrowd> crowd;
    crowd.reserve(fieldBots.size());
    for (auto const& [node, bots] : fieldBots)
    {
        std::uint32_t const own = static_cast<std::uint32_t>(std::count(ownNodes.begin(), ownNodes.end(), node));
        std::uint32_t const others = bots > own ? bots - own : 0;
        if (node && others)
            crowd.push_back({node, others});
    }
    std::sort(crowd.begin(), crowd.end(), [](NodeCrowd const& a, NodeCrowd const& b) { return a.node < b.node; });
    return crowd;
}

// WS.35: a node any member's memory leaves out is left out; a node seen empty by several, as the latest saw it
inline void JoinMemory(NodeMemory& joined, NodeMemory const& memory)
{
    joined.dry.insert(joined.dry.end(), memory.dry.begin(), memory.dry.end());
    joined.shut.insert(joined.shut.end(), memory.shut.begin(), memory.shut.end());
    joined.emptied.insert(joined.emptied.end(), memory.emptied.begin(), memory.emptied.end());
}

inline void SortMemory(NodeMemory& memory)
{
    for (std::vector<std::uint32_t>* nodes : {&memory.dry, &memory.shut})
    {
        std::sort(nodes->begin(), nodes->end());
        nodes->erase(std::unique(nodes->begin(), nodes->end()), nodes->end());
    }
    std::sort(memory.emptied.begin(), memory.emptied.end(), [](EmptiedNode const& a, EmptiedNode const& b)
              { return a.node != b.node ? a.node < b.node : a.seconds < b.seconds; });
    memory.emptied.erase(std::unique(memory.emptied.begin(), memory.emptied.end(),
                                     [](EmptiedNode const& a, EmptiedNode const& b) { return a.node == b.node; }),
                         memory.emptied.end());
}

// The group's search (plan 3.9 point 2): from the group's start each member walks from its own place and a node costs
// the slowest arrival (the most seconds of the members' searches); a later step starts at the stop before, where the
// group stands, and walks the slowest member's way. A failed search of any member fails the step
inline NodeRoute::Search GroupSearch(std::span<Member const> members, std::size_t slowest, Place const& start)
{
    return [members, slowest, start](Place const& from, float boundSeconds)
    {
        NodeRoute::Search const& later = members[slowest].search;
        TravelRoute::NodeCosts costs = later(from, boundSeconds);
        if (from.map != start.map || from.x != start.x || from.y != start.y || from.z != start.z)
            return costs;
        for (std::size_t i = 0; i < members.size(); ++i)
        {
            if (i == slowest)
                continue;
            TravelRoute::NodeCosts const other = members[i].search(members[i].bot->position, boundSeconds);
            if (costs.failure == TravelRoute::Failure::None)
                costs.failure = other.failure;
            costs.seconds.resize(std::max(costs.seconds.size(), other.seconds.size()), TravelRoute::UNREACHED);
            for (std::size_t node = 0; node < costs.seconds.size(); ++node)
                costs.seconds[node] = std::max(
                    costs.seconds[node], node < other.seconds.size() ? other.seconds[node] : TravelRoute::UNREACHED);
            costs.expandedNodes += other.expandedNodes;
        }
        return costs;
    };
}

// Whether the order's need is a kill objective of its quest (a help order seeks those)
inline bool IsKill(QuestIndex const& index, QuestOrderNeed const& need, std::uint8_t team)
{
    QuestRecord const* quest = index.Find(need.quest);
    if (!quest || need.objective >= QuestExec::ObjectiveCount(*quest))
        return false;
    return QuestFields::Detail::KindOf(QuestExec::WorkOf(QuestExec::ObjectiveAt(*quest, need.objective), team)) ==
           QuestFields::NeedKind::Kill;
}

// Each member's part of a route (MemberRoute): its own needs of each stop, read off its own log as its own route
// would advance it (Route::Advance, one need at a time so that a take opens what the stop works of it), and the
// stop's worth shared by the worth of the members' own credits; a stop none of them has worth in goes to those who
// have needs there, evenly (all of them when none has)
inline std::vector<MemberRoute> Project(QuestIndex const& index, std::span<QuestOrder const> orders,
                                        std::span<float const> stopWorth, float minutes,
                                        std::span<std::vector<QuestFields::Need> const> ownNeeds,
                                        std::span<Route::Ask const> ownAsks, std::uint8_t team)
{
    std::size_t const count = ownNeeds.size();
    std::vector<MemberRoute> routes(count);
    std::vector<std::vector<float>> values(count, std::vector<float>(orders.size(), 0.0f));
    for (std::size_t m = 0; m < count; ++m)
    {
        Route::Log log{ownNeeds[m]};
        MemberRoute& route = routes[m];
        route.minutes = minutes;
        for (std::size_t s = 0; s < orders.size(); ++s)
        {
            QuestOrder const& order = orders[s];
            QuestOrder mine = order;
            mine.expected.clear();
            for (QuestOrderNeed const& expected : order.expected)
            {
                if (!(expected.members & Bit(m)))
                    continue;
                auto const it = std::find_if(
                    log.needs.begin(), log.needs.end(), [&expected](QuestFields::Need const& need)
                    { return need.left && need.quest == expected.quest && need.objective == expected.objective; });
                if (it == log.needs.end())
                    continue;
                QuestOrderNeed const own{expected.quest, expected.objective, std::min(it->left, expected.credits)};
                values[m][s] += static_cast<float>(own.credits) * it->worthPerCredit;
                mine.expected.push_back(own);
                QuestOrder one;
                one.expected.push_back(own);
                Route::Advance(index, ownAsks[m], log, one);
            }
            bool const help = mine.expected.empty();
            if (help)
                for (QuestOrderNeed const& expected : order.expected)
                    if (IsKill(index, expected, team))
                        mine.expected.push_back({expected.quest, expected.objective, 0, expected.members});
            route.orders.push_back(std::move(mine));
            route.help.push_back(help);
        }
    }
    for (std::size_t s = 0; s < orders.size(); ++s)
    {
        float sum = 0.0f;
        std::size_t working = 0;
        for (std::size_t m = 0; m < count; ++m)
        {
            sum += values[m][s];
            working += routes[m].help[s] ? 0 : 1;
        }
        for (std::size_t m = 0; m < count; ++m)
        {
            float share = 0.0f;
            if (sum > 0.0f)
                share = values[m][s] / sum;
            else if (working)
                share = routes[m].help[s] ? 0.0f : 1.0f / static_cast<float>(working);
            else
                share = 1.0f / static_cast<float>(count);
            routes[m].worth += s < stopWorth.size() ? stopWorth[s] * share : 0.0f;
        }
    }
    return routes;
}

// The worth of each stop of a node plan, before its orders move into the goal model's
inline std::vector<float> StopWorths(NodeRoute::Plan const& plan)
{
    std::vector<float> worths;
    worths.reserve(plan.stops.size());
    for (Route::Stop const& stop : plan.stops)
        worths.push_back(stop.worth);
    return worths;
}
}  // namespace Detail

// The group's plan (Plan) of up to MAX_MEMBERS members on one map. The members' lists are their own routes' (by their
// own prices, facts, given-up quests and memory; GoalRoute::ListNeeds), `eliteAllowed` their elite and group quests'
// (WS3a's strength check; without it a group's lists hold none, as alone). A quest a member holds that is shareable
// (QuestFlag::SHAREABLE) and that another may take by its own facts (Take::May) is that one's at once, at its place
// with no walk: its needs as a take opens them, its take at the givers left out. The group's ask (WS.35): the lowest
// member's level, the slowest member's run speed and place, the crowd without the members, no draw, no far pick and no
// stop under way, the union of their memories and wanted services; each member's needs keep their prices and their
// follow-ups and hand-ins are their own (Route::MemberAsk). A group of one is the bot's own route: its ask, search
// (hearthstone and all), crowd, draw, far pick and far moves. The meter is the caller's or one of its own
inline Plan Build(TravelGraph const& graph, NodeTargets const& targets, std::span<Member const> members,
                  GoalRoute::Depth const& depth = {}, NodeRoute::Meter* meter = nullptr, bool eliteAllowed = false)
{
    Plan result;
    std::size_t const count = members.size();
    if (!count || count > MAX_MEMBERS)
        return result;
    for (Member const& member : members)
        if (!member.bot || !member.context || !member.situation || !member.context->quests || !member.search ||
            !Goals::Finite(member.bot->position))
            return result;
    NodeRoute::Meter own;
    if (!meter)
        meter = &own;
    std::uint32_t const deadlyBefore = meter->deadlyNodes;
    QuestIndex const& index = *members.front().context->quests;
    std::size_t slowest = 0;
    std::size_t lowest = 0;
    for (std::size_t i = 1; i < count; ++i)
    {
        if (NodeSearchSpeed(members[i].bot->route) < NodeSearchSpeed(members[slowest].bot->route))
            slowest = i;
        if (members[i].bot->level < members[lowest].bot->level)
            lowest = i;
    }
    Snapshot const& lead = *members[slowest].bot;
    for (Member const& member : members)
        if (member.bot->position.map != lead.position.map)
            return result;
    bool const alone = count == 1;
    std::uint8_t const listedSize =
        alone ? lead.groupSize : static_cast<std::uint8_t>(eliteAllowed ? count : 1);  // QuestFields::Needs' size
    result.slowest = slowest;
    result.level = members[lowest].bot->level;
    result.runSpeed = NodeSearchSpeed(lead.route);

    std::vector<GoalRoute::Listing> listings;
    listings.reserve(count);
    for (Member const& member : members)
        listings.push_back(GoalRoute::ListingOf(*member.bot, *member.context, *member.situation, depth));
    GoalRoute::AskParts parts;
    NodeRoute::Ask ask = GoalRoute::AskOf(lead, *members[slowest].context, *members[slowest].situation, depth,
                                          listings[slowest], parts, meter);
    NodeMemory memory;
    std::vector<WorldTravel::WantedService> services;
    if (!alone)
    {
        bool sick = false;
        std::vector<std::uint32_t> ownNodes;
        for (std::size_t i = 0; i < count; ++i)
        {
            Goals::Situation const& situation = *members[i].situation;
            sick = sick || static_cast<bool>(situation.sickSafePlace);
            ownNodes.push_back(situation.fieldOrderNode);
            Detail::JoinMemory(memory, listings[i].remembered);
            services.insert(services.end(), situation.wantedServices.begin(), situation.wantedServices.end());
        }
        Detail::SortMemory(memory);
        parts.crowd = members[slowest].context->crowding
                          ? Detail::CrowdOf(members[slowest].context->crowding->fieldBots, ownNodes)
                          : std::vector<NodeCrowd>{};
        ask.level = result.level;
        ask.groupSize = listedSize;
        ask.givenUp = {};
        ask.dryNodes = memory.dry;
        ask.shutNodes = memory.shut;
        ask.emptiedNodes = memory.emptied;
        ask.crowd = parts.crowd;
        ask.services = services;
        ask.underWay = {};
        ask.farPlaces = sick ? 0 : depth.farPlaces;
        ask.safe = nullptr;
        ask.farPick = nullptr;
        ask.draw = nullptr;
    }
    std::vector<Route::MemberAsk> memberAsks;
    std::vector<Route::Ask> ownAsks;
    for (GoalRoute::Listing const& listing : listings)
    {
        memberAsks.push_back({listing.pricing, listing.notWorked});
        Route::Ask own;
        own.team = ask.team;
        own.groupSize = listedSize;
        own.givenUp = listing.notWorked;
        own.pricing = listing.pricing;
        own.safe = alone ? ask.safe : nullptr;
        ownAsks.push_back(own);
    }
    ask.members = memberAsks;

    for (std::size_t i = 0; i < count; ++i)
        GoalRoute::ListNeeds(listings[i], index, *members[i].bot, *members[i].situation, listedSize, eliteAllowed,
                             ask.mapId, ask.x, ask.y, ask.farPlaces, *meter);
    result.members.resize(count);
    for (std::size_t i = 0; i < count && !alone; ++i)
    {
        Take::Facts const facts = GoalRoute::FactsOf(*members[i].bot, *members[i].situation, listings[i], eliteAllowed);
        std::vector<SharedQuest>& shares = result.members[i].shares;
        for (std::size_t k = 0; k < count; ++k)
            for (QuestSlot const& slot : members[k].bot->quests)
            {
                if (k == i)
                    break;
                QuestRecord const* quest = slot.quest ? index.Find(slot.quest) : nullptr;
                if (!quest || !(quest->flags & QuestFlag::SHAREABLE) || Take::May(*quest, facts) ||
                    std::any_of(shares.begin(), shares.end(),
                                [quest](SharedQuest const& share) { return share.quest == quest->id; }))
                    continue;
                shares.push_back({quest->id, static_cast<std::uint8_t>(k)});
            }
        std::vector<QuestFields::Need>& needs = listings[i].needs;
        for (SharedQuest const& share : shares)
        {
            std::erase_if(needs, [&share](QuestFields::Need const& need)
                          { return need.kind == QuestFields::NeedKind::Take && need.quest == share.quest; });
            std::vector<QuestFields::Need> opened = Route::Detail::Opened(index, ownAsks[i], share.quest);
            needs.insert(needs.end(), std::make_move_iterator(opened.begin()), std::make_move_iterator(opened.end()));
        }
    }

    std::vector<std::vector<QuestFields::Need>> ownNeeds;
    std::vector<QuestFields::Need> needs;
    for (std::size_t i = 0; i < count; ++i)
    {
        ownNeeds.push_back(listings[i].needs);
        for (QuestFields::Need need : listings[i].needs)
        {
            need.members = Detail::Bit(i);
            needs.push_back(std::move(need));
        }
    }
    std::size_t const listed = needs.size();
    QuestFields::MergeHolders(needs);
    result.mergedNeeds = listed - needs.size();

    NodeRoute::Search const search =
        alone ? members.front().search : Detail::GroupSearch(members, slowest, lead.position);
    NodeRoute::Plan plan = NodeRoute::Build(graph, targets, index, needs, ask, search);
    std::vector<float> const nearWorth = Detail::StopWorths(plan);
    std::vector<std::vector<float>> farWorth;
    for (NodeRoute::Plan const& farPlan : plan.farRoutes)
        farWorth.push_back(Detail::StopWorths(farPlan));
    result.route = GoalRoute::RoutePlanOf(plan);
    result.route.safeVisits = std::any_of(listings.begin(), listings.end(),
                                          [](GoalRoute::Listing const& listing) { return listing.safeVisits; });
    result.route.deadlyFields = meter->deadlyNodes - deadlyBefore;
    if (alone)
        GoalRoute::PriceMoves(result.route.farRoutes, graph, targets, index,
                              GoalRoute::FactsOf(lead, *members.front().situation, listings.front()),
                              listings.front().pricing, listings.front().needs, depth, lead.zone);

    std::vector<MemberRoute> near =
        Detail::Project(index, result.route.orders, nearWorth, result.route.minutes, ownNeeds, ownAsks, ask.team);
    for (std::size_t i = 0; i < count; ++i)
        result.members[i].route = std::move(near[i]);
    for (std::size_t f = 0; f < result.route.farRoutes.size(); ++f)
    {
        Goals::RoutePlan const& farRoute = result.route.farRoutes[f];
        std::vector<MemberRoute> far =
            Detail::Project(index, farRoute.orders, farWorth[f], farRoute.minutes, ownNeeds, ownAsks, ask.team);
        for (std::size_t i = 0; i < count; ++i)
            result.members[i].far.push_back(std::move(far[i]));
    }
    return result;
}

}  // namespace GroupRoute
}  // namespace Planner

#endif
