/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ROUTESERVICE_H
#define _PLAYERBOT_ROUTESERVICE_H

// Route searches off the map threads. A map thread Submit()s a request (the bot's Snapshot, filled on that thread) and
// polls TryTake() on later ticks; it never waits. The workers run TravelRoute::Search on the immutable graph and the
// stuck edges as last published, so they read no game state. Every request is searched: a bot never asks the same
// question twice (a replan starts elsewhere, the stuck edges change), and a search takes well under a millisecond.
// Player-free like RouteRules.h, so tests/route-rules-selftest.cpp runs its checks (tests/RouteSelftest.h);
// the server's instance, FillSnapshot and the PerfMonitor rows live in RouteService.cpp. The route search keeps its
// own workers; the planner's pool (PlannerPool.h) is separate.

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "RouteRules.h"

class Player;

namespace TravelRoute
{
constexpr std::size_t SERVICE_QUEUE_MAX = 4096;  // bots waiting for a search; the oldest is dropped beyond
constexpr std::size_t TIMING_SAMPLES = 1024;     // recent searches behind the p50/p95 of `playerbots route status`
constexpr std::uint32_t SERVICE_THREADS_MAX = 8;
constexpr std::uint32_t SERVICE_SWEEP_MS = 1000;

struct Answer
{
    std::uint32_t requestId{0};  // the Snapshot's: an answer to an older request can arrive after a newer Submit
    Result result;
};

struct ServiceStats
{
    std::uint32_t threads{0};
    std::uint64_t requests{0};  // accepted by Submit
    std::uint64_t replaced{0};  // a waiting request superseded by the same bot's newer one
    std::uint64_t dropped{0};   // the oldest waiting request, when the queue was full
    std::uint64_t searches{0};
    std::uint64_t expanded{0};    // graph vertices over all searches
    std::uint64_t expired{0};     // answers nobody took within ANSWER_KEEP_MS
    std::uint64_t superseded{0};  // answers not kept: the bot had asked again since its request was taken
    std::uint32_t waiting{0};
    std::uint32_t searchP50Us{0};
    std::uint32_t searchP95Us{0};
    std::uint32_t waitP50Us{0};
    std::uint32_t waitP95Us{0};
};

class RouteService
{
public:
    using Clock = std::chrono::steady_clock;
    // Runs on a worker after each search: the search's and the queue wait's microseconds, the route's flight searches
    // and their microseconds (Result::flightSearches). The server feeds its PerfMonitor rows with it
    using Sink = std::function<void(std::uint64_t searchUs, std::uint64_t waitUs, std::uint32_t flightSearches,
                                    float flightMicros)>;

    RouteService(TravelGraph const& graph, StuckBook const& stuck) : _graph(graph), _stuck(stuck) {}
    ~RouteService() { Stop(); }
    RouteService(RouteService const&) = delete;
    RouteService& operator=(RouteService const&) = delete;

    // The server's (RouteService.cpp): TravelGraph::Instance() and StuckBook::Instance()
    static RouteService& Instance();

