/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTROUTE_H
#define _PLAYERBOT_QUESTROUTE_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "PlannerSnapshot.h"
#include "QuestCircuit.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestOrderTypes.h"

// What a quest route shares with its build on the travel graph's nodes (NodeRoute.h; questing plan WQ17c, WQ.40 to
// WQ.43): the route's tuning values, the log as the plan expects it to be and its advance after a stop, a stop and its
// worth per minute, and the squares closed to the bot. Pure rules for a planner worker: no game header, no config, no
// state. tests/node-route-selftest.cpp proves them
namespace Planner
{
namespace Route
{
static_assert(ORDER_HAND_IN == QuestFields::HAND_IN && ORDER_TAKE == QuestFields::TAKE);

// Tuning values
constexpr float HORIZON_MINUTES = 30.0f;         // a stop is added while the route before it is shorter
constexpr std::size_t MAX_STOPS = 5;             // a handful
constexpr float ALLOWANCE_YARDS = 184.0f;        // the median of the user's detours (WQ.37's research)
constexpr float STAY_MINUTES = 5.0f;             // a stop's planned stay (PLAN 3.10 part 1)
constexpr float NPC_STAY_FLOOR_MINUTES = 0.25f;  // the shortest stay at hand-ins and takes

// What ends a route besides the horizon and the stop limit: a stop worth less per minute than the route (WQ17c), or
// nothing (StopRule::HorizonOnly, the replay's alternative of WQ17d)
enum class StopRule : std::uint8_t
{
    RateHolds,
    HorizonOnly
};

// What the log's advance reads of the bot (Advance)
struct Ask
{
    std::uint8_t team{0};
    std::uint8_t groupSize{0};
    std::span<std::uint32_t const> givenUp;  // sorted: the bot's given-up quests, which give no need (WQ34)
    QuestFields::Pricing pricing{};
};

// The log as the plan expects it to be: the needs (those a stop opens are appended). It has no limit (WQ40)
struct Log
{
    std::vector<QuestFields::Need> needs;
};

struct Stop
{
    QuestOrder order;
    float worth{0.0f};  // the expected credits' worth
};

inline float StopValue(float worth, float walkMinutes, float stayMinutes)
{
    float const minutes = walkMinutes + stayMinutes;
    return minutes > 0.0f ? worth / minutes : 0.0f;
}

namespace Detail
{
inline bool NearClosed(std::span<std::uint64_t const> closed, std::uint64_t key)
{
    if (closed.empty())
        return false;
    for (std::int32_t dx = -1; dx <= 1; ++dx)
        for (std::int32_t dy = -1; dy <= 1; ++dy)
            if (std::binary_search(closed.begin(), closed.end(),
                                   FieldCellKey(FieldMapOf(key), FieldCellXOf(key) + dx, FieldCellYOf(key) + dy)))
                return true;
    return false;
}

// The credits the plan takes off a need for a stop: the stop's expected credits, rounded
inline std::uint32_t Taken(QuestFields::Need const& need, float credits)
{
    return std::min(need.left, static_cast<std::uint32_t>(std::lround(credits)));
}

// The needs of one quest as a slot of the log would give them
inline std::vector<QuestFields::Need> NeedsOf(QuestIndex const& index, Ask const& ask, std::uint32_t quest, bool ready)
{
    QuestSlot slot;
    slot.quest = quest;
    slot.state = ready ? Circuit::SLOT_COMPLETE : 0;
    return QuestFields::Needs(index, std::span<QuestSlot const>(&slot, 1), ask.team, ask.pricing, ask.groupSize,
                              ask.givenUp);
}

}  // namespace Detail

// The log after an order as the plan expects it: the expected credits off their needs; a taken quest gets its
// objective needs (its hand-in at once when it has none); a quest whose credits are then all expected gets its
// hand-in need
inline void Advance(QuestIndex const& index, Ask const& ask, Log& log, QuestOrder const& order)
{
    std::vector<std::uint32_t> worked;
    for (QuestOrderNeed const& expected : order.expected)
    {
        auto const it =
            std::find_if(log.needs.begin(), log.needs.end(), [&expected](QuestFields::Need const& need)
                         { return need.left && need.quest == expected.quest && need.objective == expected.objective; });
        if (it == log.needs.end())
            continue;
        std::uint32_t const taken = std::min(it->left, expected.credits);
        if (!taken)
            continue;
        it->left -= taken;
        if (expected.objective == ORDER_HAND_IN)
            continue;
        if (expected.objective == ORDER_TAKE)
        {
            std::vector<QuestFields::Need> opened = Detail::NeedsOf(index, ask, expected.quest, false);
            if (opened.empty())
                opened = Detail::NeedsOf(index, ask, expected.quest, true);
            log.needs.insert(log.needs.end(), opened.begin(), opened.end());
        }
        else
            worked.push_back(expected.quest);
    }
    for (std::uint32_t const quest : worked)
    {
        bool open = false;
        bool handIn = false;
        for (QuestFields::Need const& need : log.needs)
            if (need.quest == quest)
            {
                handIn = handIn || need.objective == ORDER_HAND_IN;
                open = open || (need.objective < ORDER_TAKE && need.left);
            }
        if (open || handIn)
            continue;
        std::vector<QuestFields::Need> const ready = Detail::NeedsOf(index, ask, quest, true);
        log.needs.insert(log.needs.end(), ready.begin(), ready.end());
    }
}

}  // namespace Route
}  // namespace Planner

#endif
