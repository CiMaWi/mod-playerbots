/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NODEOFFERS_H
#define _PLAYERBOT_NODEOFFERS_H

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "KillValues.h"
#include "NodeTargets.h"
#include "QuestFields.h"
#include "QuestOrderTypes.h"
#include "QuestPlanTypes.h"
#include "QuestRoute.h"
#include "RouteRules.h"
#include "TravelGraph.h"

// What a travel graph node offers a bot's needs in one stay (questing-2 QS24b; decisions QS.17, QS.24, QS.25), and
// the offers of a route listed need-first.
// - The offer: everything at the node competes for the stay's seconds by worth per second. A kill or use of a kind
//   the node holds is worth the chance times a credit's worth, summed over the open needs the kind serves, and costs
//   its seconds once (KillValues.h); a hand-in, a take, a talk, an explore and a need found at its places are worked
//   at their own seconds. No more of a kind than its spawns and respawns give in the stay, no more credits to a need
//   than it has left. The offer is the worth of the credits those kills are expected to bring.
// - Need-first: each open need that is not wide adds itself to the nodes that hold its sources, or, when none holds
//   one, its places' keys (NodesOfNeed). The work of a route is the sum of the needs' nodes, not nodes times needs;
//   an offer is computed when a search first prices its node and again only after one of its needs changed.
// - The gap: an open need that is not wide and that no node holds is `unreached`. A wide need is in no offer and is
//   no gap; a node on another map, beyond the search's bound or on deadly ground is no candidate and no gap.
// Pure rules for a planner worker: no game header, no config. tests/node-route-selftest.cpp proves them on planted
// graphs and node targets, the listed offers against each node offered alone over all needs
namespace Planner
{
namespace NodeRoute
{
using QuestFields::Need;
using QuestFields::NeedKind;
using QuestFields::NeedSource;

// Questing-2 QS24d: 20, not 30: over the cost bench's 60 recorded states no first stop and no route's worth per minute
// differed at a bound of 20 minutes against 30 (4 first stops did at 10), for 41 % less route time. The route's horizon
// (Route::HORIZON_MINUTES) stays 30: cut to 20 it saved 5 % and ended routes earlier (decision QS.17; the user may
// veto)
constexpr float BOUND_MINUTES = 20.0f;              // a step's search prices no node beyond it
constexpr char const* GAP_UNREACHED = "unreached";  // the gap's word

// One search of a route step: the bot's seconds from a place to every node within the bound (TravelRoute::CostsFrom,
// bound by the caller to the graph and the bot's request). Logic cost LG18: `wanted`, the nodes the caller reads
// (NodeCosts::wanted); empty: every node. A search may price more than these
using Search =
    std::function<TravelRoute::NodeCosts(Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)>;

struct ListedChoice;    // NodeRoute.h
struct ComparedRoutes;  // NodeRoute.h

// Questing-3 QT34 (QT.23): the key by which the tie took another first stop than the larger figure would
// (NodeRoute::Build): the first of the tie's figures in which the first stop taken is before the one it displaced. The
// world log's `route` row carries it as its ref
enum class TieWord : std::uint8_t
{
    None,    // the larger figure's first stop, or one the tie could not tell from it
    AtHand,  // work at hand
    Yellow,  // more yellow hand-ins
    Walk,    // the shorter walk to the first stop
    // Questing-3 QT36b, QT37: the stop under way (QT.25's key, NodeRoute::Ask::underWay)
    UnderWay,
    Begun,    // questing-4 QU39 (QU.30): a quest with credits
    Draw,     // questing-4 QU48 (QU.36): the bot's draw among equal new starts in its zone (NodeRoute::DrawPick)
    Need,     // questing-4 QU50 (QU.38): the stop stands where a wanted need is served (Ask::services)
    OwnArea,  // planner-7 PX9 (PX.4): a hand-in or a field in the area the bot stands in (Ask::areas)
    COUNT
};

constexpr std::array<char const*, static_cast<std::size_t>(TieWord::COUNT)> TIE_WORDS{
    "none", "at_hand", "yellow", "walk", "under_way", "begun", "draw", "need", "own_area"};

// The parts' times and the loop counts of one route build
struct Meter
{
    using Clock = std::chrono::steady_clock;
    enum Part : std::uint8_t
    {
        SEARCH,  // the steps' searches
        LIST,    // Offers::List: the needs' nodes
        OFFERS,  // Offers::Priced: the offers of the nodes a search priced
        CHOOSE,  // the stop chosen, the log advanced
        PARTS
    };

    std::array<std::uint64_t, PARTS> nanos{};
    std::uint64_t farNanos{0};  // questing-3 QT3c: the far lane's time, also counted in the parts above
    Clock::time_point last{};
    std::uint32_t searches{0};     // asked of the search: one per step of every route built, less those read again
    std::uint32_t remembered{0};   // steps that read a search of the same build again (questing-3 QT28)
    std::uint32_t needs{0};        // open needs that are not wide, as listed
    std::uint32_t listed{0};       // the listing's work: a need added to a node of the route's map, summed
    std::uint32_t priced{0};       // per node a search priced the needs listed there, summed over the searches
    std::uint32_t offers{0};       // node offers computed; one kept from an earlier search is not counted
    std::uint32_t candidates{0};   // nodes handed on as candidates, summed over the searches
    std::uint32_t expanded{0};     // logic cost LG5: nodes the searches settled (GraphSearch), summed over the searches
    std::uint32_t listedRead{0};   // logic cost LG5: listed nodes the offers' loop read, summed over the searches
    std::uint32_t unsearched{0};   // logic cost LG18: listed nodes read that their search left unsettled: a logic error
    std::uint32_t deadlyAsks{0};   // awareness asked about a node's ground: once per node
    std::uint32_t deadlyNodes{0};  // nodes with an offer refused for their ground, each once
    std::uint32_t takes{0};        // QS24c, GoalRoute: the quests given on the bot's map asked as takes
    std::uint32_t fieldStops{0};   // QS24d, NodeRoute::Build: the route's field stops (not hand-ins and takes alone)
    // Questing-3 QT34, NodeRoute::Build: the routes with a first stop, by what the tie decided of it (TieWord)
    std::array<std::uint32_t, static_cast<std::size_t>(TieWord::COUNT)> tied{};
    // Asked by a print (questing-3 QT24): the first step's best choices with their worth's parts; null: none listed
    std::vector<ListedChoice>* choices{nullptr};
    // Asked by a print (questing-3 QT28): the whole routes compared for the first stop; null: none kept
    ComparedRoutes* compared{nullptr};
    // Asked by a print (questing-3 QT2b): every far candidate of the far lane (NodeRoute::Detail::FarRoutes) by value,
    // the far places marked taken; null: none listed
    std::vector<ListedChoice>* farSeen{nullptr};

