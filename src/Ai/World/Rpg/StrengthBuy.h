/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STRENGTHBUY_H
#define _PLAYERBOT_STRENGTHBUY_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <string_view>
#include <vector>

#include "AuctionIndexRules.h"

// The buy trip's pure rules (strength SG7, PLAN 3.4, SG.8): the typical price Choose reads for gear, the order the
// trip's gear lines buy in and the words of its end. Nothing here reads the game
namespace Strength
{
constexpr std::uint32_t ITEM_CLASS_WEAPON_CODE = 2;  // ItemClass (SharedDefines.h): weapons
constexpr std::uint32_t ITEM_CLASS_ARMOR_CODE = 4;   // armour
constexpr std::uint32_t QUALITY_UNCOMMON_CODE = 2;   // ItemQualities: a green piece

// The middle price, the lower of the two middles for an even count; 0 for none
inline std::uint32_t MedianPrice(std::vector<std::uint32_t> prices)
{
    if (prices.empty())
        return 0;

    std::size_t const middle = (prices.size() - 1) / 2;
    std::nth_element(prices.begin(), prices.begin() + static_cast<std::ptrdiff_t>(middle), prices.end());
    return prices[middle];
}

// A typical upgrade's price (PLAN 3.4: "the typical price of a green piece of the lagging slot's kind for the bot's
// level, from the market's view"): the median typical unit price of the market's green weapons and armour whose kind
// is the bot's level band (AuctionIndex::KindOf by required level). The index's kinds hold no slot, so the band stands
// for the slot's kind. 0 when the market knows none: gear then has no remedy. Any thread over an immutable snapshot's
// items (AuctionIndex::Snapshot::items); O(items), asked at a checkpoint with gear far behind and at the trip's start
template <typename Items>
std::uint32_t TypicalGearPrice(Items const& items, std::uint32_t level)
{
    AuctionIndex::KindKey const weapon = AuctionIndex::KindOf(ITEM_CLASS_WEAPON_CODE, QUALITY_UNCOMMON_CODE, level, 0);
    AuctionIndex::KindKey const armour = AuctionIndex::KindOf(ITEM_CLASS_ARMOR_CODE, QUALITY_UNCOMMON_CODE, level, 0);
    std::vector<std::uint32_t> prices;
    for (auto const& [item, entry] : items)
        if ((entry.kind == weapon || entry.kind == armour) && entry.typical.unitPrice)
            prices.push_back(entry.typical.unitPrice);

    return MedianPrice(std::move(prices));
}

// The strength trip's gear lines in buying order (PLAN 3.4): given each line's slot lag in levels, the indexes of the
// lines whose slot is behind (lag above 0), the one that lags most first; equal lags keep the lines' order
inline std::vector<std::size_t> BehindFirst(std::vector<float> const& lags)
{
    std::vector<std::size_t> order;
    for (std::size_t i = 0; i < lags.size(); ++i)
        if (lags[i] > 0.0f)
            order.push_back(i);

    std::stable_sort(order.begin(), order.end(), [&lags](std::size_t a, std::size_t b) { return lags[a] > lags[b]; });
    return order;
}

// One gear purchase per visit (gear WG.10), except on the strength trip, which buys for every slot behind while the
// purse lasts (SG.8; the purse is read at every line)
inline bool GearCapped(bool gearTaken, bool strengthTrip) { return gearTaken && !strengthTrip; }

// How a buy trip ended (the strength row at its end): the gear step reached with a purchase, reached without one,
// or never reached (the walk failed, another goal replaced it)
enum class BuyEnd : std::uint8_t
{
    Bought,
    NoOffer,
    Ended
};

inline BuyEnd BuyEndOf(bool reached, std::uint32_t purchases)
{
    return !reached ? BuyEnd::Ended : purchases ? BuyEnd::Bought : BuyEnd::NoOffer;
}

inline std::string_view BuyEndWord(BuyEnd end)
{
    switch (end)
    {
        case BuyEnd::Bought:
            return "bought";
        case BuyEnd::NoOffer:
            return "no_offer";
        case BuyEnd::Ended:
            return "ended";
    }

    return "ended";
}
}  // namespace Strength

#endif
