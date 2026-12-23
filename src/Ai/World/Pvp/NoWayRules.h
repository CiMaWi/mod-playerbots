/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_NOWAYRULES_H
#define _PLAYERBOT_NOWAYRULES_H

#include <array>
#include <cstddef>
#include <cstdint>

// An enemy player the bot has no way to (world PvP, open world): who is asked for a way before a fight begins, when a
// bot gives an enemy up whom its approach never reaches, and how long it then leaves him alone. Player-free
// (tests/no-way-rules-selftest.cpp); the glue is in FightEnthusiasm.cpp
namespace NoWay
{
// The approach was refused over this long: the bot gives the enemy up
constexpr std::uint32_t GIVE_UP_MS = 8 * 1000;
// A refusal this long after the last one begins the count again: the bot moved or did something else in between
constexpr std::uint32_t GAP_MS = 4 * 1000;
// It leaves him alone this long, then he may be asked for again
constexpr std::uint32_t ALONE_MS = 60 * 1000;
// The enemies it keeps in mind at once; one more takes the oldest's place
constexpr std::size_t KEPT = 4;

struct Left
{
    std::uint64_t guid = 0;  // 0 for none
    std::uint32_t sinceMs = 0;
};

struct State
{
    std::uint64_t triedGuid = 0;
    std::uint32_t firstMs = 0;
    std::uint32_t lastMs = 0;
    std::array<Left, KEPT> left{};
    std::size_t next = 0;
};

// Whether the bot must walk to the enemy to fight him, so a way is asked for before it enters: a melee bot always, a
// ranged one beyond its range. A bot in the air is not asked: it has no floor to start from
constexpr bool AsksWay(bool melee, float yards, float rangeYards, bool aloft)
{
    return !aloft && (melee || yards > rangeYards);
}

// What the search answered: no way, unless the bot itself stands off the floor, which says nothing about the enemy
constexpr bool HasWay(bool found, bool startOffFloor) { return found || startOffFloor; }

// The approach to `guid` found no way now; true when it has found none for GIVE_UP_MS (the count then begins again)
inline bool Refused(State& state, std::uint64_t guid, std::uint32_t nowMs)
{
    if (state.triedGuid != guid || nowMs - state.lastMs > GAP_MS)
    {
        state.triedGuid = guid;
        state.firstMs = nowMs;
    }
    state.lastMs = nowMs;
    if (nowMs - state.firstMs < GIVE_UP_MS)
        return false;
    state.triedGuid = 0;
    return true;
}

inline bool IsLeft(State const& state, std::uint64_t guid, std::uint32_t nowMs)
{
    for (Left const& left : state.left)
        if (guid && left.guid == guid && nowMs - left.sinceMs < ALONE_MS)
            return true;
    return false;
}

inline void Leave(State& state, std::uint64_t guid, std::uint32_t nowMs)
{
    for (Left& left : state.left)
    {
        if (left.guid != guid)
            continue;
        left.sinceMs = nowMs;
        return;
    }
    state.left[state.next] = {guid, nowMs};
    state.next = (state.next + 1) % KEPT;
}
}  // namespace NoWay

#endif