    void Start() { last = Clock::now(); }

    void Lap(Part part)
    {
        Clock::time_point const now = Clock::now();
        nanos[part] += static_cast<std::uint64_t>(
            std::max<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count(), 0));
        last = now;
    }

    std::uint64_t Micros(Part part) const { return nanos[part] / 1000; }
};

// What the offers are asked for: the route's map, the bot for awareness's ground, and the stay
struct OfferAsk
{
    std::uint32_t mapId{0};
    std::uint8_t level{1};
    std::uint8_t team{0};             // 0 Alliance, 1 Horde
    DeadlyAt const* deadly{nullptr};  // the ground at a node's point and height; null: none is deadly
    float stayMinutes{Route::STAY_MINUTES};
    std::span<std::uint32_t const> dryNodes;    // sorted: nodes that list only hand-ins and takes (VisitAlone)
    std::span<EmptiedNode const> emptiedNodes;  // sorted by node: each offers what has respawned when the bot arrives
    std::span<NodeCrowd const> crowdNodes;      // sorted by node: each shares its field with these bots (CrowdShare)
    // Groups-guilds WS16b (WS.40): sorted by node: a node's fight work is listed only when `side` holds against its
    // entry (Unheld); `side` the bot alone or the group's party
    std::span<DangerNode const> dangerNodes;
    EliteQuest::Party side{};
    std::span<QuestCreature const> closedCreatures;  // AZ13: NodeMemory::creatures; closes field work (HoldsCreature)
    Meter* meter{nullptr};                           // null: nothing is counted and no clock is read
    QuestFields::RoughFigures rough{};               // questing-3 QT33: the bench's test inputs (Pricing::rough)
    // Questing-3 QT2 (QT.32): a need is listed at its nodes on every map, not only on the route's (the far lane)
    bool everyMap{false};
};

// Questing-4 QU23a (QU.37, PLAN 3.7 rule 5): the bot's share of a field's supply by the other bots ordered to its
// node per spawn of the kinds the stop needs there: 1 up to a quarter bot per spawn, 0.6 at a half and 0.5 at one
// (QU40's credits per bot minute), 0.17 at one and a half and 0.12 from two, linear between. The last two are the
// night of 2026-12-12 at levels 6-10: credits per order hour at 1-2 and at 2 or more other bots per spawn over those
// under 0.5. No bots or no spawns: the whole supply
constexpr std::array<std::pair<float, float>, 5> CROWD_SHARE = {
    {{0.25f, 1.0f}, {0.5f, 0.6f}, {1.0f, 0.5f}, {1.5f, 0.17f}, {2.0f, 0.12f}}};

inline float CrowdShare(std::uint32_t bots, std::uint32_t spawns)
{
    if (!bots || !spawns)
        return 1.0f;
    float const perSpawn = static_cast<float>(bots) / static_cast<float>(spawns);
    if (perSpawn <= CROWD_SHARE.front().first)
        return CROWD_SHARE.front().second;
    for (std::size_t i = 1; i < CROWD_SHARE.size(); ++i)
        if (perSpawn < CROWD_SHARE[i].first)
        {
            auto const& [lowAt, low] = CROWD_SHARE[i - 1];
            auto const& [highAt, high] = CROWD_SHARE[i];
            return low + (high - low) * (perSpawn - lowAt) / (highAt - lowAt);
        }
    return CROWD_SHARE.back().second;
}

// A need a node the bot's memory holds dry still lists (questing-3 QT25, QT.11): a hand-in or a take, not field work
inline bool VisitAlone(NeedKind kind) { return kind == NeedKind::HandIn || kind == NeedKind::Take; }

// Groups-guilds WS16b (WS.40): a need that is a fight with the node's creatures: a kill or an item from their corpses
inline bool FightWork(NeedKind kind) { return kind == NeedKind::Kill || kind == NeedKind::Loot; }

// The danger entry of `node` in `danger` (sorted by node); null: none
inline DangerNode const* DangerOf(std::span<DangerNode const> danger, std::uint32_t node)
{
    auto const it = std::lower_bound(danger.begin(), danger.end(), node,
                                     [](DangerNode const& entry, std::uint32_t id) { return entry.node < id; });
    return it != danger.end() && it->node == node ? &*it : nullptr;
}

// Groups-guilds WS20e (WS.83), the danger memory's one predicate: whether `side` does not hold a fight of
// `fight.strength` judged at `fight.level` (EliteQuest::HoldsStrength). The route reads a node's entry by it (Unheld),
// and an entry is written only for a fight it refuses for the bot unhurt and not careful (QuestFieldExec::NoteLeft)
inline bool Refuses(EliteQuest::Party const& side, DangerNode const& fight)
{
    return !EliteQuest::HoldsStrength(side, fight.strength, fight.level);
}

// WS16b (WS.40): whether `side` lacks the strength for the danger entry of `node`; no entry: it does not
inline bool Unheld(std::span<DangerNode const> danger, EliteQuest::Party const& side, std::uint32_t node)
{
    DangerNode const* const entry = DangerOf(danger, node);
    return entry && Refuses(side, *entry);
}

// Awareness-7 AZ13 (AZ.6): the entries of one quest in `closed` (sorted)
inline std::span<QuestCreature const> ClosedOf(std::span<QuestCreature const> closed, std::uint32_t quest)
{
    auto const first = std::lower_bound(closed.begin(), closed.end(), QuestCreature{quest, 0});
    auto const last =
        std::find_if(first, closed.end(), [quest](QuestCreature const& one) { return one.quest != quest; });
    return {first, last};
}

// Whether a spawn of one of the creatures belongs to the node, as a target of whatever quest
inline bool HoldsCreature(NodeTargets const& targets, std::uint32_t node, std::span<QuestCreature const> closed)
{
    if (closed.empty())
        return false;
    std::span<NodeSupply const> const supply = targets.SupplyOf(node);
    return std::any_of(supply.begin(), supply.end(),
                       [closed](NodeSupply const& row)
                       {
                           return row.kind == FieldKind::Creature &&
                                  std::any_of(closed.begin(), closed.end(),
                                              [&row](QuestCreature const& one) { return one.creature == row.entry; });
                       });
}

struct NeedCredits
{
    std::uint32_t need{0};  // into the needs
    float credits{0.0f};    // expected in the stay, at most the need's count left
};

struct KindKills
{
    FieldKind kind{FieldKind::Creature};
    std::uint32_t entry{0};
    float kills{0.0f};  // kills or uses in the stay, at most what stands and respawns in it
};

struct Offer
{
    std::uint32_t node{0};           // playerbots_travelnode.id
    std::vector<NeedCredits> needs;  // the needs with credits, ascending
    std::vector<KindKills> kills;    // the kinds killed or used, by kind then entry
    float worth{0.0f};               // the credits times their worth per credit
    float seconds{0.0f};             // of the stay spent on them
    // The stay that bounds the stop's order: the ask's, or the visits' own when it is hand-ins and takes alone
    float minutes{0.0f};
    // The stop's price (questing-3 QT28): the time until its last credit, which is the work's seconds or the wait for
    // the respawns it counts on; at least Route::STAY_FLOOR_MINUTES, at most `minutes`
    float pricedMinutes{0.0f};
    bool visitOnly{false};  // hand-ins and takes alone
    bool takes{false};      // questing-4 QU39: it takes a quest, which counts nothing itself (Detail::LookAhead)
    // Questing-4 QU39 (QU.32): the credits of the needs its takes open, worked in the same stay (Offers::Opening), into
    // the look ahead's needs (NodeRoute::Detail::Walk::ahead), ascending; their worth is in `worth`
    std::vector<NeedCredits> opened;
    // Questing-4 QU23b: the crowd the share was taken at, for the order's row: the other bots ordered to the node and
    // the spawns of the kinds the stop needs there (Detail::Stay)
    std::uint32_t crowdBots{0};
    std::uint32_t spawns{0};
};

// The nodes of one need
struct NeedNodes
{
    std::vector<std::uint32_t> nodes;  // node ids, ascending, each once
    bool atPlaces{false};              // no node holds a source of it: these hold a key of its places
};

// Where a need is worked: the nodes that hold a spawn of one of its sources; only when there is none, the nodes that
// hold a key of its places (an area trigger, an objective floor). A wide need has none (QS.24)
inline NeedNodes NodesOfNeed(NodeTargets const& targets, Need const& need)
{
    NeedNodes found;
    if (need.wide)
        return found;
    for (NeedSource const& source : need.sources)
    {
        std::vector<std::uint32_t> const nodes = targets.NodesOf(source.kind, source.entry);
        found.nodes.insert(found.nodes.end(), nodes.begin(), nodes.end());
    }
    if (found.nodes.empty())
    {
        auto const add = [&targets, &found](NodeTargetKind kind, std::uint64_t key)
        {
            for (NodeMember const& member : targets.NodesOf(kind, key))
                found.nodes.push_back(member.node);
        };
        for (QuestFields::NeedPlace const& place : need.places)
        {
            if (place.trigger)
                add(NodeTargetKind::AreaTrigger, place.trigger);
            for (std::uint64_t const key : place.floors)
                add(NodeTargetKind::Floor, key);
        }
        found.atPlaces = !found.nodes.empty();
    }
    std::sort(found.nodes.begin(), found.nodes.end());
    found.nodes.erase(std::unique(found.nodes.begin(), found.nodes.end()), found.nodes.end());
    return found;
}

// A graph node and its point
struct NodePoint
{
    std::uint32_t node{0};  // playerbots_travelnode.id
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

// Questing-2 QS24c: the node of a test order at a point (`route field`): of the nodes on the map that hold an open need
// of the log (NodesOfNeed), the one whose point is nearest the given point, within the reach (the dataset's); the lower
// id at a tie. None: the order stays at the point and names no node
inline std::optional<NodePoint> NearestNeedNode(NodeTargets const& targets, TravelGraph const& graph,
                                                std::span<Need const> needs, std::uint32_t mapId, float x, float y,
                                                float reachYards)
{
    std::optional<NodePoint> best;
    float bestSquared = reachYards * reachYards;
    for (Need const& need : needs)
    {
        if (!need.left)
            continue;
        for (std::uint32_t const id : NodesOfNeed(targets, need).nodes)
        {
            std::uint32_t const index = graph.IndexOfId(id);
            if (index == TravelGraph::NO_NODE)
                continue;
            TravelGraphNode const& at = graph.GetNode(index);
            if (at.mapId != mapId)
                continue;
            float const dx = at.x - x;
            float const dy = at.y - y;
            float const squared = dx * dx + dy * dy;
            if (squared > bestSquared || (best && squared == bestSquared && id >= best->node))
                continue;
            bestSquared = squared;
            best = NodePoint{id, at.x, at.y, at.z};
        }
    }
    return best;
}

// Planner PN34 (PN.50): the nodes of the needs a look from (x, y) covers: on the map, within the reach and passed by
// `visible(x, y, z)`, each once, nearest first (the lower id at a tie). `visible` is asked only within the reach
template <typename Visible>
inline std::vector<std::uint32_t> NeedNodesInSight(NodeTargets const& targets, TravelGraph const& graph,
                                                   std::span<Need const> needs, std::uint32_t mapId, float x, float y,
                                                   float reachYards, Visible const& visible)
{
    std::vector<std::uint32_t> ids;
    for (Need const& need : needs)
    {
        if (!need.left)
            continue;
        std::vector<std::uint32_t> const nodes = NodesOfNeed(targets, need).nodes;
        ids.insert(ids.end(), nodes.begin(), nodes.end());
    }
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

    std::vector<std::pair<float, std::uint32_t>> seen;  // squared yards, node id
    for (std::uint32_t const id : ids)
    {
        std::uint32_t const index = graph.IndexOfId(id);
        if (index == TravelGraph::NO_NODE)
            continue;
        TravelGraphNode const& at = graph.GetNode(index);
        float const dx = at.x - x;
        float const dy = at.y - y;
        float const squared = dx * dx + dy * dy;
        if (at.mapId == mapId && squared <= reachYards * reachYards && visible(at.x, at.y, at.z))
            seen.emplace_back(squared, id);
    }
    std::sort(seen.begin(), seen.end());
    std::vector<std::uint32_t> nearest;
    for (auto const& [squared, id] : seen)
        nearest.push_back(id);
    return nearest;
}

// Whether the need is worked at its own seconds, not through its sources' kills and uses: a visit (a hand-in, a take,
// a talk), an explore, and any need found at its places
inline bool WorkedAlone(Need const& need, bool atPlaces) { return atPlaces || !QuestFields::KilledOrUsed(need.kind); }

namespace Detail
{
constexpr std::uint32_t NO_ROW = 0xFFFFFFFFu;

// A need listed at the node
struct Working
{
    std::uint32_t need{0};  // into the needs
    bool alone{false};      // WorkedAlone
};

// A supply row of the node that serves a listed need: a kill or use of it gives the need `chance` credits
struct Hit
{
    std::uint32_t row{0};  // into the node's supply
    std::uint32_t at{0};   // into the listed needs
    float chance{0.0f};
};

// One thing to spend the stay on: a kind's kills or uses, or a need worked alone
struct Item
{
    std::uint32_t first{0};  // its hits
    std::uint32_t count{0};
    float supply{0.0f};  // how many the stay can give
    float seconds{0.0f};
    float taken{0.0f};
    std::uint32_t row{NO_ROW};  // a kind's supply row; NO_ROW: a need worked alone
};

// The share of a kind's spawns that stand when the stay begins: all of them, or at a node seen empty `emptiedFor`
// seconds before those that have come back, evenly over their respawn time (none without one)
inline float StandingShare(NodeSupply const& row, std::optional<float> emptiedFor)
{
    if (!emptiedFor)
        return 1.0f;
    return row.medianRespawn ? std::clamp(*emptiedFor / static_cast<float>(row.medianRespawn), 0.0f, 1.0f) : 0.0f;
}

// The stay at one node: the best worth per second first, as much of it as its supply, the stay's seconds and the
// credits left of the needs it serves allow, then the next, a kind's worth counted over the needs still open. Each
// pass ends a kind, a need or the stay. Ties: the needs worked alone in the needs' order, then the kinds by kind and
// entry. A take goes first (questing-4 QU39: it counts nothing itself, the route judges it by the work it opens, and
// it costs its few seconds). `hits` are ordered by row then need; a need with no count left takes no credit. A kind's
// supply is what stands when the stay begins (StandingShare) and what respawns in the stay, times the bot's share of
// it when `crowdBots` other bots are ordered to the node (CrowdShare, questing-4 QU23a). The share is the bot's rate
// too (QU40's credits per bot minute; QU23b round 3, QU.47): a kill of a shared kind takes its seconds over the share,
// so the stop counts the share of the bot's credits alone whether its supply or its time bounds it. The price is the
// time until the last credit: the work's seconds, or the wait for the respawns a kind's kills count on when that is
// longer (all standing: the first kill's respawn, then one per kill; part standing or shared: the rest of the bot's
// share comes back evenly over the respawn time)
inline Offer Stay(std::uint32_t node, std::span<NodeSupply const> supply, std::span<Need const> needs,
                  std::span<Working const> listed, std::span<Hit const> hits, float stayMinutes,
                  std::optional<float> emptiedFor = std::nullopt, QuestFields::RoughFigures const& rough = {},
                  std::uint32_t crowdBots = 0)
{
    Offer offer;
    offer.node = node;
    offer.minutes = stayMinutes;
    offer.pricedMinutes = stayMinutes;
    float const stay = stayMinutes * QuestFields::SECONDS_PER_MINUTE;
    if (!(stay > 0.0f) || listed.empty())
        return offer;
    std::vector<float> left(listed.size());
    std::vector<Hit> serves;
    std::vector<Item> items;
    serves.reserve(listed.size() + hits.size());
    for (std::uint32_t at = 0; at < listed.size(); ++at)
    {
        Need const& need = needs[listed[at].need];
        left[at] = static_cast<float>(need.left);
        if (!listed[at].alone)
            continue;
        items.push_back({static_cast<std::uint32_t>(serves.size()), 1, left[at], need.seconds, 0.0f, NO_ROW});
        serves.push_back({NO_ROW, at, 1.0f});
    }
    std::uint32_t spawns = 0;  // of the kinds the stop needs at the node
    for (std::size_t i = 0; i < hits.size(); ++i)
        if (!i || hits[i].row != hits[i - 1].row)
            spawns += supply[hits[i].row].spawns;
    float const crowd = CrowdShare(crowdBots, spawns);
    offer.crowdBots = crowdBots;
    offer.spawns = spawns;
    for (std::size_t i = 0; i < hits.size();)
    {
        std::size_t j = i;
        while (j < hits.size() && hits[j].row == hits[i].row)
            ++j;
        NodeSupply const& row = supply[hits[i].row];
        float const respawns = row.medianRespawn ? stay / static_cast<float>(row.medianRespawn) : 0.0f;
        // Groups-guilds WS2a (WS.35): a kill a group's members share (QuestFields::MergeHolders) takes its seconds
        // over them; one member's, or the bot's own, its own seconds. WS18c (WS.62): so does a creature's item they
        // all hold, each rolling its own drop of each kill
        int sharers = 1;
        for (std::size_t k = i; k < j; ++k)
        {
            Need const& served = needs[listed[hits[k].at].need];
            if (QuestFields::KillBound(served.kind))
                sharers = std::max(sharers, std::popcount(served.members));
        }
        // WS19e (WS.71): they work side by side only as far as the kind's spawns here go, one each; a lone spawn
        // makes them wait on one body. One holder, the bot's own route, is not touched
        sharers = std::min(sharers, std::max(static_cast<int>(row.spawns), 1));
        items.push_back({static_cast<std::uint32_t>(serves.size()), static_cast<std::uint32_t>(j - i),
                         row.weight * crowd * (StandingShare(row, emptiedFor) + respawns),
                         QuestFields::SecondsPerTarget(row.kind, rough) / crowd / static_cast<float>(sharers), 0.0f,
                         hits[i].row});
        serves.insert(serves.end(), hits.begin() + static_cast<std::ptrdiff_t>(i),
                      hits.begin() + static_cast<std::ptrdiff_t>(j));
        i = j;
    }

    float time = stay;
    while (time > 0.0f)
    {
        Item* best = nullptr;
        float bestRate = 0.0f;
        for (Item& item : items)
        {
            if (!(item.supply > 0.0f))
                continue;
            float value = 0.0f;
            bool take = false;
            for (std::uint32_t s = item.first; s < item.first + item.count; ++s)
                if (left[serves[s].at] > 0.0f)
                {
                    Need const& need = needs[listed[serves[s].at].need];
                    value += serves[s].chance * need.worthPerCredit;
                    take = take || need.kind == NeedKind::Take;
                }
            if (!(value > 0.0f) && !take)
                continue;
            float const rate =
                item.seconds > 0.0f && !take ? value / item.seconds : std::numeric_limits<float>::infinity();
            if (!best || rate > bestRate)
            {
                best = &item;
                bestRate = rate;
            }
        }
        if (!best)
            break;
        std::span<Hit const> const served(serves.data() + best->first, best->count);
        bool const timed = best->seconds > 0.0f;
        float count = best->supply;
        if (timed)
            count = std::min(count, time / best->seconds);
        for (Hit const& hit : served)
            if (left[hit.at] > 0.0f)
                count = std::min(count, left[hit.at] / hit.chance);
        if (!(count > 0.0f))
            break;
        // Whatever bounds the count is used up exactly, so every pass ends a kind, a need or the stay
        for (Hit const& hit : served)
            if (left[hit.at] > 0.0f)
                left[hit.at] =
                    left[hit.at] / hit.chance <= count ? 0.0f : std::max(left[hit.at] - count * hit.chance, 0.0f);
        best->taken += count;
        bool const ends = timed && time / best->seconds <= count;
        best->supply = best->supply <= count ? 0.0f : best->supply - count;
        time = ends ? 0.0f : time - count * best->seconds;
    }

    offer.seconds = stay - std::max(time, 0.0f);
    bool visitOnly = true;
    for (std::uint32_t at = 0; at < listed.size(); ++at)
    {
        Need const& need = needs[listed[at].need];
        float const credits = static_cast<float>(need.left) - left[at];
        if (!(credits > 0.0f))
            continue;
        offer.needs.push_back({listed[at].need, credits});
        offer.worth += credits * need.worthPerCredit;
        offer.takes = offer.takes || need.kind == NeedKind::Take;
        visitOnly = visitOnly && (need.kind == NeedKind::HandIn || need.kind == NeedKind::Take);
    }
    float work = offer.seconds;
    for (Item const& item : items)
    {
        if (item.row == NO_ROW || !(item.taken > 0.0f))
            continue;
        NodeSupply const& row = supply[item.row];
        offer.kills.push_back({row.kind, row.entry, item.taken});
        float const weight = row.weight * crowd;  // the bot's share of the kind's spawns
        float const share = StandingShare(row, emptiedFor);
        float const standing = weight * share;
        if (!row.medianRespawn || !(weight > 0.0f) || !(item.taken > standing))
            continue;
        float const respawn = static_cast<float>(row.medianRespawn);
        float const more = item.taken - standing;
        // All standing: the kills beyond the standing spawns come in waves of respawns, w waves after the first
        // (Planner-4 PW7): 7 kills at 1 spawn wait six respawns, not one
        float const waves = std::ceil(item.taken / weight) - 1.0f;
        work = std::max(work, share < 1.0f || crowd < 1.0f
                                  ? more * respawn / weight
                                  : waves * respawn + (item.taken - waves * weight) * item.seconds);
    }
    offer.visitOnly = visitOnly && !offer.needs.empty();
    // A stay shorter than the floor bounds its own price
    float const floor = std::min(Route::STAY_FLOOR_MINUTES, stayMinutes);
    if (offer.visitOnly)
        offer.minutes = std::min(stayMinutes, std::max(floor, offer.seconds / QuestFields::SECONDS_PER_MINUTE));
    offer.pricedMinutes =
        offer.visitOnly ? offer.minutes : std::clamp(work / QuestFields::SECONDS_PER_MINUTE, floor, stayMinutes);
    return offer;
}

inline bool SupplyBefore(NodeSupply const& row, std::pair<FieldKind, std::uint32_t> const& key)
{
    return std::make_pair(row.kind, row.entry) < key;
}

// The supply rows that serve the listed needs' sources, by row then need
inline std::vector<Hit> HitsOf(std::span<NodeSupply const> supply, std::span<Need const> needs,
                               std::span<Working const> listed)
{
    std::vector<Hit> hits;
    for (std::uint32_t at = 0; at < listed.size(); ++at)
    {
        if (listed[at].alone || !needs[listed[at].need].left)
            continue;
        for (NeedSource const& source : needs[listed[at].need].sources)
        {
            auto const row =
                std::lower_bound(supply.begin(), supply.end(), std::make_pair(source.kind, source.entry), SupplyBefore);
            if (row != supply.end() && row->kind == source.kind && row->entry == source.entry && source.chance > 0.0f)
                hits.push_back({static_cast<std::uint32_t>(row - supply.begin()), at, source.chance});
        }
    }
    std::sort(hits.begin(), hits.end(),
              [](Hit const& a, Hit const& b) { return std::tie(a.row, a.at) < std::tie(b.row, b.at); });
    return hits;
}
}  // namespace Detail

// One node offered alone over all the needs, with no listing: the check of the listed offers (the selftest) and a
// single node's answer for a dump. It asks every need whether the node serves it, so it is no route's way. `dry`: the
// node lists hand-ins and takes alone, as Offers::List does at a dry node; `emptiedFor`: seen empty so many seconds
// before the stay begins
inline Offer OfferAlone(NodeTargets const& targets, std::span<Need const> needs, std::uint32_t node, float stayMinutes,
                        bool dry = false, std::optional<float> emptiedFor = std::nullopt, std::uint32_t crowdBots = 0)
{
    std::span<NodeSupply const> const supply = targets.SupplyOf(node);
    std::span<NodeMember const> const members = targets.MembersOf(node);
    auto const holdsKey = [&members](NodeTargetKind kind, std::uint64_t key)
    {
        return std::any_of(members.begin(), members.end(),
                           [kind, key](NodeMember const& member) { return member.kind == kind && member.key == key; });
    };
    std::vector<Detail::Working> listed;
    for (std::uint32_t i = 0; i < needs.size(); ++i)
    {
        Need const& need = needs[i];
        if (!need.left || need.wide || (dry && !VisitAlone(need.kind)))
            continue;
        bool const sourced = std::any_of(need.sources.begin(), need.sources.end(), [&targets](NeedSource const& source)
                                         { return !targets.NodesOf(source.kind, source.entry).empty(); });
        bool here = false;
        if (sourced)
        {
            for (NodeSupply const& row : supply)
                for (NeedSource const& source : need.sources)
                    here = here || (row.kind == source.kind && row.entry == source.entry);
        }
        else
        {
            for (QuestFields::NeedPlace const& place : need.places)
            {
                here = here || (place.trigger && holdsKey(NodeTargetKind::AreaTrigger, place.trigger));
                for (std::uint64_t const key : place.floors)
                    here = here || holdsKey(NodeTargetKind::Floor, key);
            }
        }
        if (here)
            listed.push_back({i, WorkedAlone(need, !sourced)});
    }
    std::vector<Detail::Hit> hits;
    for (std::uint32_t row = 0; row < supply.size(); ++row)
        for (std::uint32_t at = 0; at < listed.size(); ++at)
        {
            if (listed[at].alone)
                continue;
            for (NeedSource const& source : needs[listed[at].need].sources)
                if (supply[row].kind == source.kind && supply[row].entry == source.entry && source.chance > 0.0f)
                    hits.push_back({row, at, source.chance});
        }
    return Detail::Stay(node, supply, needs, listed, hits, stayMinutes, emptiedFor, {}, crowdBots);
}

// A listed node one search priced, with its offer
struct Candidate
{
    std::uint32_t node{0};   // playerbots_travelnode.id
    std::uint32_t index{0};  // the graph's node index
    float x{0.0f};           // the node's point, with its height
    float y{0.0f};
    float z{0.0f};
    float seconds{0.0f};          // the search's
    Offer const* offer{nullptr};  // kept by the Offers (good until its next List or Changed), or by `joined`
    std::uint32_t mapId{0};       // the node's
    // Questing-4 QU39 (QU.30): with quests taken, the count of the next stop they open and that stop's minutes from
    // here, walk and priced stay (NodeRoute::Detail::LookAhead); 0: none
    float opened{0.0f};
    float openedMinutes{0.0f};
    // Questing-4 QU39 (QU.32): the stay with the work its takes open at the node (Offers::Opening), which `offer` then
    // points to; null: none
    std::shared_ptr<Offer const> joined{};
};

// The offers of one route, listed need-first. The needs are the route's log: List takes each need once, in the log's
// order, as it appears; the log may grow and its counts left may fall (Changed), a need is never removed or reordered.
// A copy is the same route begun again (NodeRoute::Build's routes from several first stops): it keeps its own
// listing and offers and shares awareness's answers with its original, so a build asks about a node's ground once
class Offers
{
public:
    Offers(NodeTargets const& targets, TravelGraph const& graph, OfferAsk const& ask)
        : _targets(&targets),
          _graph(&graph),
          _ask(ask),
          _ground(std::make_shared<std::vector<std::int8_t>>(graph.NodeCount(), GROUND_NOT_ASKED))
    {
    }

