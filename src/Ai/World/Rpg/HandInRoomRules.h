/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HANDINROOMRULES_H
#define _PLAYERBOT_HANDINROOMRULES_H

#include <cstdint>

// questing WQ43 (WQ.49): room before a hand-in. When the rewards of a quest to hand in need more free slots than the
// bot has, it destroys as many stacks as slots are short, those worth least of the ones loot may push out too
// (RoomCandidates.h, ItemAnswer::SlotsToGive). Pure: the slots the rewards take; no game object.
// tests/hand-in-room-selftest.cpp checks it
namespace Planner
{
namespace HandInRoom
{
// The new slots one reward item takes: its units less what a stack the bot carries still holds (the carried units
// are taken as packed in full stacks), in stacks of at most maxStack
constexpr std::uint32_t SlotsFor(std::uint32_t count, std::uint32_t maxStack, std::uint32_t carried)
{
    std::uint32_t const stack = maxStack ? maxStack : 1;
    std::uint32_t const room = carried && stack > 1 ? (stack - carried % stack) % stack : 0;
    std::uint32_t const rest = count > room ? count - room : 0;
    return (rest + stack - 1) / stack;
}

// The slots the bot lacks for rewards that take `needed` new slots
constexpr std::uint32_t SlotsShort(std::uint32_t needed, std::uint32_t free)
{
    return needed > free ? needed - free : 0;
}
}  // namespace HandInRoom
}  // namespace Planner

#endif
