/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RAISEORDERRULES_H
#define _PLAYERBOT_RAISEORDERRULES_H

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
}  // namespace RaiseOrderRules

#endif