    // Once; later calls do nothing. threads is clamped to 1..SERVICE_THREADS_MAX
    void Start(std::uint32_t threads, Sink sink = {})
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_workers.empty() || _stopping)
            return;
        _sink = std::move(sink);
        std::uint32_t const count = std::clamp<std::uint32_t>(threads, 1, SERVICE_THREADS_MAX);
        for (std::uint32_t i = 0; i < count; ++i)
            _workers.emplace_back([this] { Work(); });
    }

    // Wakes and joins the workers; waiting requests are dropped. A stopped service accepts nothing
    void Stop()
    {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _stopping = true;
        }
        _wake.notify_all();
        for (std::thread& worker : _workers)
            if (worker.joinable())
                worker.join();
        std::lock_guard<std::mutex> lock(_mutex);
        _workers.clear();
        _order.clear();
        _waiting.clear();
    }

    // Any thread; never waits for a search. False = no route now: the graph is not ready or the service not running.
    // A bot has at most one waiting request: a newer one replaces it in place
    bool Submit(std::uint64_t bot, Request const& request, Params const& params)
    {
        if (!_graph.IsReady())
            return false;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_workers.empty() || _stopping)
                return false;
            ++_stats.requests;
            auto const waiting = _waiting.find(bot);
            if (waiting != _waiting.end())
            {
                waiting->second = {request, params, Clock::now(), ++_sequence};
                ++_stats.replaced;
                return true;
            }
            if (_waiting.size() >= SERVICE_QUEUE_MAX)
            {
                _waiting.erase(_order.front());
                _order.pop_front();
                ++_stats.dropped;
            }
            _waiting.emplace(bot, Job{request, params, Clock::now(), ++_sequence});
            _order.push_back(bot);
        }
        _wake.notify_one();
        return true;
    }

    // Any thread: the bot's answer once it is done, while younger than ANSWER_KEEP_MS
    std::optional<Answer> TryTake(std::uint64_t bot)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        auto const done = _done.find(bot);
        if (done == _done.end())
            return std::nullopt;
        bool const fresh = Clock::now() - done->second.at <= std::chrono::milliseconds(ANSWER_KEEP_MS);
        std::optional<Answer> answer;
        if (fresh)
            answer = std::move(done->second.answer);
        else
            ++_stats.expired;
        _done.erase(done);
        return answer;
    }

    ServiceStats Stats() const
    {
        std::vector<std::uint32_t> searches;
        std::vector<std::uint32_t> waits;
        ServiceStats stats;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            stats = _stats;
            stats.threads = static_cast<std::uint32_t>(_workers.size());
            stats.waiting = static_cast<std::uint32_t>(_waiting.size());
            searches = _searchUs;
            waits = _waitUs;
        }
        auto const percentile = [](std::vector<std::uint32_t>& samples, std::size_t percent) -> std::uint32_t
        {
            if (samples.empty())
                return 0;
            auto const at = samples.begin() + static_cast<std::ptrdiff_t>((samples.size() - 1) * percent / 100);
            std::nth_element(samples.begin(), at, samples.end());
            return *at;
        };
        stats.searchP50Us = percentile(searches, 50);
        stats.searchP95Us = percentile(searches, 95);
        stats.waitP50Us = percentile(waits, 50);
        stats.waitP95Us = percentile(waits, 95);
        return stats;
    }

