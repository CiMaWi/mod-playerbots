/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BUYPRICERULES_H
#define _PLAYERBOT_BUYPRICERULES_H

#include <cmath>
#include <cstdint>

// The gold a vendor's offer charges (content treadmill WCT4), the core's VendorItem::IsGoldRequired: an offer with an
// extended cost (honor, arena points, token items) charges the item's buy price only when the item's flag asks for
// gold too. Tokens are never priced in gold. Player-free for the selftest (tests/buy-price-rules-selftest.cpp)
namespace BuyPriceRules
{
// The copper the offer charges: the buy price scaled by the reputation discount, rounded down as the core does
inline std::uint32_t GoldCharged(std::uint32_t buyPrice, float reputationDiscount, bool hasExtendedCost,
                                 bool flagAsksGold)
{
    bool const goldRequired = flagAsksGold || !hasExtendedCost;
    if (!goldRequired || buyPrice == 0)
        return 0;

    return static_cast<std::uint32_t>(std::floor(static_cast<float>(buyPrice) * reputationDiscount));
}

// Who spends honor and arena points (loadouts WLO6b): for a bot that keeps its possessions only its PvP purchase
// (Loadout::QueuePurchase), so its automatic shop refuses an offer that costs either; it would spend what the queued
// pick needs and wear PvP gear as PvE gear. Token items and the rating stay the core's test; a named buy command is
// not the shop and is not asked
inline bool ShopMaySpend(bool keeperShop, std::uint32_t honor, std::uint32_t arenaPoints)
{
    return !keeperShop || (honor == 0 && arenaPoints == 0);
}
}  // namespace BuyPriceRules

#endif