    // Lists the needs not listed yet: each open need that is not wide adds itself to its nodes on the route's map (on
    // every map for the far lane: OfferAsk::everyMap), but field work (not VisitAlone) not to a node the bot's memory
    // holds dry, nor to one whose danger entry the side does not hold (WS16b, Unheld; WS20e, WS.83: any field work),
    // nor to one that holds a creature the need's quest is closed beside (AZ13, HoldsCreature)
    void List(std::span<Need const> needs)
    {
        for (std::uint32_t i = static_cast<std::uint32_t>(_needs.size()); i < needs.size(); ++i)
        {
            Need const& need = needs[i];
            Listed listed;
            if (need.left && !need.wide)
            {
                NeedNodes const found = NodesOfNeed(*_targets, need);
                listed.atPlaces = found.atPlaces;
                listed.held = !found.nodes.empty();
                std::span<QuestCreature const> const closed = ClosedOf(_ask.closedCreatures, need.quest);
                if (_ask.meter)
                    ++_ask.meter->needs;
                for (std::uint32_t const id : found.nodes)
                {
                    std::uint32_t const index = _graph->IndexOfId(id);
                    if (index == TravelGraph::NO_NODE ||
                        (!_ask.everyMap && _graph->GetNode(index).mapId != _ask.mapId) ||
                        (!VisitAlone(need.kind) &&
                         (std::binary_search(_ask.dryNodes.begin(), _ask.dryNodes.end(), id) ||
                          Unheld(_ask.dangerNodes, _ask.side, id) || HoldsCreature(*_targets, id, closed))))
                        continue;
                    std::uint32_t const slot = SlotOf(id, index);
                    _nodes[slot].needs.push_back({i, WorkedAlone(need, found.atPlaces)});
                    _nodes[slot].fresh = false;
                    listed.slots.push_back(slot);
                    if (_ask.meter)
                        ++_ask.meter->listed;
                }
            }
            _needs.push_back(std::move(listed));
        }
        if (_ask.meter)
            _ask.meter->Lap(Meter::LIST);
    }

