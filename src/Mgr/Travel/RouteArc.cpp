/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RouteArc.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "Chat.h"
#include "DBCStores.h"
#include "GridDefines.h"
#include "JumpProbe.h"
#include "MMapMgr.h"
#include "Map.h"
#include "MapMgr.h"
#include "StraightStep.h"
#include "World.h"

namespace
{
using Clock = std::chrono::steady_clock;
namespace Arc = Acore::JumpArc;

constexpr std::uint32_t MAX_THREADS = 256;
constexpr std::uint32_t PHASE = 1;
constexpr float DAMAGE_LIMIT = 0.15f;  // of the maximum health
constexpr float MAX_SPEED = 100.0f;    // yd/s: keeps the grids round an arc few
// The longest flight the sweep follows: MAX_STEPS pieces of 50 ms
constexpr float MAX_FLIGHT_SECONDS = Arc::MAX_STEPS * 0.05f;
constexpr std::size_t BLOCKS = static_cast<std::size_t>(Arc::Block::Void) + 1;

struct Item
{
    std::uint32_t mapId{0};
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    float angle{0.0f};
    float speed{0.0f};
    Arc::Takeoff how{Arc::Takeoff::Jump};
};

// `<map> x y z angle speed jump|run`; the point may also be written x,y,z
bool Parse(std::string text, Item& item)
{
    std::replace(text.begin(), text.end(), ',', ' ');
    std::istringstream in(text);
    std::string how;
    std::string rest;
    if (!(in >> item.mapId >> item.x >> item.y >> item.z >> item.angle >> item.speed >> how) || (in >> rest))
        return false;

    if (how != "jump" && how != "run")
        return false;

    item.how = how == "jump" ? Arc::Takeoff::Jump : Arc::Takeoff::RunOff;
    return std::isfinite(item.angle) && item.speed >= 0.0f && item.speed <= MAX_SPEED &&
           Acore::IsValidMapCoord(item.x, item.y, item.z) && sMapStore.LookupEntry(item.mapId);
}

Arc::Question QuestionOf(Item const& item)
{
    Arc::Question question;
    question.from = {item.x, item.y, item.z};
    question.angle = item.angle;
    question.speed = item.speed;
    question.how = item.how;
    question.damageLimit = DAMAGE_LIMIT;
    question.damageRate = sWorld->getRate(RATE_DAMAGE_FALL);
    return question;
}

// The grids (terrain, vmap and mmap tile) an arc can read, so no worker creates one beside readers
void EnsureGrids(Map& map, Item const& item)
{
    float const reach = Arc::Question().walk + item.speed * MAX_FLIGHT_SECONDS;
    float const edge = MAP_HALFSIZE - 1.0f;
    auto const within = [edge](float value) { return std::clamp(value, -edge, edge); };
    // grid indices fall as x and y grow
    GridCoord const low = Acore::ComputeGridCoord(within(item.x + reach), within(item.y + reach));
    GridCoord const high = Acore::ComputeGridCoord(within(item.x - reach), within(item.y - reach));
    for (std::uint32_t gx = low.x_coord; gx <= high.x_coord; ++gx)
    {
        for (std::uint32_t gy = low.y_coord; gy <= high.y_coord; ++gy)
        {
            GridCoord const grid(gx, gy);
            if (!map.IsGridCreated(grid))
                map.GetGridTerrainData(grid);
        }
    }
}

// The map ready for lookups from any thread while the world thread waits
Map* Prepare(Item const& item)
{
    Map* map = sMapMgr->CreateBaseMap(item.mapId);
    EnsureGrids(*map, item);
    return map;
}

dtQueryFilter BotFloor()
{
    dtQueryFilter filter;
    filter.setIncludeFlags(MMAP::CORNER_FLOOR_INCLUDE);
    filter.setExcludeFlags(MMAP::CORNER_FLOOR_EXCLUDE);
    return filter;
}

Arc::Answer Answer(Map& map, dtNavMeshQuery const* query, dtQueryFilter const& filter, Item const& item)
{
    Arc::Question const question = QuestionOf(item);
    Arc::MapProbe const probe(map, PHASE, question.collisionHeight);
    Arc::MeshPlaces const places(probe, query, filter);
    return Arc::Ask(question, probe, places);
}

float Distance(Item const& item, Arc::Answer const& answer)
{
    return std::hypot(answer.arc.landing.x - item.x, answer.arc.landing.y - item.y);
}

char const* OutcomeName(Arc::Outcome outcome)
{
    switch (outcome)
    {
        case Arc::Outcome::Landed:
            return "floor";
        case Arc::Outcome::Liquid:
            return "water";
        case Arc::Outcome::Void:
            return "void";
        case Arc::Outcome::DropCap:
            return "cut";
        case Arc::Outcome::StepCap:
            return "airborne";
    }
    return "?";
}

bool HandleOne(ChatHandler* handler, std::string const& args)
{
    Item item;
    if (!Parse(args, item))
    {
        handler->SendErrorMessage(
            "ROUTE arc: usage: <map> x,y,z <angle rad> <speed yd/s> jump|run  |  bench <file> [threads=N]");
        return false;
    }

    Map& map = *Prepare(item);
    dtQueryFilter const filter = BotFloor();
    Arc::Answer const answer = Answer(map, map.GetMapCollisionData().GetMMapData().GetNavMeshQuery(), filter, item);
    Arc::Trajectory const& arc = answer.arc;
    char const* const contact = arc.contact == Arc::Contact::Wall      ? "wall"
                                : arc.contact == Arc::Contact::Ceiling ? "ceiling"
                                                                       : "none";
    handler->PSendSysMessage(
        "ROUTE arc: block={} on={} land={:.2f},{:.2f},{:.2f} polygon={} air={:.3f} damage={:.3f} dist={:.2f} "
        "contact={} segments={}",
        Arc::BlockName(answer.block), OutcomeName(arc.outcome), arc.landing.x, arc.landing.y, arc.landing.z,
        answer.polygon, answer.airTime, answer.damage, Distance(item, answer), contact, arc.segments.size());
    return true;
}

// Runs work(thread, index) for every index on `threads` threads while the world thread waits, counting its loop on as
// long as they make progress (the freeze detector watches that counter). The wall time in seconds.
double RunThreaded(std::size_t count, std::uint32_t threads,
                   std::function<void(std::uint32_t, std::size_t)> const& work)
{
    std::atomic<std::size_t> next{0};
    std::atomic<std::size_t> done{0};
    std::vector<std::thread> workers;
    std::vector<Clock::time_point> ends(threads);
    Clock::time_point const start = Clock::now();
    for (std::uint32_t t = 0; t < threads; ++t)
    {
        workers.emplace_back(
            [&, t]()
            {
                for (std::size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1))
                {
                    work(t, i);
                    done.fetch_add(1, std::memory_order_release);
                }
                ends[t] = Clock::now();
            });
    }
    std::size_t seen = 0;
    while (seen < count)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        std::size_t const now = done.load(std::memory_order_acquire);
        if (now != seen)
            ++World::m_worldLoopCounter;
        seen = now;
    }
    for (std::thread& worker : workers)
        worker.join();
    return std::chrono::duration<double>(*std::max_element(ends.begin(), ends.end()) - start).count();
}

