/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTVALUE_H
#define _PLAYERBOT_QUESTVALUE_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "ItemWorthRules.h"
#include "NodeOffers.h"
#include "NodeTargets.h"
#include "PlannerSnapshot.h"
#include "QuestFields.h"
#include "QuestIndex.h"
#include "QuestTakeRules.h"
#include "TravelGraph.h"

// questing-4 QU15 (QU.15): what a held quest is worth now. Its worth pays at the hand-in, so the time until then costs
// what the bot would earn elsewhere in it: the value is the worth less the going rate times the time left, never below
// 0. The time left is rough: straight walks at run speed, and the credits left at the plan's seconds each
namespace Planner
{
namespace QuestValue
{
using QuestFields::Need;
using QuestFields::NeedKind;

// Yellow quests per hour per level band (WorldTravel::LevelBand): the bots' medians as QU30 measured them
constexpr std::array<float, WorldTravel::LEVEL_BAND_COUNT> GOING_RATE = {3.45f, 1.60f, 1.46f, 1.76f, 1.49f};
constexpr float MINUTES_PER_HOUR = 60.0f;
constexpr float SECONDS_PER_MINUTE = 60.0f;

// The going rate in worth per minute: the band's yellow quests per hour, each the XP of a quest of the bot's level
// (Take::LevelXp) at its XP weight, times the bench's factor (RoughFigures::rate)
inline float RateOf(QuestFields::Pricing const& pricing)
{
    std::uint8_t const level = std::max<std::uint8_t>(pricing.level, 1);
    return GOING_RATE[WorldTravel::LevelBand(level)] * pricing.rough.rate * Take::LevelXp(level) * pricing.weights.xp /
           MINUTES_PER_HOUR;
}

// Where a quest's work and enders are, and how fast the bot walks there
struct Context
{
    QuestIndex const& index;
    NodeTargets const& targets;
    TravelGraph const& graph;
    std::uint8_t team{0};
    float runSpeed{QuestPlan::DEFAULT_RUN_SPEED};  // yards per second
};

struct Left
{
    bool known{false};  // false: its only work, or every ender it may use, is on another map
    float seconds{0.0f};
    float walkSeconds{0.0f};
    std::uint32_t node{0};  // the node of its work walked to first; 0: straight to the ender
};

// The time left of a quest from a place, from its needs (QuestFields::Needs; the other quests' are passed over): the
// straight walk to the nearest node of its open work on the place's map, each open need's credits at its seconds, and
// the straight walk from there to its nearest usable ender. Work without a node adds no walk; a ready quest, or one
// whose open work has no node, walks straight to the ender
inline Left TimeLeft(QuestRecord const& quest, std::span<Need const> needs, Context const& context, Place const& from)
{
    auto const yards = [](Place const& a, float x, float y, float z) { return std::hypot(a.x - x, a.y - y, a.z - z); };
    Left left;
    float work = 0.0f;
    bool workElsewhere = false;
    float nearest = std::numeric_limits<float>::max();
    Place start = from;
    for (Need const& need : needs)
    {
        if (need.quest != quest.id || need.kind == NeedKind::HandIn || need.kind == NeedKind::Take)
            continue;
        work += static_cast<float>(need.left) * need.seconds;
        for (std::uint32_t const id : NodeRoute::NodesOfNeed(context.targets, need).nodes)
        {
            std::uint32_t const at = context.graph.IndexOfId(id);
            if (at == TravelGraph::NO_NODE)
                continue;
            TravelGraphNode const& node = context.graph.GetNode(at);
            if (node.mapId != from.map)
            {
                workElsewhere = true;
                continue;
            }
            float const distance = yards(from, node.x, node.y, node.z);
            if (distance < nearest)
            {
                nearest = distance;
                start = {node.mapId, node.x, node.y, node.z};
                left.node = id;
            }
        }
    }
    if (!left.node && workElsewhere)
        return left;
    float ender = std::numeric_limits<float>::max();
    for (std::uint32_t const at : quest.enders)
        if (at < context.index.places.size())
        {
            QuestPlace const& place = context.index.places[at];
            if (place.mapId == from.map && EnderUsable(place, context.team))
                ender = std::min(ender, yards(start, place.x, place.y, place.z));
        }
    if (ender == std::numeric_limits<float>::max())
    {
        left.node = 0;
        return left;
    }
    left.known = true;
    left.walkSeconds = ((left.node ? nearest : 0.0f) + ender) / std::max(context.runSpeed, 1.0f);
    left.seconds = left.walkSeconds + work;
    return left;
}

// The worth less the rate (worth per minute) times the time left, never below 0; an unknown time is worth 0
inline float ValueOf(float worth, Left const& left, float rate)
{
    if (!left.known)
        return 0.0f;
    return std::max(0.0f, worth - rate * left.seconds / SECONDS_PER_MINUTE);
}

// A quest of the log as the value counts it
struct Reading
{
    bool counted{false};  // Needs gave it a need; else it has no value (red, listed, refused, given up, no ender)
    float worth{0.0f};
    Left left{};
    float value{0.0f};
};

inline Reading ReadingOf(QuestRecord const& quest, std::span<Need const> needs, Context const& context,
                         Place const& from, QuestFields::Pricing const& pricing, float rate)
{
    Reading reading;
    reading.counted =
        std::any_of(needs.begin(), needs.end(), [&quest](Need const& need) { return need.quest == quest.id; });
    if (!reading.counted)
        return reading;
    reading.worth = QuestFields::QuestWorth(quest, pricing, context.index);
    reading.left = TimeLeft(quest, needs, context, from);
    reading.value = ValueOf(reading.worth, reading.left, rate);
    return reading;
}

// The log's value: the sum of its quests' at the going rate; a slot without a quest counts 0
inline float LogValue(Context const& context, std::span<QuestSlot const> log, Place const& from,
                      QuestFields::Pricing const& pricing, std::uint32_t groupSize,
                      std::span<std::uint32_t const> givenUp = {})
{
    std::vector<Need> const needs = QuestFields::Needs(context.index, log, context.team, pricing, groupSize, givenUp);
    float const rate = RateOf(pricing);
    float sum = 0.0f;
    for (QuestSlot const& slot : log)
        if (QuestRecord const* quest = slot.quest ? context.index.Find(slot.quest) : nullptr)
            sum += ReadingOf(*quest, needs, context, from, pricing, rate).value;
    return sum;
}
}  // namespace QuestValue
}  // namespace Planner

#endif