    // Questing-4 QU39: this listing asks awareness's answers of the other's (the look ahead's needs beside the log's)
    void ShareGround(Offers const& other) { _ground = other._ground; }

    // Logic cost LG18: the graph nodes listed now, the ones Priced reads, added to `into` (NodeCosts::wanted)
    void ListedNodes(std::vector<std::uint32_t>& into) const
    {
        for (Node const& node : _nodes)
            into.push_back(node.index);
    }

    // Questing-4 QU39 (QU.32): the stay at a listed node that takes the quests `quests`, with the work the takes open
    // there: the needs listed at the node and those `opening` (the look ahead's listing, its needs `openingNeeds`)
    // lists there of these quests, in one stay (Detail::Stay: the takes first). The opened needs' credits are
    // Offer::opened, the others Offer::needs as this listing's. None when no such need is listed at the node or the
    // stay gives none of them a credit. `arrivalSeconds`: the route's time when the bot arrives, for a node seen empty
    std::optional<Offer> Opening(std::uint32_t node, std::span<Need const> needs, Offers const& opening,
                                 std::span<Need const> openingNeeds, std::span<std::uint32_t const> quests,
                                 float arrivalSeconds) const
    {
        auto const mine = _slotOf.find(node);
        auto const theirs = opening._slotOf.find(node);
        if (mine == _slotOf.end() || theirs == opening._slotOf.end())
            return std::nullopt;
        std::vector<Detail::Working> opened;  // into openingNeeds
        for (Detail::Working const& one : opening._nodes[theirs->second].needs)
        {
            Need const& need = openingNeeds[one.need];
            if (need.left && std::find(quests.begin(), quests.end(), need.quest) != quests.end())
                opened.push_back(one);
        }
        if (opened.empty())
            return std::nullopt;
        Node const& at = _nodes[mine->second];
        std::vector<Need> joined;
        std::vector<Detail::Working> listed;
        joined.reserve(at.needs.size() + opened.size());
        listed.reserve(at.needs.size() + opened.size());
        for (Detail::Working const& one : at.needs)
        {
            listed.push_back({static_cast<std::uint32_t>(joined.size()), one.alone});
            joined.push_back(needs[one.need]);
        }
        for (Detail::Working const& one : opened)
        {
            listed.push_back({static_cast<std::uint32_t>(joined.size()), one.alone});
            joined.push_back(openingNeeds[one.need]);
        }
        std::span<NodeSupply const> const supply = _targets->SupplyOf(node);
        std::optional<float> emptiedFor;
        if (at.seenEmpty)
            emptiedFor = *at.seenEmpty + arrivalSeconds;
        Offer offer = Detail::Stay(node, supply, joined, listed, Detail::HitsOf(supply, joined, listed),
                                   _ask.stayMinutes, emptiedFor, _ask.rough, at.crowd);
        if (_ask.meter)
            ++_ask.meter->offers;
        std::vector<NeedCredits> const credits = std::move(offer.needs);
        offer.needs.clear();
        for (NeedCredits const& one : credits)
            if (one.need < at.needs.size())
                offer.needs.push_back({at.needs[one.need].need, one.credits});
            else
                offer.opened.push_back({opened[one.need - at.needs.size()].need, one.credits});
        if (offer.opened.empty())
            return std::nullopt;
        return offer;
    }

