/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPROUTE_H
#define _PLAYERBOT_GROUPROUTE_H

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "GoalModel.h"
#include "GoalRoute.h"
#include "NodeRoute.h"
#include "PlannerRouteCost.h"
#include "PlannerSnapshot.h"
#include "QuestFields.h"
#include "QuestGroupRules.h"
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
constexpr std::size_t MAX_MEMBERS = EliteQuest::MAX_PARTY;  // WS.3: a quest group is at most four
// Groups-2 GR13 (GR.8): a company's plan holds its person beside up to four bots (Seated)
constexpr std::size_t MAX_PERSONS = 1;
constexpr std::size_t MAX_SEATS = MAX_MEMBERS + MAX_PERSONS;
static_assert(MAX_SEATS <= QuestFields::MEMBER_BITS);

// Groups-2 GR13 (GR.8): where a company's plan stands, the person's node (its id) and place, and the reach its bots
// work within (QuestGroupRules::Tuning::PersonReachYards); node 0: no pin
struct Pin
{
    std::uint32_t node{0};
    Place place;
    float reachYards{0.0f};
};

// A member as the plan reads it: its snapshot, its route context (prices, the quest index, the crowd), its situation
// and its walk's search (MemberSearch); they outlive the build. WS17e (WS.50): `away`, a member away during a wait,
// adds nothing to the side's strength and keeps its needs and its share. WS20f (WS.84): `asker`, the group's purpose
// asker (the board knows it, GroupPurposeMgr), whose map the plan's is at a tie (QuestGroupRules::PlanMap).
// Groups-2 GR13 (GR.8): `person`, the company's person (the board's snapshot of the user's character): its needs are
// merged, its share has no order, and its `pin` is where the plan stands (Build)
struct Member
{
    Snapshot const* bot{nullptr};
    RouteContext const* context{nullptr};
    Goals::Situation const* situation{nullptr};
    NodeRoute::Search search;
    bool away{false};
    bool asker{false};
    bool person{false};
    Pin pin{};
};

// Groups-2 GR13 (GR.8): whom a plan is made for: one to MAX_MEMBERS bots and at most MAX_PERSONS persons, so a
// company's person beside four bots is planned (a party of five) and a person alone is not
inline bool Seated(std::span<Member const> members)
{
    std::size_t const persons = static_cast<std::size_t>(
        std::count_if(members.begin(), members.end(), [](Member const& member) { return member.person; }));
    std::size_t const bots = members.size() - persons;
    return bots && bots <= MAX_MEMBERS && persons <= MAX_PERSONS;
}

// GR13: the company's pinned person, the plan's stand (Build); null without one
inline Member const* PinnedOf(std::span<Member const> members)
{
    auto const pinned = std::find_if(members.begin(), members.end(),
                                     [](Member const& member) { return member.person && member.pin.node; });
    return pinned == members.end() ? nullptr : &*pinned;
}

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
// no credit. Its worth is what its own credits earn it by its own prices (Project). Its minutes (WS18c, WS.57: help is
// no lost time) are the route's less those of its help stops at which another member has work, their walks and stays;
// `idle`: it has no stop of its own, so no figure (QuestGroupRules::Figures). A group of one's is the bot's own
// route's, the figure a member's share is compared with.
// WS16b (WS.42): party[i], the stop's work is the plan's only for the party: worked together (MarkParty)
struct MemberRoute
{
    std::vector<QuestOrder> orders;
    std::vector<bool> help;
    std::vector<bool> party;
    std::vector<float> stops;  // its worth at each stop
    float worth{0.0f};
    float minutes{0.0f};
    bool idle{false};
};

struct MemberShare
{
    MemberRoute route;
    // Per far route of the group's (no member is named `far` or `near`: empty macros of the Windows headers, and
    // the server includes this header since WS13a's group job)
    std::vector<MemberRoute> farShares;
    std::vector<SharedQuest> shares;  // the quests shared to it
    // WS20c (WS.81): the member's own yellow takes (Listing::yellowTakes), which its copy of the group's route carries
    // so the log's accept and drop read its count, not the group's (none)
    std::uint32_t yellowTakes{0};
    // WS20f (WS.84): the member stands off the plan's map (Plan::map), away by map; its route is one far order, the
    // trip to the group's stop (Detail::FarShare), or none with no stop
    bool offMap{false};
    bool person{false};  // groups-2 GR13: the person's share, which has no order: nobody is asked to run it
    // PY18a: every order of the share is the member's own safe visit (a sick member's listing and no help order), which
    // its copy of the group's route carries so the sick gate passes it; a share that helps at a mate's stop is unsafe
    bool safeVisits{false};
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
    // WS3a: the elite and group quests listed (needs and takes, not hand-ins), sorted; the route's eliteOffers are the
    // members', one per quest
    std::vector<std::uint32_t> eliteListed;
    EliteQuest::Party side;  // WS17e (WS.50): the strength the plan was made for, the members not away
    std::uint32_t map{0};    // WS20f (WS.84): the map the plan is made for (QuestGroupRules::PlanMap)
    // Groups-2 GR13 (GR.8): a pinned plan's free plan, the plan of the same members without the pin (what the group
    // would do if free: GR15's suggestion and stay rule read it); null on every other plan
    std::shared_ptr<Plan const> freePlan;
};

// WS20f (WS.84): no plan, no group (QuestGroupRules::NoPlan over the plan's shares): no member on the plan's map has
// an order, also a plan of no member; `leftOut`: a member waited out is still the group's (QuestGroupRules::NoPlan).
// Groups-2 GR13 (GR.8): a plan with the person's share is a company's, never no plan
inline bool NoPlan(Plan const& plan, bool leftOut = false)
{
    std::array<QuestGroupRules::PlanShare, MAX_SEATS> shares{};
    std::size_t const count = std::min(plan.members.size(), MAX_SEATS);
    for (std::size_t i = 0; i < count; ++i)
        shares[i] = {plan.members[i].offMap, !plan.members[i].route.orders.empty(), plan.members[i].person};
    return QuestGroupRules::NoPlan(std::span<QuestGroupRules::PlanShare const>(shares.data(), count), leftOut);
}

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

// WS.35: a node any member's memory leaves out is left out; a node seen empty by several, as the latest saw it; WS16b
// (WS.40): a node's danger entries of several members, the strongest (SortMemory)
// CN.40: danger nobody judged (`lone`) does not bind a party, so it is not joined. BA.3: a creature's mark of one
// member closes for the group, the nodes it names with the dry ones
inline void JoinMemory(NodeMemory& joined, NodeMemory const& memory)
{
    joined.dry.insert(joined.dry.end(), memory.dry.begin(), memory.dry.end());
    joined.shut.insert(joined.shut.end(), memory.shut.begin(), memory.shut.end());
    joined.emptied.insert(joined.emptied.end(), memory.emptied.begin(), memory.emptied.end());
    joined.danger.insert(joined.danger.end(), memory.danger.begin(), memory.danger.end());
    joined.creatures.insert(joined.creatures.end(), memory.creatures.begin(), memory.creatures.end());
}

