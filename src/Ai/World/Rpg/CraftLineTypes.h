/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CRAFTLINETYPES_H
#define _PLAYERBOT_CRAFTLINETYPES_H

#include <algorithm>
#include <cstdint>
#include <vector>

// The types of a lagging line's town run that both its rules (ErrandRules.h) and the bot's memory (BankMailState.h)
// hold
namespace WorldTravel
{
// Economy EC15a (EC.12): a reagent of a lagging line's next craft and where a town run gets its units: the bags, the
// bank, the mail, the house within the buy line's ceiling, a supply vendor (Materials::Kind::Bought)
struct CraftReagent
{
    uint32_t Item = 0;
    uint32_t PerCast = 0;
    uint32_t Bags = 0;
    uint32_t Bank = 0;          // the run withdraws them before the craft
    uint32_t Mail = 0;          // waiting in the mail: taken before the craft
    uint32_t HouseUnits = 0;    // listed within the buy line's ceiling
    uint32_t HouseCopper = 0;   // a listed unit's price, at most that ceiling
    uint32_t VendorCopper = 0;  // a supply vendor's price a unit; 0 = no vendor sells it
};

// Economy ED5c: the units a town run needs of a reagent for its casts. The plan counts this number, the visit buys it
// and the claim keeps it from the sale
inline uint32_t RunUnits(uint32_t casts, uint32_t perCast)
{
    return static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(casts) * perCast, UINT32_MAX));
}

// Economy ED5a: a town run that makes a part of the path's next craft; For 0 = it makes the next craft itself
struct CraftPart
{
    uint32_t For = 0;    // the next craft's recipe
    uint32_t Item = 0;   // the part
    uint32_t Units = 0;  // the units the next craft's casts want: claimed from the sale (KeptPart)
};

// Economy EC61: the line a town run that made nothing was planned from; Recipe 0 = none
struct CraftTried
{
    uint32_t Recipe = 0;
    uint32_t Skill = 0;
    bool Known = false;
    bool Carried = false;
    bool BagsFull = false;  // the run ended bags_full: more free slots lift it
    uint32_t FreeSlots = 0;
    std::vector<CraftReagent> Reagents{};
};
}  // namespace WorldTravel

#endif
