/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PLANNERROUTECOST_H
#define _PLAYERBOT_PLANNERROUTECOST_H

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "QuestPlanTypes.h"
#include "RouteRules.h"

// The planner's price of a way (planning WN1a, PLAN 3.20): the seconds of the route a trip would take there, from one
// TravelRoute::Search per place asked, over the bot's route snapshot (Snapshot::route, filled on its map thread), the
// stuck edges and the route tuning taken when the job was made. Pure: a planner worker runs it, no Player, no game
// state. An answer is kept for the job, so a place asked twice is searched once; past the cap a place is left out
// (TRAVEL_CAPPED, which the plan counts apart from no route), never priced by yards. A failed search that does not
// say there is no way (Definite) answers TRAVEL_UNSURE. tests/goal-model-selftest.cpp and
// planner-pool-selftest.cpp run it on fixture graphs.
namespace Planner
{
// Searches one goals job may run. A job asks a few places at most (the class quests' givers, the way back from the
// bind; the next-zone hubs, deliveries and the circuit's moves asked too until questing-3 QT6b); a search over the
// shipped graph takes some 0.1-0.4 ms, so 24 keep a job within a few ms. WN1c sets it from the measured cost
constexpr std::uint32_t ROUTE_SEARCHES_PER_JOB = 24;
constexpr float NO_ROUTE_SECONDS = TRAVEL_NO_ROUTE;

inline TravelRoute::Point RoutePoint(Place const& place) { return {place.map, place.x, place.y, place.z}; }

inline bool SamePlace(Place const& a, Place const& b)
{
    return a.map == b.map && a.x == b.x && a.y == b.y && a.z == b.z;
}

// What a job's cost takes at its start, on the bot's map thread
struct RouteCostInputs
{
    std::shared_ptr<TravelRoute::StuckEdges const> stuck;
    TravelRoute::Params params;
};

struct RouteCostCounts
{
    std::uint32_t asked{0};     // hook calls
    std::uint32_t searches{0};  // route searches run
    std::uint32_t noRoute{0};   // searches that found no route
    std::uint32_t capped{0};    // places left out past the cap
    std::uint64_t micros{0};    // the searches' time
};

// One job's cost: its memo, cap and counts. The hook's copies share it; the last one gone reports the counts (onEnd)
class RouteCost
{
public:
    using OnEnd = std::function<void(RouteCostCounts const&)>;

    RouteCost(TravelGraph const& graph, TravelRoute::Snapshot const& bot, RouteCostInputs inputs,
              std::uint32_t cap = ROUTE_SEARCHES_PER_JOB, OnEnd onEnd = {})
        : _graph(graph), _bot(bot), _inputs(std::move(inputs)), _cap(cap), _onEnd(std::move(onEnd))
    {
        if (!_inputs.stuck)
            _inputs.stuck = std::make_shared<TravelRoute::StuckEdges const>();
    }
    RouteCost(RouteCost const&) = delete;
    RouteCost& operator=(RouteCost const&) = delete;
    ~RouteCost()
    {
        if (_onEnd)
            _onEnd(_counts);
    }

    // RouteContext::travel over this cost; empty while the graph is not ready (the callers' straight yards)
    static TravelCost Hook(std::shared_ptr<RouteCost> const& cost)
    {
        if (!cost || !cost->_graph.IsReady())
            return {};
        return [cost](Place const& from, Place const& to) { return cost->Seconds(from, to); };
    }

    float Seconds(Place const& from, Place const& to)
    {
        ++_counts.asked;
        if (std::optional<float> const known = Answer(from, to))
            return *known;
        float seconds = NO_ROUTE_SECONDS;
        if (_counts.searches >= _cap)
        {
            ++_counts.capped;
            seconds = TRAVEL_CAPPED;
        }
        else
        {
            ++_counts.searches;
            auto const started = std::chrono::steady_clock::now();
            TravelRoute::Request request(_bot, RoutePoint(to));
            request.snapshot.position = RoutePoint(from);
            TravelRoute::Result const route = TravelRoute::Search(_graph, request, *_inputs.stuck, _inputs.params);
            _counts.micros += static_cast<std::uint64_t>(std::max<long long>(
                std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started)
                    .count(),
                0));
            if (route.ok && std::isfinite(route.totalSeconds) && route.totalSeconds >= 0.0f)
                seconds = route.totalSeconds;
            else
            {
                ++_counts.noRoute;
                if (!Definite(route, request))
                    seconds = TRAVEL_UNSURE;
            }
        }
        _answers.push_back({from, to, seconds});
        return seconds;
    }