// WS16b: whether danger entry `a` is stronger than `b`, both read at the lower of their levels (EliteQuest::StrengthAt)
inline bool Stronger(DangerNode const& a, DangerNode const& b)
{
    std::uint8_t const level = std::min(a.level, b.level);
    return EliteQuest::StrengthAt(a.strength, a.level, level) > EliteQuest::StrengthAt(b.strength, b.level, level);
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
    std::sort(memory.danger.begin(), memory.danger.end(), [](DangerNode const& a, DangerNode const& b)
              { return std::tie(a.node, a.level, a.strength) < std::tie(b.node, b.level, b.strength); });
    std::vector<DangerNode> strongest;
    for (DangerNode const& entry : memory.danger)
        if (strongest.empty() || strongest.back().node != entry.node)
            strongest.push_back(entry);
        else if (Stronger(entry, strongest.back()))
            strongest.back() = entry;
    memory.danger = std::move(strongest);
    std::sort(memory.creatures.begin(), memory.creatures.end());
    memory.creatures.erase(std::unique(memory.creatures.begin(), memory.creatures.end()), memory.creatures.end());
}

// The group's search (plan 3.9 point 2): from the group's start each member walks from its own place and a node costs
// the slowest arrival (the most seconds of the members' searches); a later step starts at the stop before, where the
// group stands, and walks the slowest member's way. A failed search of any member fails the step
inline NodeRoute::Search GroupSearch(std::span<Member const> members, std::size_t slowest, Place const& start)
{
    return [members, slowest, start](Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
    {
        NodeRoute::Search const& later = members[slowest].search;
        TravelRoute::NodeCosts costs = later(from, boundSeconds, wanted);
        if (from.map != start.map || from.x != start.x || from.y != start.y || from.z != start.z)
            return costs;
        for (std::size_t i = 0; i < members.size(); ++i)
        {
            if (i == slowest)
                continue;
            TravelRoute::NodeCosts const other = members[i].search(members[i].bot->position, boundSeconds, wanted);
            if (costs.failure == TravelRoute::Failure::None)
                costs.failure = other.failure;
            costs.seconds.resize(std::max(costs.seconds.size(), other.seconds.size()), TravelRoute::UNREACHED);
            // Logic cost LG18: a node either search left unsettled (NOT_SEARCHED, not a number) stays unsettled
            for (std::size_t node = 0; node < costs.seconds.size(); ++node)
            {
                float const theirs = node < other.seconds.size() ? other.seconds[node] : TravelRoute::UNREACHED;
                costs.seconds[node] = TravelRoute::Searched(costs.seconds[node]) && TravelRoute::Searched(theirs)
                                          ? std::max(costs.seconds[node], theirs)
                                          : TravelRoute::NOT_SEARCHED;
            }
            costs.expandedNodes += other.expandedNodes;
            costs.cut = costs.cut || other.cut;
        }
        return costs;
    };
}

// The kind of the order's need by its quest's objective; NeedKind::Count: a hand-in, a take or no such objective
inline QuestFields::NeedKind KindAt(QuestIndex const& index, QuestOrderNeed const& need, std::uint8_t team)
{
    QuestRecord const* quest = index.Find(need.quest);
    if (!quest || need.objective >= QuestExec::ObjectiveCount(*quest))
        return QuestFields::NeedKind::Count;
    return QuestFields::Detail::KindOf(QuestExec::WorkOf(QuestExec::ObjectiveAt(*quest, need.objective), team));
}

// Whether the order's need is a kill objective of its quest (a help order seeks those)
inline bool IsKill(QuestIndex const& index, QuestOrderNeed const& need, std::uint8_t team)
{
    return KindAt(index, need, team) == QuestFields::NeedKind::Kill;
}

// WS17e (WS.50): whether the need is a fight of an elite or group quest (Take::GROUP_FLAGS) whose target the member
// `alone` does not hold; a quest no party may list (EliteQuest::NEVER_FLAGS) is no party stop
inline bool EliteUnheld(QuestIndex const& index, QuestOrderNeed const& need, EliteQuest::Party const& alone)
{
    QuestRecord const* quest = index.Find(need.quest);
    return quest && (quest->flags & Take::GROUP_FLAGS) && !(quest->flags & EliteQuest::NEVER_FLAGS) &&
           !EliteQuest::Holds(alone, EliteQuest::FoeOf(*quest));
}

// Groups-guilds WS16b (WS.42): marks each member's stops whose work the plan lists only for the party
// (MemberRoute::party): a stop with a field need at a node of `danger` whose entry the member `alone`, a party of one,
// does not hold against. Planner-9 PR6: any field work (KindAt: no hand-in, no take), as the listing's own test
// (Offers::List), an escort and an object too. WS17e (WS.50): or a fight need (NodeRoute::FightWork) of an elite or
// group quest whose target it alone does not hold (EliteUnheld). The route listed it, so the party holds
inline void MarkParty(QuestIndex const& index, std::span<QuestOrder const> orders, std::span<DangerNode const> danger,
                      std::span<EliteQuest::Party const> alone, std::uint8_t team, std::vector<MemberRoute>& routes)
{
    for (std::size_t m = 0; m < routes.size(); ++m)
    {
        std::vector<bool>& party = routes[m].party;
        party.assign(orders.size(), false);
        for (std::size_t s = 0; s < orders.size(); ++s)
        {
            bool const unheld = orders[s].node && NodeRoute::Unheld(danger, alone[m], orders[s].node);
            party[s] = std::any_of(orders[s].expected.begin(), orders[s].expected.end(),
                                   [&](QuestOrderNeed const& need)
                                   {
                                       QuestFields::NeedKind const kind = KindAt(index, need, team);
                                       return (unheld && kind != QuestFields::NeedKind::Count) ||
                                              (NodeRoute::FightWork(kind) && EliteUnheld(index, need, alone[m]));
                                   });
            // WS16d-3: the member's own order carries the mark to its executor (QuestOrder::party)
            if (s < routes[m].orders.size())
                routes[m].orders[s].party = party[s];
        }
    }
}

// Groups-guilds WS18f (WS.65): a member as the service stop reads it: its errands (Goals::GroupErrandsOf) and its
// places that serve it (Goals::Situation::servicePlaces)
struct ServiceAsk
{
    Goals::GroupErrands errands;
    std::span<WorldTravel::WantedService const> places;
};

// The group's service stop (ServiceStopOf): its place, each member's errands there (QuestOrder::services; 0: it
// waits), the due errands it serves, whether a sale or repair is among them (QuestOrder::urgent) and the slowest
// member's straight walk to it; `covered` 0: none is listed
struct ServiceStop
{
    WorldTravel::WantedService at;
    std::array<std::uint16_t, MAX_MEMBERS> errands{};
    std::array<std::uint16_t, MAX_MEMBERS> due{};  // each member's due errands (Goals::GroupErrands::due)
    std::uint32_t covered{0};
    bool urgent{false};
    float walkMinutes{0.0f};
};

// Two entries are one place: the same creature within the join distance
inline bool SamePlace(WorldTravel::WantedService const& a, WorldTravel::WantedService const& b)
{
    return a.Entry == b.Entry && WorldTravel::Yards(a.Place, b.Place) <= WorldTravel::STOP_JOIN_YARDS;
}

// The services `place` gives the member (bits by kind): its own entries at that place
inline std::uint16_t ServedAt(ServiceAsk const& ask, WorldTravel::WantedService const& place)
{
    std::uint16_t served = 0;
    for (WorldTravel::WantedService const& entry : ask.places)
        if (SamePlace(entry, place))
            served |= Goals::ErrandBit(entry.Kind);
    return served;
}

// WS18f's cover rule (WS.65): a service stop is listed iff a member's place on the group's map serves a member's due
// errand. Of those places the one serving the most due errands (each member's due kinds), ties to the shorter straight
// walk from `start` at `runSpeed` (the slowest member's), then the lower entry. Each member's errands there: its due
// and wanted ones the place serves it (a wanted one only rides on the stop); what it cannot serve waits for a later
// plan
inline ServiceStop ServiceStopOf(std::span<ServiceAsk const> asks, Place const& start, float runSpeed)
{
    ServiceStop best;
    if (asks.size() > MAX_MEMBERS)
        return best;
    for (ServiceAsk const& owner : asks)
        for (WorldTravel::WantedService const& place : owner.places)
        {
            if (!place.Entry || place.Place.MapId != start.map)
                continue;
            std::uint32_t covered = 0;
            for (ServiceAsk const& ask : asks)
                covered += static_cast<std::uint32_t>(
                    std::popcount(static_cast<unsigned>(ServedAt(ask, place) & ask.errands.due)));
            float const yards = std::hypot(place.Place.X - start.x, place.Place.Y - start.y);
            float const walk = runSpeed > 0.0f ? yards / runSpeed / QuestFields::SECONDS_PER_MINUTE : 0.0f;
            if (!covered || covered < best.covered ||
                (covered == best.covered &&
                 (walk > best.walkMinutes || (walk == best.walkMinutes && place.Entry >= best.at.Entry))))
                continue;
            best.at = place;
            best.covered = covered;
            best.walkMinutes = walk;
        }
    if (best.covered)
        for (std::size_t m = 0; m < asks.size(); ++m)
        {
            std::uint16_t const served = ServedAt(asks[m], best.at);
            best.errands[m] = static_cast<std::uint16_t>(served & (asks[m].errands.due | asks[m].errands.wanted));
            best.due[m] = asks[m].errands.due;
            best.urgent = best.urgent || (served & asks[m].errands.due & Goals::URGENT_ERRANDS);
        }
    return best;
}

// The order of the group's service stop: a way to its place (node 0), the visit's stay, the members' errands joined
inline QuestOrder ServiceOrder(ServiceStop const& stop)
{
    QuestOrder order;
    order.word = QuestOrderWord::Way;
    order.end = QuestOrderEnd::Arrived;
    order.stop = QuestStopKind::Service;
    order.mapId = stop.at.Place.MapId;
    order.x = stop.at.Place.X;
    order.y = stop.at.Place.Y;
    order.z = stop.at.Place.Z;
    order.cell = FieldCellKeyAt(order.mapId, order.x, order.y);
    order.walkMinutes = stop.walkMinutes;
    order.minutes = Goals::VISIT_MINUTES;
    order.pricedMinutes = Goals::VISIT_MINUTES;
    order.serviceEntry = stop.at.Entry;
    order.urgent = stop.urgent;
    for (std::uint16_t const errands : stop.errands)
        order.services |= errands;
    return order;
}

// Each member's part of a route (MemberRoute): its own needs of each stop, read off its own log as its own route
// would advance it (Route::Advance, one need at a time so that a take opens what the stop works of it), and what they
// earn it: each credit at the worth per credit its need had when it came into the log (the pull then, questing-4
// QU39). The pull read anew after each stop ranks the route's choices; earnings counted by it would grow with the
// stops a quest's work is split over, so a slower bot alone, finishing a quest over two stays, would earn more for the
// same work than a group finishing it in one. Counted at entry, a quest's remaining work earns its worth once.
// WS18c: a stop at which only other members have work costs the member nothing; a group of one keeps `minutes` as is.
// WS18f: a service stop is no member's work nor help (no kill sought there) and counts in no figure: `minutes` leaves
// it out (the upkeep a member's own route leaves out too), so a full bag moves no member's figure.
// Planner-9 PR6: `left`, per member the stops it leaves to its mates (LeaveToMates; empty: none): it has nothing to do
// there, and what rests on their work (a hand-in) does not come up at a later stop
inline std::vector<MemberRoute> Project(QuestIndex const& index, std::span<QuestOrder const> orders, float minutes,
                                        std::span<std::vector<QuestFields::Need> const> ownNeeds,
                                        std::span<Route::Ask const> ownAsks, std::uint8_t team,
                                        std::span<std::vector<bool> const> left = {})
{
    std::size_t const count = ownNeeds.size();
    std::vector<MemberRoute> routes(count);
    std::vector<std::uint8_t> workers(orders.size(), 0);  // per stop: the members with work of their own there
    for (std::size_t m = 0; m < count; ++m)
    {
        Route::Log log{ownNeeds[m]};
        std::vector<float> earns;  // per need of the log: its worth per credit when it came in
        earns.reserve(log.needs.size());
        for (QuestFields::Need const& need : log.needs)
            earns.push_back(need.worthPerCredit);
        MemberRoute& route = routes[m];
        for (std::size_t s = 0; s < orders.size(); ++s)
        {
            QuestOrder const& order = orders[s];
            QuestOrder mine = order;
            mine.expected.clear();
            float worth = 0.0f;
            bool const leaves = m < left.size() && s < left[m].size() && left[m][s];
            for (QuestOrderNeed const& expected : order.expected)
            {
                if (leaves || !(expected.members & Bit(m)))
                    continue;
                auto const it = std::find_if(
                    log.needs.begin(), log.needs.end(), [&expected](QuestFields::Need const& need)
                    { return need.left && need.quest == expected.quest && need.objective == expected.objective; });
                if (it == log.needs.end())
                    continue;
                QuestOrderNeed const own{expected.quest, expected.objective, std::min(it->left, expected.credits)};
                worth += static_cast<float>(own.credits) * earns[static_cast<std::size_t>(it - log.needs.begin())];
                mine.expected.push_back(own);
                QuestOrder one;
                one.expected.push_back(own);
                Route::Advance(index, ownAsks[m], log, one);
                for (std::size_t n = earns.size(); n < log.needs.size(); ++n)
                    earns.push_back(log.needs[n].worthPerCredit);
            }
            bool const help = mine.expected.empty();
            if (!help)
                workers[s] |= Bit(m);
            if (help && !leaves)
                for (QuestOrderNeed const& expected : order.expected)
                    if (IsKill(index, expected, team))
                        mine.expected.push_back({expected.quest, expected.objective, 0, expected.members});
            route.orders.push_back(std::move(mine));
            route.help.push_back(help);
            route.stops.push_back(worth);
            route.worth += worth;
        }
    }
    for (std::size_t m = 0; m < count; ++m)
    {
        MemberRoute& route = routes[m];
        float helped = 0.0f;
        bool own = false;
        for (std::size_t s = 0; s < orders.size(); ++s)
        {
            if (orders[s].stop == QuestStopKind::Service)
                continue;
            own = own || (workers[s] & Bit(m));
            if (workers[s] && !(workers[s] & Bit(m)))
                helped += orders[s].walkMinutes + orders[s].pricedMinutes;
        }
        route.minutes = helped > 0.0f ? std::max(minutes - helped, 0.0f) : minutes;
        route.idle = !own;
    }
    return routes;
}

// Groups and guilds WS20f3 (WS.84): whether a member's order gives it something to do: a need of its own, the kills
// of a stop it helps at (Project), a service stop (WS18g: its errand there, or its wait) or a far stop (the group's
// trip). A help order at a stop with no kill for a helper (a mate's drop, object, take or hand-in) seeks nothing
inline bool Seeks(QuestOrder const& order)
{
    return !order.expected.empty() || order.stop == QuestStopKind::Service || order.stop == QuestStopKind::Far;
}

// WS20f (WS.84): the group's stop a member off the plan's map travels to: the route's first stop, past a service stop
// when a quest or far stop follows; none without a route
inline QuestOrder const* GroupStop(Goals::RoutePlan const& route)
{
    auto const stop = std::find_if(route.orders.begin(), route.orders.end(),
                                   [](QuestOrder const& order) { return order.stop != QuestStopKind::Service; });
    if (stop != route.orders.end())
        return &*stop;
    return route.orders.empty() ? nullptr : &route.orders.front();
}

// The share of a member with nothing to do in the plan: one far order, the way to the group's stop (its node and
// place; no work of its own there), so it starts from any map (NextOrderOnMap passes a far stop) and ends on arrival;
// no figure (idle). A member off the plan's map gets it (WS20f), and one on it whose share seeks nothing (Along)
inline MemberRoute FarShare(QuestOrder const& stop)
{
    QuestOrder order;
    order.word = QuestOrderWord::Way;
    order.end = QuestOrderEnd::Arrived;
    order.stop = QuestStopKind::Far;
    order.node = stop.node;
    order.mapId = stop.mapId;
    order.x = stop.x;
    order.y = stop.y;
    order.z = stop.z;
    order.cell = stop.cell;
    MemberRoute route;
    route.orders.push_back(order);
    route.help.push_back(true);
    route.party.push_back(false);
    route.stops.push_back(0.0f);
    route.idle = true;
    return route;
}

// WSL3g-fix (WS.46, WS.48, WS.84; replaces WS20f3's empty share): a member's share that seeks nothing at any stop (a
// help share at a mate's drop, object, take or hand-in) is the way to the group's stop, the share a member off the
// map gets: the member goes with the group and has no work there, the walk ends on arrival, then it answers no option
// once per inputs (QuestGroupBoard::NoteNoOptions). A share with one stop that seeks something keeps every stop. Its
// figures stay the projection's
inline void Along(MemberRoute& route, Goals::RoutePlan const& plan)
{
    if (route.orders.empty() || std::any_of(route.orders.begin(), route.orders.end(), Seeks))
        return;
    QuestOrder const* const stop = GroupStop(plan);
    if (!stop)
        return;
    float const minutes = route.minutes;
    float const worth = route.worth;
    bool const idle = route.idle;
    route = FarShare(*stop);
    route.minutes = minutes;
    route.worth = worth;
    route.idle = idle;
}

// Planner-9 PR6: a member with nothing to do at the group's stop (GroupStop) goes on to its share's next stops alone,
// while its mates work that one. Of those it leaves the ones only the party holds (MarkParty): alone it would refuse
// the fights there, and the order would end in danger and come again. It works what it holds alone, else its share is
// the way to its mates (Along). A member the group's stop gives something goes there, and keeps every stop. Only its
// own orders change: its figures and the other members' shares stay. The marks are MarkParty's
inline void LeaveToMates(QuestIndex const& index, Goals::RoutePlan const& plan, float minutes,
                         std::span<std::vector<QuestFields::Need> const> ownNeeds, std::span<Route::Ask const> ownAsks,
                         std::uint8_t team, std::vector<MemberRoute>& routes)
{
    QuestOrder const* const stop = GroupStop(plan);
    if (!stop)
        return;
    std::size_t const at = static_cast<std::size_t>(stop - plan.orders.data());
    std::vector<std::vector<bool>> left(routes.size());
    bool any = false;
    for (std::size_t m = 0; m < routes.size(); ++m)
    {
        if (Seeks(routes[m].orders[at]))
            continue;
        left[m] = routes[m].party;
        any = any || std::find(left[m].begin(), left[m].end(), true) != left[m].end();
    }
    if (!any)
        return;
    std::vector<MemberRoute> own = Project(index, plan.orders, minutes, ownNeeds, ownAsks, team, left);
    for (std::size_t m = 0; m < routes.size(); ++m)
    {
        if (std::find(left[m].begin(), left[m].end(), true) == left[m].end())
            continue;
        routes[m].orders = std::move(own[m].orders);
        routes[m].help = std::move(own[m].help);
        routes[m].party.assign(routes[m].orders.size(), false);
    }
}

// Groups-2 GR13 (GR.8): whether a place lies within the pin's reach, on its map and flat (a node's height and the
// person's differ by the ground, not the way)
inline bool WithinPin(Pin const& pin, std::uint32_t map, float x, float y)
{
    return map == pin.place.map && std::hypot(x - pin.place.x, y - pin.place.y) <= pin.reachYards;
}

// GR13: the pin as a company's first stop: the way to the person's place, ended on arrival, with no work there
inline QuestOrder PinOrder(Pin const& pin)
{
    QuestOrder order;
    order.word = QuestOrderWord::Way;
    order.end = QuestOrderEnd::Arrived;
    order.node = pin.node;
    order.mapId = pin.place.map;
    order.x = pin.place.x;
    order.y = pin.place.y;
    order.z = pin.place.z;
    order.cell = FieldCellKeyAt(pin.place.map, pin.place.x, pin.place.y);
    return order;
}

// GR13: a company's walks, the slowest bot's from where the group stands, with every node beyond the pin's reach
// unreached, so each stop of its plan lies within the reach (the held stop's, WS.46). O(nodes) beside each search
inline NodeRoute::Search PinSearch(TravelGraph const& graph, NodeRoute::Search walk, Pin const& pin)
{
    return [&graph, walk = std::move(walk), pin](Place const& from, float boundSeconds,
                                                 std::span<std::uint32_t const> wanted)
    {
        TravelRoute::NodeCosts costs = walk(from, boundSeconds, wanted);
        std::size_t const nodes = std::min<std::size_t>(costs.seconds.size(), graph.NodeCount());
        for (std::size_t node = 0; node < nodes; ++node)
        {
            TravelGraphNode const& at = graph.GetNode(static_cast<std::uint32_t>(node));
            if (!WithinPin(pin, at.mapId, at.x, at.y))
                costs.seconds[node] = TravelRoute::UNREACHED;
        }
        return costs;
    };
}
}  // namespace Detail

