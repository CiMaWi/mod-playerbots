/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTPLANTYPES_H
#define _PLAYERBOT_QUESTPLANTYPES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

#include "PlannerIndexes.h"
#include "PlannerSnapshot.h"
#include "QuestIndex.h"
#include "QuestStats.h"
#include "QuestTakeRules.h"

// What the quest planner's parts share (the goals, the node route, the quest fields, the route costs; gathering orders
// its stops with the same helpers): the action times and log constants, the traits' weights, travel costs and the ways
// left out, the zone test, the plan's context, and the ordering of stops. Pure rules for a planner worker: no game
// header
namespace Planner
{
namespace Circuit
{
// All values are estimates [E] that WT14/WT17 tune
constexpr float HUB_GIVER_YARDS = 120.0f;      // the quest givers this near the bot make its hub
constexpr std::size_t EXACT_STOPS = 8;         // stops ordered exactly up to this; nearest neighbour + 2-opt above
constexpr std::size_t TWO_OPT_PASSES = 16;     // bound on the 2-opt passes
constexpr float TWO_OPT_GAIN = 0.01f;          // yards a 2-opt move must save
constexpr float KILL_SECONDS = 30.0f;          // per kill, finding the target included
constexpr float ITEM_SECONDS = 45.0f;          // per item, drop rates included
constexpr float OBJECT_SECONDS = 20.0f;        // per object used
constexpr float EXPLORE_SECONDS = 10.0f;       // per place explored
constexpr float TURNIN_SECONDS = 15.0f;        // per quest at its ender
constexpr float DEFAULT_RUN_SPEED = 7.0f;      // yards per second when the snapshot has none
constexpr std::uint32_t SLOT_COMPLETE = 0x01;  // QUEST_STATE_COMPLETE in the log slot's state
constexpr std::int32_t KILL_SLOTS = 4;         // creature or object counters in a log slot
constexpr std::uint16_t INSTANCE_FLAGS = Take::INSTANCE_FLAGS;
constexpr std::uint16_t GROUP_FLAGS = Take::GROUP_FLAGS;
constexpr std::uint16_t REPEAT_FLAGS = Take::REPEAT_FLAGS;
}  // namespace Circuit

// Weights from the bot's traits (WT14 fills them); the defaults are neutral
struct CircuitWeights
{
    float xp{1.0f};            // per XP point
    float copper{0.5f};        // XP worth of a copper: the band's fixed exchange, not the bot's need (QT.9)
    float thoroughness{1.0f};  // above 1 a bot takes and finishes more quests per circuit
    float caution{1.0f};       // above 1 a bot avoids risky quests sooner
};

// What the bot knows about a log quest beyond its slot (WT16 provides it; the harness supplies it)
struct QuestProgress
{
    std::uint32_t quest{0};
    float elapsedMinutes{0.0f};
    std::uint32_t deaths{0};
};

// Seconds from one place to another, negative when unreachable
using TravelCost = std::function<float(Place const&, Place const&)>;
constexpr float TRAVEL_NO_ROUTE = -1.0f;  // the search found no way there
constexpr float TRAVEL_CAPPED = -2.0f;    // past the job's searches (PlannerRouteCost.h): not searched

// Whether awareness calls a place's own ground deadly for a healthy bot of this level and side (0 Alliance, 1 Horde),
// at the place's own height (questing-2 QS16b, DP.23: the danger is awareness's, the plan only asks it). The service's
// is Awareness::GroundAt; empty (a harness without danger): nothing is deadly
using DeadlyAt = std::function<bool(Place const& place, std::uint8_t level, std::uint8_t side)>;

inline bool Deadly(DeadlyAt const* deadly, Place const& place, std::uint8_t level, std::uint8_t side)
{
    return deadly && *deadly && (*deadly)(place, level, side);
}

// Who asked a way the cost left out (planning WN1b): the plan counts its candidates without a route per asker
enum class RouteCaller : std::uint8_t
{
    NextZone,      // an outlevelled bot's next-zone hubs (Goals::FillFromIndexes)
    ClassQuest,    // a class quest's giver (Goals::FillClassQuests)
    MoveChain,     // the circuit's move to a chain quest's giver
    MoveDelivery,  // the circuit's move to a carried quest's ender camp
    MoveBracket,   // the circuit's move to a camp in the bracket
    Delivery,      // a carried quest's turn-in (Goals::Deliveries)
    Bind,          // the way back from the bind (the hearth option)
    Count
};

constexpr std::array<char const*, static_cast<std::size_t>(RouteCaller::Count)> ROUTE_CALLER_WORDS = {
    "next_zone", "class_quest", "move_chain", "move_delivery", "move_bracket", "delivery", "bind"};

// The candidates a plan left out for want of a route (no_route) or past the job's searches (capped), per asker, and
// whether an outlevelled bot's plan found no next zone at all. Written as plan:<word> circuit rows (QuestCircuitLog.h)
struct RouteGaps
{
    std::array<std::uint16_t, static_cast<std::size_t>(RouteCaller::Count)> noRoute{};
    std::array<std::uint16_t, static_cast<std::size_t>(RouteCaller::Count)> capped{};
    bool noNextZone{false};
    std::uint16_t deadly{0};  // hubs and camps left out, each once: their own ground is deadly for the bot (QS16b)