    // The job's answer for a way asked already: the route's seconds, negative for no route or past the cap
    std::optional<float> Answer(Place const& from, Place const& to) const
    {
        for (Asked const& asked : _answers)
            if (SamePlace(asked.to, to) && SamePlace(asked.from, from))
                return asked.seconds;
        return std::nullopt;
    }

    RouteCostCounts const& Counts() const { return _counts; }

private:
    // Whether a failed search says that there is no way: not from an instance or a place without a node, not before the
    // graph is ready, and not when only the edges flagged as stuck, which expire, close it
    bool Definite(TravelRoute::Result const& route, TravelRoute::Request const& request) const
    {
        if (!TravelRoute::OpenWorld(request.snapshot.position.mapId) ||
            route.failure == TravelRoute::Failure::GraphNotReady || route.failure == TravelRoute::Failure::NoStartNode)
            return false;
        return _inputs.stuck->flags.empty() ||
               !TravelRoute::Search(_graph, request, TravelRoute::StuckEdges{}, _inputs.params).ok;
    }

    struct Asked
    {
        Place from;
        Place to;
        float seconds{NO_ROUTE_SECONDS};
    };

    TravelGraph const& _graph;
    TravelRoute::Snapshot const _bot;
    RouteCostInputs _inputs;
    std::uint32_t const _cap;
    OnEnd _onEnd;
    RouteCostCounts _counts;
    std::vector<Asked> _answers;  // a few dozen at most: a scan beats a hash
};

// Questing-2 QS24c: the node route's search (NodeRoute::Search, NodeOffers.h) for a planner job: from a place, the
// bot's seconds to every node within a bound (TravelRoute::CostsFrom) over its route snapshot, the stuck edges and the
// tuning taken when the job was made, the place as the snapshot's position as RouteCost asks a way; the request's goal
// is not read. Outside ROUTE_SEARCHES_PER_JOB: the route bounds its own searches, one per step. The walks are priced at
// the snapshot's run speed, at least 1 yd/s as GraphSearch takes it (NodeSearchSpeed). Empty while the graph is not
// ready; the graph outlives the search (the published one, as RouteCost's)
// Logic cost LG18: `wanted`, the nodes the caller reads (TravelRoute::NodeCosts::wanted); empty: every node
using NodeCostSearch =
    std::function<TravelRoute::NodeCosts(Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)>;

inline float NodeSearchSpeed(TravelRoute::Snapshot const& bot) { return std::max(bot.runSpeed, 1.0f); }

inline NodeCostSearch NodeSearch(TravelGraph const& graph, TravelRoute::Snapshot const& bot, RouteCostInputs inputs)
{
    if (!graph.IsReady())
        return {};
    std::shared_ptr<TravelRoute::StuckEdges const> stuck =
        inputs.stuck ? std::move(inputs.stuck) : std::make_shared<TravelRoute::StuckEdges const>();
    return [&graph, bot, stuck = std::move(stuck), params = std::move(inputs.params)](
               Place const& from, float boundSeconds, std::span<std::uint32_t const> wanted)
    {
        TravelRoute::Request request(bot, RoutePoint(from));
        request.snapshot.position = RoutePoint(from);
        return TravelRoute::CostsFrom(graph, request, *stuck, params, boundSeconds, wanted);
    };
}

// The server's totals over every job (`playerbots planner status`); any thread adds
struct RouteCostTotals
{
    std::atomic<std::uint64_t> jobs{0};
    std::atomic<std::uint64_t> asked{0};
    std::atomic<std::uint64_t> searches{0};
    std::atomic<std::uint64_t> noRoute{0};
    std::atomic<std::uint64_t> capped{0};

    void Add(RouteCostCounts const& counts)
    {
        jobs.fetch_add(1, std::memory_order_relaxed);
        asked.fetch_add(counts.asked, std::memory_order_relaxed);
        searches.fetch_add(counts.searches, std::memory_order_relaxed);
        noRoute.fetch_add(counts.noRoute, std::memory_order_relaxed);
        capped.fetch_add(counts.capped, std::memory_order_relaxed);
    }
};

// Server side (PlannerService.cpp). Map thread: the stuck book's current edges and the route tuning for a goals job.
// Worker: the job's travel hook over the published graph from the bot's route snapshot; its end records the counts
// (RouteCostTotals, the PerfMonitor row "planner route cost"); empty while the graph is not ready. A cap of its own
// gives a search an allowance apart from the class quests' (NQ7: the far trainer, NeedBridge::TRAINER_SEARCHES)
RouteCostInputs RouteCostInputsNow();
TravelCost JobTravel(RouteCostInputs const& inputs, TravelRoute::Snapshot const& bot,
                     std::uint32_t cap = ROUTE_SEARCHES_PER_JOB);
}  // namespace Planner

#endif
