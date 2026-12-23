/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ROGUEOPENINGRULES_H
#define _PLAYERBOT_ROGUEOPENINGRULES_H

#include <cstdint>

// How a rogue opens on an enemy player (PvP class matchups VM11): from stealth, with an opener, and a second time
// after a Vanish. Player-free for the selftest (tests/rogue-opening-selftest.cpp)
namespace rogue
{
// How long an opener may take in reach before the bot goes on without one (wrong position, immune)
inline constexpr std::uint32_t OPENER_MS = 1500;
// The same while the bot lacks the energy for one, as after a Vanish in the middle of a fight
inline constexpr std::uint32_t OPENER_ENERGY_MS = 4000;
inline constexpr std::uint32_t OPENER_ENERGY = 60;
// Not asked for so long: the approach is over, the next one counts anew. Longer than a bot goes without a look (its
// regular check is 1 to 3 s apart), or the wait would begin anew at each
inline constexpr std::uint32_t ASKED_MS = 3500;
// At or below this health a Vanish buys the second opening; above it the first still runs
inline constexpr float SECOND_OPENING_HEALTH = 60.0f;
// Stealth this long before an arena's gates open: the last casts of the preparation are done
inline constexpr std::int32_t STEALTH_BEFORE_GATES_MS = 12000;

struct OpeningHold
{
    std::uint32_t reachedMs{0};  // since when the target stands in reach, 0: it does not
    std::uint32_t askedMs{0};

    // A stealthed rogue is about to cast what would break its stealth without opening: true while an opener still has
    // its chance
    bool Waits(bool inReach, std::uint32_t energy, std::uint32_t nowMs)
    {
        bool const fresh = !reachedMs || nowMs - askedMs > ASKED_MS;
        askedMs = nowMs;
        if (!inReach)
        {
            reachedMs = 0;
            return true;
        }
        if (fresh)
        {
            reachedMs = nowMs ? nowMs : 1;
            return true;
        }
        return nowMs - reachedMs < (energy < OPENER_ENERGY ? OPENER_ENERGY_MS : OPENER_MS);
    }
};

constexpr bool OpensAgain(float healthPct, bool playerAttacks)
{
    return playerAttacks && healthPct <= SECOND_OPENING_HEALTH;
}
}  // namespace rogue

#endif