    // A listed need's count left fell or its pull changed: the offers of its nodes are computed anew when a search
    // next prices them
    void Changed(std::uint32_t need)
    {
        if (need < _needs.size())
            for (std::uint32_t const slot : _needs[need].slots)
                _nodes[slot].fresh = false;
    }

    // The candidates of one search, by node id: the listed nodes it priced whose stay is worth something and whose
    // ground awareness does not call deadly for the bot (asked once per node, at the node's point and height).
    // `elapsedSeconds`: the route's time before the search's place. A node seen empty is offered as the bot will find
    // it on arrival, so its offer is the search's own and is never kept
    std::vector<Candidate> Priced(std::span<Need const> needs, TravelRoute::NodeCosts const& costs,
                                  float elapsedSeconds = 0.0f)
    {
        std::vector<Candidate> candidates;
        if (_ask.meter)
            _ask.meter->listedRead += static_cast<std::uint32_t>(_nodes.size());
        for (Node& node : _nodes)
        {
            if (node.index >= costs.seconds.size() || !(costs.seconds[node.index] < TravelRoute::UNREACHED))
                continue;
            if (!TravelRoute::Searched(costs.seconds[node.index]))
            {
                // Logic cost LG18: a node the search was not asked for (NodeCosts::wanted) has no price
                if (_ask.meter)
                    ++_ask.meter->unsearched;
                continue;
            }
            if (_ask.meter)
                _ask.meter->priced += static_cast<std::uint32_t>(node.needs.size());
            if (!node.fresh)
            {
                std::span<NodeSupply const> const supply = _targets->SupplyOf(node.id);
                std::optional<float> emptiedFor;
                if (node.seenEmpty)
                    emptiedFor = *node.seenEmpty + elapsedSeconds + costs.seconds[node.index];
                node.offer = Detail::Stay(node.id, supply, needs, node.needs, Detail::HitsOf(supply, needs, node.needs),
                                          _ask.stayMinutes, emptiedFor, _ask.rough, node.crowd);
                node.fresh = !node.seenEmpty;
                if (_ask.meter)
                    ++_ask.meter->offers;
            }
            if (!(node.offer.worth > 0.0f || node.offer.takes) || DeadlyNode(node))
                continue;
            TravelGraphNode const& at = _graph->GetNode(node.index);
            candidates.push_back(
                {node.id, node.index, at.x, at.y, at.z, costs.seconds[node.index], &node.offer, at.mapId});
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](Candidate const& a, Candidate const& b) { return a.node < b.node; });
        if (_ask.meter)
        {
            _ask.meter->candidates += static_cast<std::uint32_t>(candidates.size());
            _ask.meter->Lap(Meter::OFFERS);
        }
        return candidates;
    }