// "mean M us, p99 P us" of per-item times in microseconds
std::string Times(std::vector<float> micros)
{
    if (micros.empty())
        return "none timed";

    double sum = 0.0;
    for (float const value : micros)
        sum += value;
    std::sort(micros.begin(), micros.end());
    return Acore::StringFormat("mean {:.2f} us, p99 {:.2f} us", sum / micros.size(),
                               micros[(micros.size() - 1) * 99 / 100]);
}

float Micros(Clock::time_point from) { return std::chrono::duration<float, std::micro>(Clock::now() - from).count(); }

bool HandleBench(ChatHandler* handler, std::string path)
{
    std::uint32_t threads = 1;
    std::size_t const word = path.rfind(" threads=");
    if (word != std::string::npos)
    {
        char* end = nullptr;
        unsigned long const count = std::strtoul(path.c_str() + word + 9, &end, 10);
        if (!end || *end || count < 1 || count > MAX_THREADS)
        {
            handler->SendErrorMessage("ROUTE arc bench: use threads=1..{}", MAX_THREADS);
            return false;
        }
        threads = static_cast<std::uint32_t>(count);
        path.erase(word);
    }

    std::ifstream in{std::filesystem::path(path)};
    if (!in)
    {
        handler->SendErrorMessage("ROUTE arc bench: cannot read {} (lines: map x y z angle speed jump|run)", path);
        return false;
    }
    std::vector<Item> items;
    std::uint32_t skipped = 0;
    std::string line;
    while (std::getline(in, line))
    {
        std::size_t const first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#')
            continue;

        Item item;
        if (Parse(line, item))
            items.push_back(item);
        else
            ++skipped;
    }
    if (items.empty())
    {
        handler->SendErrorMessage("ROUTE arc bench: no arc in {} ({} lines skipped)", path, skipped);
        return false;
    }

    // All grids first, then the game objects' tree (rebuilt on the first lookup after a change), then one query per
    // worker and map: the map's own is for one thread
    std::map<std::uint32_t, Map*> maps;
    for (Item const& item : items)
        maps[item.mapId] = Prepare(item);
    std::vector<std::map<std::uint32_t, MMAP::ManagedNavMeshQuery>> queries(threads);
    for (auto const& [mapId, map] : maps)
    {
        map->Balance();
        dtNavMesh const* navMesh = map->GetMapCollisionData().GetMMapData().GetNavMesh();
        for (std::uint32_t t = 0; navMesh && t < threads; ++t)
        {
            queries[t][mapId] = MMAP::MMapMgr::CreateNavMeshQuery(navMesh);
            if (!queries[t][mapId])
            {
                handler->SendErrorMessage("ROUTE arc bench: no navmesh query for map {}", mapId);
                return false;
            }
        }
    }
    auto const queryOf = [&queries](std::uint32_t thread, std::uint32_t mapId) -> dtNavMeshQuery const*
    {
        auto const found = queries[thread].find(mapId);
        return found == queries[thread].end() ? nullptr : found->second.get();
    };
    std::uint32_t gridsBefore = 0;
    for (auto const& entry : maps)
        gridsBefore += entry.second->GetCreatedGridsCount();

    dtQueryFilter const filter = BotFloor();
    std::size_t const count = items.size();
    std::vector<float> arcMicros(count);
    std::vector<float> yards(count);
    std::vector<Arc::Block> blocks(count);
    double const arcWall = RunThreaded(count, threads,
                                       [&](std::uint32_t thread, std::size_t i)
                                       {
                                           Item const& item = items[i];
                                           Map& map = *maps.at(item.mapId);
                                           Clock::time_point const from = Clock::now();
                                           Arc::Answer const answer =
                                               Answer(map, queryOf(thread, item.mapId), filter, item);
                                           arcMicros[i] = Micros(from);
                                           yards[i] = Distance(item, answer);
                                           blocks[i] = answer.block;
                                       });

    // The ground test from the same starts, the same way and the arc's length on the map
    std::vector<float> groundMicros(count, -1.0f);
    double const groundWall = RunThreaded(count, threads,
                                          [&](std::uint32_t thread, std::size_t i)
                                          {
                                              Item const& item = items[i];
                                              dtNavMeshQuery const* query = queryOf(thread, item.mapId);
                                              if (!query)
                                                  return;

                                              float const point[3] = {item.y, item.z, item.x};  // Detour's order
                                              Clock::time_point const from = Clock::now();
                                              Acore::Straight::From(*query, filter, point, std::sin(item.angle),
                                                                    std::cos(item.angle), yards[i]);
                                              groundMicros[i] = Micros(from);
                                          });

    std::uint32_t gridsAfter = 0;
    for (auto const& entry : maps)
        gridsAfter += entry.second->GetCreatedGridsCount();
    std::array<std::size_t, BLOCKS> answers{};
    for (Arc::Block const block : blocks)
        ++answers[static_cast<std::size_t>(block)];
    std::string names;
    for (std::size_t i = 0; i < BLOCKS; ++i)
        names += Acore::StringFormat(" {}={}", Arc::BlockName(static_cast<Arc::Block>(i)), answers[i]);
    groundMicros.erase(std::remove(groundMicros.begin(), groundMicros.end(), -1.0f), groundMicros.end());

    handler->PSendSysMessage("ROUTE arc bench: {} arcs ({} lines skipped) on {} threads; answers:{}", count, skipped,
                             threads, names);
    handler->PSendSysMessage("ROUTE arc bench: arc wall {:.1f} ms, {}; grids made by workers {}", arcWall * 1000.0,
                             Times(arcMicros), gridsAfter - gridsBefore);
    handler->PSendSysMessage("ROUTE arc bench: ground test wall {:.1f} ms, {}, over {} arcs with a mesh",
                             groundWall * 1000.0, Times(groundMicros), groundMicros.size());
    return true;
}
}  // namespace

bool RouteArc::HandleCommand(ChatHandler* handler, char const* args)
{
    std::string const text = args ? args : "";
    if (text.rfind("bench ", 0) == 0)
        return HandleBench(handler, text.substr(6));

    return HandleOne(handler, text);
}