private:
    struct Job
    {
        Request request;
        Params params;
        Clock::time_point submitted;
        std::uint64_t sequence{0};  // Submit's order over all bots: the bot's later request has a higher one
    };

    struct Done
    {
        Answer answer;
        Clock::time_point at;
        std::uint64_t sequence{0};
    };

    static std::uint32_t Micros(Clock::duration duration)
    {
        auto const count = std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
        return static_cast<std::uint32_t>(std::clamp<long long>(count, 0, 0xFFFFFFFFLL));
    }

    static void Sample(std::vector<std::uint32_t>& samples, std::size_t& next, std::uint32_t value)
    {
        if (samples.size() < TIMING_SAMPLES)
            samples.push_back(value);
        else
            samples[next] = value;
        next = (next + 1) % TIMING_SAMPLES;
    }

    // Under _mutex: answers older than ANSWER_KEEP_MS go
    void Sweep(Clock::time_point now)
    {
        if (now - _swept < std::chrono::milliseconds(SERVICE_SWEEP_MS))
            return;
        _swept = now;
        for (auto it = _done.begin(); it != _done.end();)
        {
            if (now - it->second.at > std::chrono::milliseconds(ANSWER_KEEP_MS))
            {
                ++_stats.expired;
                it = _done.erase(it);
            }
            else
                ++it;
        }
    }

    void Work()
    {
        std::unique_lock<std::mutex> lock(_mutex);
        while (true)
        {
            _wake.wait(lock, [this] { return _stopping || !_order.empty(); });
            if (_stopping)
                return;
            std::uint64_t const bot = _order.front();
            _order.pop_front();
            auto const waiting = _waiting.find(bot);
            Job job = std::move(waiting->second);
            _waiting.erase(waiting);
            lock.unlock();

            Clock::time_point const picked = Clock::now();
            std::shared_ptr<StuckEdges const> const stuck = _stuck.Current();  // one copy: fixed for this search
            Answer answer;
            answer.requestId = job.request.snapshot.requestId;
            if (!job.params.flightMaps)
                RefuseFlying(job.request);  // no flight maps yet: no fly edges and no air links (Search)
            answer.result = SearchWithoutRoundabout(_graph, job.request, *stuck, job.params);
            std::uint32_t const searchUs = Micros(Clock::now() - picked);
            std::uint32_t const waitUs = Micros(picked - job.submitted);
            std::uint32_t const flightSearches = answer.result.flightSearches;
            float const flightMicros = answer.result.flightMicros;

            lock.lock();
            Clock::time_point const now = Clock::now();
            ++_stats.searches;
            _stats.expanded += answer.result.expandedNodes;
            Sample(_searchUs, _nextSearch, searchUs);
            Sample(_waitUs, _nextWait, waitUs);
            // With several workers the bot's later request can finish first, or still wait: only the latest answer
            // is kept, else the bot would drop the older one and never see the newer
            auto const done = _done.find(bot);
            if (_waiting.contains(bot) || (done != _done.end() && done->second.sequence > job.sequence))
                ++_stats.superseded;
            else
                _done[bot] = {std::move(answer), now, job.sequence};
            Sweep(now);
            lock.unlock();

            if (_sink)
                _sink(searchUs, waitUs, flightSearches, flightMicros);
            lock.lock();
        }
    }

    TravelGraph const& _graph;
    StuckBook const& _stuck;
    Sink _sink;  // set before the workers start, read-only afterwards

    mutable std::mutex _mutex;
    std::condition_variable _wake;
    bool _stopping{false};
    std::vector<std::thread> _workers;
    std::deque<std::uint64_t> _order;  // bots with a waiting request, oldest first
    std::unordered_map<std::uint64_t, Job> _waiting;
    std::uint64_t _sequence{0};
    std::unordered_map<std::uint64_t, Done> _done;
    ServiceStats _stats;
    std::vector<std::uint32_t> _searchUs;
    std::vector<std::uint32_t> _waitUs;
    std::size_t _nextSearch{0};
    std::size_t _nextWait{0};
    Clock::time_point _swept{};
};

// Server side (RouteService.cpp), map thread: the bot as the search sees it, and the tuning values from the config
// (WorldTravel.StuckPenalty; worldserver TaxiFlightSpeed)
Snapshot FillSnapshot(Player const* bot, std::uint32_t requestId);
// The class teleports of a class (CLASS_TELEPORTS) as the core holds them: where each lands (its teleport effect's
// spell_target_position, or that of the spell its gate casts) and its cast as listed (no haste); cooldown 0. A spell
// the core lacks is left out
std::vector<Teleport> ClassTeleports(std::uint8_t classId);
// Whether the spell's reagents (a mage's Rune of Teleportation) are in the bot's bags
bool HasReagents(Player const* bot, std::uint32_t spell);
// The game object a class teleport opens for the bot to click (Death Gate's gate, KD4a); 0 = the spell carries the bot
std::uint32_t TeleportGate(std::uint32_t spell);
Params ConfiguredParams();
// One search on the calling thread, as the route topic and the go_to check run it: the stuck edges, the config's
// values and no flight maps (a flyer's fly legs are priced, not flown; flight searches run only on the route workers,
// contract C3). Recorded in the PerfMonitor row perfRow
Result SearchNow(Player const* bot, Point const& goal, char const* perfRow);
// World thread: starts RouteService::Instance() with WorldTravel.RouteThreads workers and its PerfMonitor rows
void StartRouteService();
// One line for `playerbots route status`: the service's counters and the stuck edges flagged now
std::string RouteServiceStatus();
}  // namespace TravelRoute

#endif