    // The gap `unreached`: the open needs that are not wide and that no node holds, on any map; into the needs,
    // ascending, one per quest and objective
    std::vector<std::uint32_t> Unreached(std::span<Need const> needs) const
    {
        std::vector<std::uint32_t> gaps;
        for (std::uint32_t i = 0; i < needs.size() && i < _needs.size(); ++i)
            if (needs[i].left && !needs[i].wide && !_needs[i].held)
                gaps.push_back(i);
        auto const key = [&needs](std::uint32_t i) { return std::make_pair(needs[i].quest, needs[i].objective); };
        std::stable_sort(gaps.begin(), gaps.end(),
                         [&key](std::uint32_t a, std::uint32_t b) { return key(a) < key(b); });
        gaps.erase(std::unique(gaps.begin(), gaps.end(),
                               [&key](std::uint32_t a, std::uint32_t b) { return key(a) == key(b); }),
                   gaps.end());
        std::sort(gaps.begin(), gaps.end());
        return gaps;
    }

    // The needs listed at a node (of the route's map; of any map with OfferAsk::everyMap), ascending
    std::vector<std::uint32_t> NeedsAt(std::uint32_t node) const
    {
        std::vector<std::uint32_t> needs;
        auto const slot = _slotOf.find(node);
        if (slot != _slotOf.end())
            for (Detail::Working const& listed : _nodes[slot->second].needs)
                needs.push_back(listed.need);
        return needs;
    }

