/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NODEMEMORYTYPES_H
#define _PLAYERBOT_NODEMEMORYTYPES_H

#include <algorithm>
#include <compare>
#include <cstdint>
#include <vector>

// What a route knows of the quest nodes beside the plan itself: the nodes the bot's failures keep it from, those it
// saw empty and those other bots are ordered to. Types only, no game header
namespace Planner
{
// A node the bot saw empty (questing-3 QT28, QT.12): none of its spawns stood, so many seconds before the route begins
struct EmptiedNode
{
    std::uint32_t node{0};
    float seconds{0.0f};

    bool operator==(EmptiedNode const& other) const = default;
};

// A node other bots are ordered to (questing-4 QU23a, QU.37): the bot shares its field's supply with them
// (NodeRoute::CrowdShare). Players are not counted: they have no order
struct NodeCrowd
{
    std::uint32_t node{0};
    std::uint32_t bots{0};  // the other bots ordered to the node

    bool operator==(NodeCrowd const& other) const = default;
};

// Groups-guilds WS16b (WS.40): a node where awareness left a fight while an order worked it: the lowest fight strength
// it left there, in awareness's thousandths (1000: one ordinary creature of the level judged at), and that level
struct DangerNode
{
    std::uint32_t node{0};
    std::uint32_t strength{0};
    std::uint8_t level{0};

    bool operator==(DangerNode const& other) const = default;
};

// Awareness-7 AZ13 (AZ.6): a quest whose work beside one kind of creature failed again and again
struct QuestCreature
{
    std::uint32_t quest{0};
    std::uint32_t creature{0};  // its entry

    auto operator<=>(QuestCreature const& other) const = default;
};

// The nodes the bot's failed orders keep it from (questing-3 QT25, QT.11; FailureBook.h), each list sorted: a dry
// node gives no field work, so a hand-in or a take there stays a stop; a shut node (not reached) gives nothing; a
// `lone` node (danger nobody judged, CN.40) is dry for a bot in no party and open to a party.
// No node beside them is touched. The nodes it saw empty (QT30, sorted by node) keep it from nothing: the route
// prices them by what has respawned since (NodeRoute::Ask::emptiedNodes). WS16b (WS.40): the danger entries, one per
// node and sorted by node, give their fight needs only to a side that holds against them (NodeRoute::Ask::dangerNodes).
// AZ13: the pairs of quest and creature, sorted, take the quest's field work from every node that holds the creature
struct NodeMemory
{
    std::vector<std::uint32_t> dry;
    std::vector<std::uint32_t> shut;
    std::vector<EmptiedNode> emptied;
    std::vector<DangerNode> danger;
    std::vector<std::uint32_t> lone{};
    std::vector<std::uint64_t> places{};  // failed orders without a node (GoalApply::PlaceSubject), sorted
    std::vector<QuestCreature> creatures{};

    bool operator==(NodeMemory const& other) const = default;
};

// The dry nodes of a bot in no party, sorted
inline std::vector<std::uint32_t> DryAlone(NodeMemory const& memory)
{
    std::vector<std::uint32_t> dry = memory.dry;
    dry.insert(dry.end(), memory.lone.begin(), memory.lone.end());
    std::sort(dry.begin(), dry.end());
    dry.erase(std::unique(dry.begin(), dry.end()), dry.end());
    return dry;
}
}  // namespace Planner

#endif
