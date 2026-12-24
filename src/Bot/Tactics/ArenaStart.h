/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ARENASTART_H
#define _PLAYERBOT_ARENASTART_H

#include <cstdint>

// The first moments of an arena match, free of the game: how long the gates are open, and while what nobody fights

constexpr std::uint32_t ARENA_MAP_RING_OF_VALOR = 618;
constexpr std::uint32_t RING_OF_VALOR_IDLE_MS = 21000;  // its elevators carry the teams this long

// The ms since the gates opened, from the battleground's own clock: Battleground::GetStartTime counts from the
// preparation's start (both count only while players are in), the preparation lasts prepMs (Arena.PrepTime)
constexpr std::uint32_t ArenaSinceGatesMs(std::uint32_t bgStartTimeMs, std::uint32_t prepMs)
{
    return bgStartTimeMs > prepMs ? bgStartTimeMs - prepMs : 0;
}

// Before the gates open, and in Ring of Valor while the elevators run
constexpr bool ArenaIdle(bool inProgress, bool ringOfValor, std::uint32_t sinceGatesMs)
{
    return !inProgress || (ringOfValor && sinceGatesMs < RING_OF_VALOR_IDLE_MS);
}

static_assert(ArenaSinceGatesMs(10000, 15000) == 0 && ArenaSinceGatesMs(19000, 15000) == 4000);
static_assert(ArenaIdle(false, false, 0) && ArenaIdle(true, true, 20000));
static_assert(!ArenaIdle(true, true, 21000) && !ArenaIdle(true, false, 1));

#endif
