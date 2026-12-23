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
// How long an opener may take in reach before the bot goes on without one (no energy, wrong position, immune)
inline constexpr std::uint32_t OPENER_MS = 1500;
// Not asked for so long: the approach is over, the next one counts anew
inline constexpr std::uint32_t ASKED_MS = 1000;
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
    bool Waits(bool inReach, std::uint32_t nowMs)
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
        return nowMs - reachedMs < OPENER_MS;
    }
};

constexpr bool OpensAgain(float healthPct, bool playerAttacks)
{
    return playerAttacks && healthPct <= SECOND_OPENING_HEALTH;
}

// Whether a player of that class loses most of his damage with his weapon. A hunter shoots with his, but at reach of
// a Dismantle he is about to leave
constexpr bool LivesByWeapon(std::uint8_t playerClass)
{
    switch (playerClass)
    {
        case 1:  // warrior
        case 2:  // paladin
        case 4:  // rogue
        case 6:  // death knight
        case 7:  // shaman
            return true;
        default:
            return false;
    }
}
}  // namespace rogue

#endif