    std::size_t ListedNeeds() const { return _needs.size(); }
    std::size_t ListedNodes() const { return _nodes.size(); }

private:
    struct Node
    {
        std::uint32_t id{0};
        std::uint32_t index{0};
        std::vector<Detail::Working> needs;  // ascending
        Offer offer;
        bool fresh{false};               // the offer is that of the needs as they are
        std::optional<float> seenEmpty;  // the ask's seconds for a node seen empty
        std::uint32_t crowd{0};          // the other bots ordered to the node (OfferAsk::crowdNodes)
    };

    static constexpr std::int8_t GROUND_NOT_ASKED = -1;

    struct Listed
    {
        std::vector<std::uint32_t> slots;  // its listed nodes, into _nodes
        bool atPlaces{false};
        bool held{false};  // a node holds it, on any map
    };

    std::uint32_t SlotOf(std::uint32_t id, std::uint32_t index)
    {
        auto const [slot, added] = _slotOf.try_emplace(id, static_cast<std::uint32_t>(_nodes.size()));
        if (added)
        {
            Node node;
            node.id = id;
            node.index = index;
            auto const emptied =
                std::lower_bound(_ask.emptiedNodes.begin(), _ask.emptiedNodes.end(), id,
                                 [](EmptiedNode const& known, std::uint32_t asked) { return known.node < asked; });
            if (emptied != _ask.emptiedNodes.end() && emptied->node == id)
                node.seenEmpty = emptied->seconds;
            auto const crowd =
                std::lower_bound(_ask.crowdNodes.begin(), _ask.crowdNodes.end(), id,
                                 [](NodeCrowd const& known, std::uint32_t asked) { return known.node < asked; });
            if (crowd != _ask.crowdNodes.end() && crowd->node == id)
                node.crowd = crowd->bots;
            _nodes.push_back(std::move(node));
        }
        return slot->second;
    }

    bool DeadlyNode(Node const& node)
    {
        std::int8_t& deadly = (*_ground)[node.index];
        if (deadly == GROUND_NOT_ASKED)
        {
            TravelGraphNode const& at = _graph->GetNode(node.index);
            deadly = Deadly(_ask.deadly, {at.mapId, at.x, at.y, at.z}, _ask.level, _ask.team) ? 1 : 0;
            if (_ask.meter)
            {
                ++_ask.meter->deadlyAsks;
                _ask.meter->deadlyNodes += deadly ? 1 : 0;
            }
        }
        return deadly > 0;
    }

    NodeTargets const* _targets;
    TravelGraph const* _graph;
    OfferAsk _ask;
    std::shared_ptr<std::vector<std::int8_t>> _ground;         // awareness's answer by graph node index, see the class
    std::vector<Node> _nodes;                                  // the nodes with a listed need, as first listed
    std::unordered_map<std::uint32_t, std::uint32_t> _slotOf;  // node id to its place in _nodes
    std::vector<Listed> _needs;                                // by need
};
}  // namespace NodeRoute
}  // namespace Planner

#endif