// The group's plan (Plan) of up to MAX_MEMBERS members on one map. The members' lists are their own routes' (by their
// own prices, facts, given-up quests and memory; GoalRoute::ListNeeds), `eliteAllowed` their elite and group quests'
// that the party holds against (WS3a: the members' summed fight strength, EliteQuest::FightStrength, in every
// member's pricing and facts; without it a group's lists hold none). Instance quests never. A quest a member holds that
// is shareable (QuestFlag::SHAREABLE) and that another may take by its own facts (Take::May) is that one's at once, at
// its place with no walk: its needs as a take opens them, its take at the givers left out. The group's ask (WS.35): the
// lowest member's level, the slowest member's run speed and place, the crowd without the members, no draw, no far pick
// and no stop under way, the union of their memories and wanted services; each member's needs keep their prices and
// their follow-ups and hand-ins are their own (Route::MemberAsk). WS16b (WS.40, WS.42): a node's fight needs are
// listed only when the side holds against its danger entry (NodeRoute::Ask::dangerNodes; the party's summed strength
// whether or not `eliteAllowed`), and each member's stop it alone would not hold is marked (MarkParty). A group of one
// is the bot's own route: its ask, search (hearthstone and all), crowd, draw, far pick and far moves. The meter is the
// caller's or one of its own. WS17b (WS.48): `held`, the group's held stop (QuestGroupRules::Stop's word and node), is
// the route's first stop while the members' needs and memories list its node (NodeRoute::Ask::held), a free choice
// otherwise; node 0 is the build of before, and a group of one never reads it. WS17e (WS.50): a member away
// (Member::away) adds nothing to the side (Plan::side) and keeps its needs and share. WS18f (WS.55, WS.65, WS.66): a
// group's plan holds a service stop first when a member's errand is due (Detail::ServiceStopOf) and the far stop when
// the area is spent or, groups-2 GR2 (GR.4), the best far move beats the near route by the replan margin
// (Detail::FarBeatsNear) (QuestOrder::stop); a depth with zones and far places is the board's to pass (WS18h). WS18h:
// `heldFar`, the group's held far stop (its order when the hold took it) while a present member is short of it: the
// plan's first stop stays that node until the hold ends it (a member crossing a zone border asks a plan from mid-way,
// whose far pick may differ): the far route there as priced now, else the held order itself. WS20f (WS.84): this is
// Detail::BuildOn, for the members on the plan's map in a group of `groupSize`; Build (below) splits them by map
namespace Detail
{
// Groups-2 GR2 (GR.4): the lone bot's comparison on a group's figures: the far move's worth per minute
// (Goals::FarMove::perMinute) beats the near route's (its minutes at least Goals::MIN_OPTION_MINUTES) by the margin.
// Equal within the margin stays near; a figure that is not finite never moves
inline bool FarBeatsNear(float nearWorth, float nearMinutes, float farPerMinute, float margin = Goals::REPLAN_MARGIN)
{
    if (!std::isfinite(nearWorth) || !std::isfinite(nearMinutes) || !std::isfinite(farPerMinute) ||
        !std::isfinite(margin) || !(farPerMinute > 0.0f))
        return false;
    float const nearRate = std::max(nearWorth, 0.0f) / std::max(nearMinutes, Goals::MIN_OPTION_MINUTES);
    return farPerMinute > nearRate * (1.0f + std::max(margin, 0.0f));
}

inline Plan BuildOn(TravelGraph const& graph, NodeTargets const& targets, std::span<Member const> members,
                    std::size_t groupSize, GoalRoute::Depth const& depth, NodeRoute::Meter* meter, bool eliteAllowed,
                    UnderWay const& held, QuestOrder const* heldFar)
{
    Plan result;
    std::size_t const count = members.size();
    if (!Seated(members))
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
    // Groups-2 GR13 (GR.8): the plan's walks and level are its bots'; a pinned person's place is where it stands, its
    // lists and walks start there, and it holds no stop of before (the pin is the stop) and no far place: a far
    // move, like an errand, is the person's to choose
    Member const* const pinned = PinnedOf(members);
    if (pinned)
        heldFar = nullptr;
    std::size_t const firstBot = static_cast<std::size_t>(
        std::find_if(members.begin(), members.end(), [](Member const& member) { return !member.person; }) -
        members.begin());
    std::size_t slowest = firstBot;
    std::size_t lowest = firstBot;
    for (std::size_t i = firstBot + 1; i < count; ++i)
    {
        if (members[i].person)
            continue;
        if (NodeSearchSpeed(members[i].bot->route) < NodeSearchSpeed(members[slowest].bot->route))
            slowest = i;
        if (members[i].bot->level < members[lowest].bot->level)
            lowest = i;
    }
    Snapshot const& lead = *members[slowest].bot;
    bool const alone = groupSize == 1;
    // QuestFields::Needs' size: a group's elite quests come from its strength (pricing.party), never its size
    std::uint8_t const listedSize = alone ? lead.groupSize : 1;
    result.slowest = slowest;
    result.level = members[lowest].bot->level;
    result.runSpeed = NodeSearchSpeed(lead.route);

    std::vector<GoalRoute::Listing> listings;
    listings.reserve(count);
    for (Member const& member : members)
    {
        listings.push_back(GoalRoute::ListingOf(*member.bot, *member.context, *member.situation, depth));
        // GR13: no taste or danger entry is read from the person
        if (member.person)
        {
            listings.back().pricing.taste = nullptr;
            listings.back().remembered = {};
        }
    }
    if (alone)
        GoalRoute::LeaveForCompany(listings.front(), *members.front().situation, lead.groupSize);
    // WS16b: each member alone, a party of one (ListingOf), and the side, the bot alone or the party; WS17e
    // (WS.50): the party of the members not away; groups-2 GR13: the person adds nothing to it
    std::vector<EliteQuest::Party> soloParties;
    std::vector<EliteQuest::Fighter> fighters;
    for (Member const& member : members)
    {
        std::array<EliteQuest::Fighter, 1> const self{GoalRoute::FighterOf(*member.bot)};
        if (!member.away && !member.person)
            fighters.push_back(self.front());
        soloParties.push_back(EliteQuest::FightStrength(self));
    }
    EliteQuest::Party const side = alone ? listings.front().pricing.party : EliteQuest::FightStrength(fighters);
    if (!alone)
        for (GoalRoute::Listing& listing : listings)
            listing.pricing.party = eliteAllowed ? side : EliteQuest::Party{};
    result.side = side;
    GoalRoute::AskParts parts;
    NodeRoute::Ask ask = GoalRoute::AskOf(lead, *members[slowest].context, *members[slowest].situation, depth,
                                          listings[slowest], parts, meter);
    NodeMemory memory;
    std::vector<WorldTravel::WantedService> services;
    bool sick = false;
    if (!alone)
    {
        std::vector<std::uint32_t> ownNodes;
        for (std::size_t i = 0; i < count; ++i)
        {
            if (members[i].person)
                continue;  // GR13: no errand, danger entry, sickness or field of the person's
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
        ask.dangerNodes = memory.danger;
        ask.closedCreatures = memory.creatures;
        ask.side = side;
        ask.crowd = parts.crowd;
        ask.services = services;
        ask.underWay = {};
        ask.held = held;
        ask.farPlaces = sick ? 0 : depth.farPlaces;
        ask.safe = nullptr;
        ask.farPick = nullptr;
        ask.draw = nullptr;
        if (pinned)
        {
            ask.mapId = pinned->pin.place.map;
            ask.x = pinned->pin.place.x;
            ask.y = pinned->pin.place.y;
            ask.z = pinned->pin.place.z;
            ask.held = {};
            ask.farPlaces = 0;
        }
    }
    GoalRoute::SetOwnArea(ask, graph);  // from the place the route starts at, the pinned one too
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
    {
        if (!members[i].person)
        {
            GoalRoute::ListNeeds(listings[i], index, *members[i].bot, *members[i].situation, listedSize, ask.mapId,
                                 ask.x, ask.y, ask.farPlaces, *meter);
            continue;
        }
        // GR13: the person's needs are its log's, never a sick bot's safe visits, and it offers no elite quest (an
        // assembly is no company's choice)
        Goals::Situation quiet = *members[i].situation;
        quiet.sickSafePlace = nullptr;
        GoalRoute::ListNeeds(listings[i], index, *members[i].bot, quiet, listedSize, ask.mapId, ask.x, ask.y,
                             ask.farPlaces, *meter);
        listings[i].eliteOffers.clear();
    }
    result.members.resize(count);
    for (std::size_t i = 0; i < count; ++i)
        result.members[i].yellowTakes = listings[i].yellowTakes;
    // GR13: the person takes no shared quest and shares none: a share is a bot's quest share, at the first stop
    for (std::size_t i = 0; i < count && !alone; ++i)
    {
        if (members[i].person)
            continue;
        Take::Facts const facts = GoalRoute::FactsOf(*members[i].bot, listings[i]);
        std::vector<SharedQuest>& shares = result.members[i].shares;
        // WS20c (WS.81): a share is a take, the receiver's own log rule decides (the green rule of ListNeeds)
        auto const green = [&members, &listings, i](QuestRecord const& quest)
        {
            return QuestLog::GreenBesideYellow(
                QuestLog::GreenWork(quest, members[i].bot->level, members[i].bot->craftQuest,
                                    QuestFields::WorkLeft(quest, {})),
                listings[i].yellowTakes);
        };
        for (std::size_t k = 0; k < count; ++k)
            for (QuestSlot const& slot : members[k].bot->quests)
            {
                if (k == i || members[k].person)
                    break;
                QuestRecord const* quest = slot.quest ? index.Find(slot.quest) : nullptr;
                if (!quest || !(quest->flags & QuestFlag::SHAREABLE) || Take::May(*quest, facts) || green(*quest) ||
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
    // Groups and guilds WS13b: a member held from quests by a test (Situation::questsHeld, the constraint noquest)
    // works none of the group's: it lists no need, takes no shared quest and helps at every stop
    for (std::size_t i = 0; i < count && !alone; ++i)
        if (members[i].situation->questsHeld)
        {
            listings[i].needs.clear();
            result.members[i].shares.clear();
        }

    std::vector<std::vector<QuestFields::Need>> ownNeeds;
    std::vector<QuestFields::Need> needs;
    std::vector<Goals::EliteOffer> eliteOffers;
    for (std::size_t i = 0; i < count; ++i)
    {
        for (QuestFields::Need const& need : listings[i].needs)
            if (QuestRecord const* quest = index.Find(need.quest);
                quest && (quest->flags & Take::GROUP_FLAGS) && need.kind != QuestFields::NeedKind::HandIn)
                result.eliteListed.push_back(need.quest);
        for (Goals::EliteOffer& offer : listings[i].eliteOffers)
            if (std::none_of(eliteOffers.begin(), eliteOffers.end(),
                             [&offer](Goals::EliteOffer const& held) { return held.quest == offer.quest; }))
                eliteOffers.push_back(std::move(offer));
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
    std::sort(result.eliteListed.begin(), result.eliteListed.end());
    result.eliteListed.erase(std::unique(result.eliteListed.begin(), result.eliteListed.end()),
                             result.eliteListed.end());

    std::vector<std::uint32_t> farTakes;  // PT3: the members' far lane's takes (NodeRoute::Ask::farTakes)
    for (GoalRoute::Listing const& listing : listings)
        farTakes.insert(farTakes.end(), listing.farTakes.begin(), listing.farTakes.end());
    std::sort(farTakes.begin(), farTakes.end());
    farTakes.erase(std::unique(farTakes.begin(), farTakes.end()), farTakes.end());
    ask.farTakes = farTakes;

    NodeRoute::Search const search = alone    ? members.front().search
                                     : pinned ? Detail::PinSearch(graph, members[slowest].search, pinned->pin)
                                              : Detail::GroupSearch(members, slowest, lead.position);
    // Groups and guilds WS20b (WS.80): the offers' reach from the group's first search, as a bot alone at its place
    std::vector<Snapshot const*> bots;
    for (Member const& member : members)
        if (!member.person)
            bots.push_back(member.bot);
    GoalRoute::EliteReach reach = GoalRoute::EliteReachOf(graph, targets, index, eliteOffers, bots, ask.mapId);
    NodeRoute::Search const reaching =
        eliteOffers.empty() ? NodeRoute::Search{} : GoalRoute::ReachingSearch(search, reach);
    NodeRoute::Plan plan = NodeRoute::Build(graph, targets, index, needs, ask, reaching ? reaching : search);
    GoalRoute::PlaceEliteOffers(eliteOffers, reach, graph, ask.mapId,
                                ask.boundMinutes * QuestFields::SECONDS_PER_MINUTE);
    result.route = GoalRoute::RoutePlanOf(plan);
    result.route.eliteOffers = std::move(eliteOffers);
    // Dungeons WD26: the members for the asker's dungeon option (Goals::RouteParty), their quests each once
    result.route.party.members = static_cast<std::uint8_t>(count);
    result.route.party.minLevel = members[lowest].bot->level;
    for (Member const& member : members)
    {
        result.route.party.maxLevel = std::max(result.route.party.maxLevel, member.bot->level);
        DungeonWish::AddPartyQuests(index, *member.bot, result.route.party.dungeonQuests);
    }
    result.route.deadlyFields = meter->deadlyNodes - deadlyBefore;
    if (alone)
        GoalRoute::PriceMoves(result.route.farRoutes, graph, targets, index, GoalRoute::FactsOf(lead, listings.front()),
                              listings.front().pricing, listings.front().needs, depth, lead.zone);
    else
    {
        // WS18f (WS.56, WS.66; R1): the far lane is the group's. Its moves are priced as a lone bot's (PriceMoves) by
        // the lowest member's facts and prices with no member's taste, over the merged needs, from the group's start
        // (the group's search); a zone a member may not move to is none. Once the area is spent (no near stop with
        // quest work) or, groups-2 GR2 (GR.4), the best move (Goals::BestFarRoute) earns more per minute than the near
        // route by the replan margin (Detail::FarBeatsNear, the lone bot's comparison on the group's figures), that
        // move is the plan's route, its first order the far stop. No far route stays beside the plan's, so no member
        // picks one of its own
        if (depth.zones && !result.route.farRoutes.empty())
        {
            auto pricing = listings[lowest].pricing;
            pricing.taste = nullptr;
            GoalRoute::PriceMoves(result.route.farRoutes, graph, targets, index,
                                  GoalRoute::FactsOf(*members[lowest].bot, listings[lowest]), pricing, needs, depth,
                                  lead.zone);
            std::erase_if(
                result.route.farRoutes,
                [members](Goals::RoutePlan const& route)
                {
                    return std::any_of(
                        members.begin(), members.end(), [&route](Member const& member)
                        { return !FarTaste::FarDestination(route.move.zone, member.bot->race, member.bot->level); });
                });
        }
        // WS18h-c: a member's test constraint nearspent reads the near route as spent (Situation::nearSpent)
        bool const testSpent =
            std::any_of(members.begin(), members.end(), [](Member const& member)
                        { return !member.person && member.situation && member.situation->nearSpent; });
        bool const spent = testSpent || std::none_of(result.route.orders.begin(), result.route.orders.end(),
                                                     [](QuestOrder const& order) { return !order.expected.empty(); });
        Goals::RoutePlan const* best = nullptr;
        if (heldFar && heldFar->node && !sick)
        {
            auto const there = std::find_if(
                result.route.farRoutes.begin(), result.route.farRoutes.end(), [heldFar](Goals::RoutePlan const& route)
                { return !route.orders.empty() && route.orders.front().node == heldFar->node; });
            best = there != result.route.farRoutes.end() ? &*there : nullptr;
        }
        else if (depth.zones && !pinned)
        {
            Goals::RoutePlan const* bestFar =
                Goals::BestFarRoute(result.route, members[lowest].bot->race, result.level);
            if (bestFar && (spent || FarBeatsNear(result.route.worth, result.route.minutes, bestFar->move.perMinute)))
                best = bestFar;
        }
        if (best)
        {
            Goals::RoutePlan chosen = *best;
            result.route.orders = std::move(chosen.orders);
            result.route.orders.front().stop = QuestStopKind::Far;
            result.route.worth = chosen.worth;
            result.route.minutes = chosen.minutes;
            result.route.walkCalls += chosen.walkCalls;
            result.route.noWay = false;
            result.route.cutShort = chosen.cutShort;
            result.route.move = chosen.move;
        }
        else if (heldFar && heldFar->node && !sick)
        {
            result.route.orders.assign(1, *heldFar);
            result.route.orders.front().stop = QuestStopKind::Far;
            result.route.minutes = std::max(heldFar->walkMinutes, 0.0f) + std::max(heldFar->minutes, 0.0f);
            result.route.noWay = false;
            result.route.cutShort = false;
        }
        result.route.farRoutes.clear();
    }

    // WS18f (WS.65): the service stop, the route's first, when a member's errand is due and a place of the members'
    // serves it (Detail::ServiceStopOf); a sick group's route keeps to its safe visits. The members' figures leave it
    // out (Project). CN.71: while the route still begins at the held stop, a lesson lists none
    float const figureMinutes = result.route.minutes;
    Detail::ServiceStop service;
    if (!alone && !sick && !pinned)
    {
        bool const stands = held.node && !result.route.orders.empty() && result.route.orders.front().node == held.node;
        std::vector<Detail::ServiceAsk> asks;
        for (Member const& member : members)
        {
            if (member.person)
            {
                asks.push_back({});
                continue;
            }
            Goals::GroupErrands const errands = Goals::GroupErrandsOf(*member.bot, *member.situation);
            asks.push_back({stands ? Goals::LessonsWait(errands) : errands, member.situation->servicePlaces});
        }
        service = Detail::ServiceStopOf(asks, lead.position, result.runSpeed);
        if (service.covered)
        {
            QuestOrder const order = Detail::ServiceOrder(service);
            result.route.minutes += order.walkMinutes + order.minutes;
            result.route.orders.insert(result.route.orders.begin(), order);
        }
    }

    // GR13: the pinned plan's first stop is the pin
    if (pinned)
        result.route.orders.insert(result.route.orders.begin(), Detail::PinOrder(pinned->pin));
    std::vector<MemberRoute> nearShares =
        Detail::Project(index, result.route.orders, figureMinutes, ownNeeds, ownAsks, ask.team);
    Detail::MarkParty(index, result.route.orders, ask.dangerNodes, soloParties, ask.team, nearShares);
    // A pinned plan's stops lie within the person's reach, so its mates are there
    if (!alone && !pinned)
        Detail::LeaveToMates(index, result.route, figureMinutes, ownNeeds, ownAsks, ask.team, nearShares);
    for (std::size_t i = 0; i < count; ++i)
    {
        if (service.covered && !nearShares[i].orders.empty())
        {
            nearShares[i].orders.front().services = service.errands[i];
            nearShares[i].orders.front().pressing = service.due[i];
            nearShares[i].help.front() = !service.errands[i];
            // WS18g: a member with nothing to do there waits at the stop its stay out (QuestFieldExec::End: no quiet)
            if (!service.errands[i])
                nearShares[i].orders.front().end = QuestOrderEnd::Time;
        }
        if (!alone)
            Along(nearShares[i], result.route);  // WSL3g-fix: a share that seeks nothing goes to the group's stop
        // GR13: a bot beyond the pin's reach goes to the pin; the person's share has no order
        Snapshot const& bot = *members[i].bot;
        if (pinned && !members[i].person &&
            !Detail::WithinPin(pinned->pin, bot.position.map, bot.position.x, bot.position.y))
            nearShares[i] = Detail::FarShare(result.route.orders.front());
        if (members[i].person)
        {
            nearShares[i] = MemberRoute{};
            nearShares[i].idle = true;
            result.members[i].person = true;
        }
        std::vector<bool> const& help = nearShares[i].help;
        result.members[i].safeVisits =
            listings[i].safeVisits && std::find(help.begin(), help.end(), true) == help.end();  // PY18a
        result.members[i].route = std::move(nearShares[i]);
    }
    for (std::size_t f = 0; f < result.route.farRoutes.size(); ++f)
    {
        Goals::RoutePlan const& farRoute = result.route.farRoutes[f];
        std::vector<MemberRoute> projected =
            Detail::Project(index, farRoute.orders, farRoute.minutes, ownNeeds, ownAsks, ask.team);
        Detail::MarkParty(index, farRoute.orders, ask.dangerNodes, soloParties, ask.team, projected);
        for (std::size_t i = 0; i < count; ++i)
            if (!members[i].person)
                result.members[i].farShares.push_back(std::move(projected[i]));
    }
    return result;
}

// The held stop's map: the held far order's, else the held node's; none without a held stop
inline std::optional<std::uint32_t> HeldMap(TravelGraph const& graph, UnderWay const& held, QuestOrder const* heldFar)
{
    if (heldFar && heldFar->node)
        return heldFar->mapId;
    std::uint32_t const index = held.node ? graph.IndexOfId(held.node) : TravelGraph::NO_NODE;
    if (index == TravelGraph::NO_NODE || index >= graph.NodeCount())
        return std::nullopt;
    return graph.GetNode(index).mapId;
}

// Groups-2 GR13 (GR.8): a company's plan with no bot on the person's map: the pin is its one stop and each bot's share
// the way there
inline Plan PinOnly(std::span<Member const> members, Pin const& pin, std::uint32_t map)
{
    Plan plan;
    plan.map = map;
    plan.route.orders.push_back(PinOrder(pin));
    plan.route.party.members = static_cast<std::uint8_t>(members.size());
    plan.members.resize(members.size());
    bool slowest = false;
    for (std::size_t i = 0; i < members.size(); ++i)
    {
        MemberShare& share = plan.members[i];
        share.person = members[i].person;
        if (share.person)
        {
            share.route.idle = true;
            continue;
        }
        share.offMap = members[i].bot->position.map != map;
        share.route = FarShare(plan.route.orders.front());
        if (!slowest)
            plan.slowest = i;
        slowest = true;
    }
    return plan;
}

// Groups and guilds WS20f (plan 3.14 point 8, decision WS.84): the group's plan for members on any maps. It is made for
// the members on the plan's map (QuestGroupRules::PlanMap: the held stop's while a member not away stands there, else
// the most members', the purpose asker's at a tie), as Detail::BuildOn makes it for them in a group of all. A member
// elsewhere is away by map (MemberShare::offMap): it adds nothing to the side and lists nothing, and its share is one
// far order, the trip to the group's stop (Detail::FarShare). The plan names its members in the members' order (the
// needs' marks, the shared quests' givers, the slowest) and its party (Goals::RouteParty) is every member's. With every
// member on one map the plan is BuildOn's as before. O(members) beside the build; no search of its own. Groups-2 GR13
// (GR.8): a person decides the map only by its pin (the pin's map, else it stands as one away); with no bot there the
// plan is the pin alone (PinOnly)
inline Plan OnMaps(TravelGraph const& graph, NodeTargets const& targets, std::span<Member const> members,
                   GoalRoute::Depth const& depth, NodeRoute::Meter* meter, bool eliteAllowed, UnderWay const& held,
                   QuestOrder const* heldFar)
{
    std::size_t const count = members.size();
    Member const* const pinned = PinnedOf(members);
    std::array<QuestGroupRules::MapStand, MAX_SEATS> stands{};
    for (std::size_t i = 0; i < count; ++i)
        stands[i] = {members[i].bot->position.map, members[i].away || members[i].person, members[i].asker};
    std::uint32_t const map =
        pinned ? pinned->pin.place.map
               : QuestGroupRules::PlanMap(std::span<QuestGroupRules::MapStand const>(stands.data(), count),
                                          HeldMap(graph, held, heldFar));
    std::array<Member, MAX_SEATS> present;
    std::array<std::size_t, MAX_SEATS> at{};
    std::size_t on = 0;
    bool botOn = false;
    for (std::size_t i = 0; i < count; ++i)
        if (members[i].bot->position.map == map)
        {
            botOn = botOn || !members[i].person;
            present[on] = members[i];
            at[on++] = i;
        }
    if (pinned && !botOn)
        return PinOnly(members, pinned->pin, map);
    if (on == count)
    {
        Plan plan = BuildOn(graph, targets, members, count, depth, meter, eliteAllowed, held, heldFar);
        plan.map = map;
        return plan;
    }
    Plan plan = BuildOn(graph, targets, std::span<Member const>(present.data(), on), count, depth, meter, eliteAllowed,
                        held, heldFar);
    plan.map = map;
    if (plan.members.size() != on)
        return plan;
    auto const named = [&at, on](std::uint8_t bits)
    {
        std::uint8_t out = 0;
        for (std::size_t p = 0; p < on; ++p)
            if (bits & Bit(p))
                out |= Bit(at[p]);
        return out;
    };
    auto const rename = [&named](std::vector<QuestOrder>& orders)
    {
        for (QuestOrder& order : orders)
            for (QuestOrderNeed& need : order.expected)
                need.members = named(need.members);
    };
    rename(plan.route.orders);
    std::vector<MemberShare> shares(count);
    for (std::size_t p = 0; p < on; ++p)
    {
        MemberShare& share = plan.members[p];
        rename(share.route.orders);
        for (MemberRoute& farShare : share.farShares)
            rename(farShare.orders);
        for (SharedQuest& shared : share.shares)
            shared.from = static_cast<std::uint8_t>(at[shared.from]);
        shares[at[p]] = std::move(share);
    }
    QuestOrder const* const stop = GroupStop(plan.route);
    for (std::size_t i = 0; i < count; ++i)
        if (members[i].bot->position.map != map)
        {
            shares[i].offMap = true;
            shares[i].person = members[i].person;  // GR13: the person's share has no order, here or away
            if (stop && !members[i].person)
                shares[i].route = FarShare(*stop);
            else if (members[i].person)
                shares[i].route.idle = true;
        }
    plan.members = std::move(shares);
    plan.slowest = at[plan.slowest];
    // Dungeons WD26: the asker's party is every member's
    Goals::RouteParty& party = plan.route.party;
    party = {};
    party.members = static_cast<std::uint8_t>(count);
    party.minLevel = members.front().bot->level;
    for (Member const& member : members)
    {
        party.minLevel = std::min(party.minLevel, member.bot->level);
        party.maxLevel = std::max(party.maxLevel, member.bot->level);
        DungeonWish::AddPartyQuests(*present.front().context->quests, *member.bot, party.dungeonQuests);
    }
    return plan;
}
}  // namespace Detail

// The group's plan for members on any maps (Detail::OnMaps) of one to MAX_MEMBERS bots. Groups-2 GR13 (GR.8, plan 3.3):
// and at most one person (Member::person, Seated): its needs are merged and its share has no order (nobody runs it);
// no errand, danger entry, sickness, taste or fight strength of the person's is read. With the person's pin the plan
// stands there: its first stop is the pin, its stops lie within the pin's reach and a bot beyond the reach goes to the
// pin; it holds no far stop, no service stop and no held stop, and it is never no plan (NoPlan). The plan of the same
// members without the pin, what the group would do if free, is kept beside it (Plan::freePlan)
inline Plan Build(TravelGraph const& graph, NodeTargets const& targets, std::span<Member const> members,
                  GoalRoute::Depth const& depth = {}, NodeRoute::Meter* meter = nullptr, bool eliteAllowed = true,
                  UnderWay const& held = {}, QuestOrder const* heldFar = nullptr)
{
    if (!Seated(members) ||
        std::any_of(members.begin(), members.end(), [](Member const& member) { return !member.bot; }))
        return {};
    if (!PinnedOf(members))
        return Detail::OnMaps(graph, targets, members, depth, meter, eliteAllowed, held, heldFar);
    std::array<Member, MAX_SEATS> loose;
    std::copy(members.begin(), members.end(), loose.begin());
    for (Member& member : loose)
        member.pin = {};
    std::span<Member const> const free(loose.data(), members.size());
    Plan plan = Detail::OnMaps(graph, targets, members, depth, meter, eliteAllowed, held, heldFar);
    plan.freePlan =
        std::make_shared<Plan const>(Detail::OnMaps(graph, targets, free, depth, meter, eliteAllowed, held, heldFar));
    return plan;
}

}  // namespace GroupRoute
}  // namespace Planner

#endif
