/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RAISEORDERRULES_H
#define _PLAYERBOT_RAISEORDERRULES_H

#include <cstddef>

// Class combat KE5c: whom a bot raises first, without the core (tests/raise-order-selftest.cpp)
namespace RaiseOrderRules
{
// The smaller the sooner. In a fight another member who can raise in a fight comes first (it raises more), then the
// tank, then the healer; out of one the healer, then the tank. The master is first either way
constexpr int Rank(bool isMaster, bool canRaise, bool isTank, bool isHeal, bool inFight)
{
    if (isMaster)
        return 0;
    if (inFight)
        return canRaise ? 1 : isTank ? 2 : isHeal ? 3 : 4;
    return isHeal ? 1 : isTank ? 2 : 3;
}

// Dungeons WJ20a: Rebirth in a party of five
constexpr int NO_RAISE = -1;                // kept for later
constexpr float LAST_ATTACKER_PCT = 15.0f;  // the last attacker under this: the free raise after the fight serves

constexpr bool FightNearlyOver(std::size_t attackers, float lastHealthPct)
{
    return attackers == 1 && lastHealthPct < LAST_ATTACKER_PCT;
}

// The smaller the sooner: the master, the healer, the tank; a damage dealer only while the tank or the healer is not
// alive. tankAlive and healerAlive are the party's on the bot's map
constexpr int FightRank(bool isMaster, bool isTank, bool isHeal, bool tankAlive, bool healerAlive)
{
    if (isMaster)
        return 0;
    if (isHeal)
        return 1;
    if (isTank)
        return 2;
    return tankAlive && healerAlive ? NO_RAISE : 3;
}

// Groups-4 GD.14: in a dungeon a bot told to "wait here" is no part of the party. It raises nobody and nobody raises
// it, until it is freed. Elsewhere "stay" only holds the feet
constexpr bool MayRaise(bool inDungeon, bool raiserWaits, bool deadWaits)
{
    return !inDungeon || (!raiserWaits && !deadWaits);
}
}  // namespace RaiseOrderRules

#endif