    void NoteDeadly()
    {
        if (deadly < std::numeric_limits<std::uint16_t>::max())
            ++deadly;
    }

    void Note(RouteCaller caller, float seconds)
    {
        auto& counts = seconds == TRAVEL_CAPPED ? capped : noRoute;
        std::uint16_t& count = counts[static_cast<std::size_t>(caller)];
        if (count < std::numeric_limits<std::uint16_t>::max())
            ++count;
    }

    void Add(RouteGaps const& other)
    {
        for (std::size_t i = 0; i < noRoute.size(); ++i)
        {
            noRoute[i] = static_cast<std::uint16_t>(
                std::min<std::uint32_t>(noRoute[i] + other.noRoute[i], std::numeric_limits<std::uint16_t>::max()));
            capped[i] = static_cast<std::uint16_t>(
                std::min<std::uint32_t>(capped[i] + other.capped[i], std::numeric_limits<std::uint16_t>::max()));
        }
        noNextZone = noNextZone || other.noNextZone;
        deadly = static_cast<std::uint16_t>(
            std::min<std::uint32_t>(deadly + other.deadly, std::numeric_limits<std::uint16_t>::max()));
    }
};

inline bool EnemySide(ZoneSide side, std::uint8_t team)
{
    return side == (team ? ZoneSide::Alliance : ZoneSide::Horde);
}

// The one test whether a zone may be offered as a place to go (the next-zone hubs, the bracket move), on any map: its
// level bracket fits the bot and it is not the enemy's side. Another plan's lock on a zone goes here (INTERFACE §7)
inline bool ZoneOffered(ZoneRecord const* zone, std::uint32_t level, std::uint8_t team)
{
    return zone && zone->high && level >= zone->low && level <= zone->high && !EnemySide(zone->side, team);
}

struct CircuitContext
{
    QuestIndex const* quests{nullptr};
    PlannerIndexes const* indexes{nullptr};  // zones for the bracket move and hubs for the reasons; may be null
    QuestStatsView const* stats{nullptr};
    CrowdingSnapshot const* crowding{nullptr};
    CircuitWeights weights;
    std::vector<std::uint32_t> protectedQuests;  // never abandoned: a group's or the bridge's goal (WT16 fills)
    std::vector<std::pair<std::uint32_t, float>> unlockBonus;  // (quest, bonus XP), sorted: class quests (WU20a)
    std::vector<QuestProgress> progress;
    // Sorted: the bot's given-up quests (QuestLog::Record::givenUp, a failed hand-in too, WQ34): a held one is never
    // worked or turned in, it waits in the log until it is grey; none is taken
    std::vector<std::uint32_t> givenUp;
    TravelCost travel;  // moving on; empty = straight yards at the run speed (same map only)
    DeadlyAt deadly;    // the ground of the hubs, camps and fields offered (QS16b); empty = nothing is deadly
};

namespace Circuit
{
struct Point
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

inline float Yards(Point const& a, Point const& b) { return std::hypot(a.x - b.x, a.y - b.y); }

inline Point PointOf(QuestPlace const& place) { return {place.x, place.y, place.z}; }

inline float PathYards(Point const& start, std::vector<Point> const& points, std::vector<std::uint32_t> const& order,
                       Point const& end)
{
    float yards = 0.0f;
    Point at = start;
    for (std::uint32_t const i : order)
    {
        yards += Yards(at, points[i]);
        at = points[i];
    }
    return yards + Yards(at, end);
}

// The shortest path from start through every point to end (Held-Karp over the subsets); ties to the lower index
inline std::vector<std::uint32_t> ExactOrder(Point const& start, std::vector<Point> const& points, Point const& end)
{
    std::size_t const n = points.size();
    if (!n)
        return {};
    constexpr float INF = std::numeric_limits<float>::infinity();
    std::size_t const full = std::size_t{1} << n;
    std::vector<float> cost(full * n, INF);
    std::vector<std::uint8_t> parent(full * n, 0xFF);
    for (std::size_t j = 0; j < n; ++j)
        cost[(std::size_t{1} << j) * n + j] = Yards(start, points[j]);
    for (std::size_t mask = 1; mask < full; ++mask)
        for (std::size_t j = 0; j < n; ++j)
        {
            float const here = cost[mask * n + j];
            if (!(mask & (std::size_t{1} << j)) || here == INF)
                continue;
            for (std::size_t k = 0; k < n; ++k)
            {
                if (mask & (std::size_t{1} << k))
                    continue;
                std::size_t const next = (mask | (std::size_t{1} << k)) * n + k;
                float const value = here + Yards(points[j], points[k]);
                if (value < cost[next])
                {
                    cost[next] = value;
                    parent[next] = static_cast<std::uint8_t>(j);
                }
            }
        }
    std::size_t last = 0;
    float best = INF;
    for (std::size_t j = 0; j < n; ++j)
    {
        float const value = cost[(full - 1) * n + j] + Yards(points[j], end);
        if (value < best)
        {
            best = value;
            last = j;
        }
    }
    std::vector<std::uint32_t> order(n);
    if (!(best < INF))  // a non-finite position: no path to rebuild, keep the given order
    {
        for (std::uint32_t i = 0; i < n; ++i)
            order[i] = i;
        return order;
    }
    std::size_t mask = full - 1;
    for (std::size_t i = n; i-- > 0;)
    {
        order[i] = static_cast<std::uint32_t>(last);
        std::uint8_t const previous = parent[mask * n + last];
        mask &= ~(std::size_t{1} << last);
        last = previous;
    }
    return order;
}

// Nearest neighbour from the start, then 2-opt with both ends fixed
inline std::vector<std::uint32_t> HeuristicOrder(Point const& start, std::vector<Point> const& points, Point const& end)
{
    std::size_t const n = points.size();
    std::vector<std::uint32_t> order;
    order.reserve(n);
    std::vector<bool> used(n, false);
    Point at = start;
    for (std::size_t step = 0; step < n; ++step)
    {
        std::size_t best = n;
        float bestYards = std::numeric_limits<float>::infinity();
        for (std::size_t i = 0; i < n; ++i)
        {
            float const yards = Yards(at, points[i]);
            if (!used[i] && yards < bestYards)
            {
                best = i;
                bestYards = yards;
            }
        }
        used[best] = true;
        order.push_back(static_cast<std::uint32_t>(best));
        at = points[best];
    }
    auto const pointAt = [&](std::size_t i) -> Point const&
    { return i == 0 ? start : (i == n + 1 ? end : points[order[i - 1]]); };
    for (std::size_t pass = 0; pass < TWO_OPT_PASSES; ++pass)
    {
        bool improved = false;
        for (std::size_t i = 1; i + 1 <= n; ++i)
            for (std::size_t j = i + 1; j <= n; ++j)
            {
                float const before = Yards(pointAt(i - 1), pointAt(i)) + Yards(pointAt(j), pointAt(j + 1));
                float const after = Yards(pointAt(i - 1), pointAt(j)) + Yards(pointAt(i), pointAt(j + 1));
                if (after + TWO_OPT_GAIN < before)
                {
                    std::reverse(order.begin() + static_cast<std::ptrdiff_t>(i - 1),
                                 order.begin() + static_cast<std::ptrdiff_t>(j));
                    improved = true;
                }
            }
        if (!improved)
            break;
    }
    return order;
}

inline std::vector<std::uint32_t> OrderStops(Point const& start, std::vector<Point> const& points, Point const& end)
{
    return points.size() <= EXACT_STOPS ? ExactOrder(start, points, end) : HeuristicOrder(start, points, end);
}

inline float ObjectiveSeconds(ObjectiveKind kind)
{
    switch (kind)
    {
        case ObjectiveKind::Kill:
            return KILL_SECONDS;
        case ObjectiveKind::Item:
            return ITEM_SECONDS;
        case ObjectiveKind::Object:
            return OBJECT_SECONDS;
        case ObjectiveKind::Explore:
            return EXPLORE_SECONDS;
        default:
            return 0.0f;
    }
}
}  // namespace Circuit
}  // namespace Planner

#endif
