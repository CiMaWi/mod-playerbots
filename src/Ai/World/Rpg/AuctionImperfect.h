/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONIMPERFECT_H
#define _PLAYERBOT_AUCTIONIMPERFECT_H

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "AuctionIndexRules.h"
#include "AuctionPricing.h"

// The imperfect actors of the market (AH.32): every choice a chance by state and bot, every estimate a bot's own,
// each behind a switch of AuctionImperfection. Only the market simulation and the selftests include this header; the
// server keeps today's rule until AH11. Draws come from AuctionRules::DrawUnit with a salt per purpose, so no two
// chances of one bot are the same draw: keyed by bot, item and slow period an estimate, by bot and listing or visit a
// choice, by bot alone a habit
namespace AuctionRules
{
constexpr double ESTIMATE_NARROW = 0.05;     // [E] the error's size on an item that sells often
constexpr double ESTIMATE_WIDE = 0.30;       // [E] the error's size on an item the house never saw sell
constexpr double ESTIMATE_HALF_SALES = 4.0;  // [E] recent lots sold at which the size lies halfway between
constexpr std::int64_t ESTIMATE_PERIOD_SECONDS = 3 * 24 * 3600;  // [E] how long an error stays: a few game days
constexpr double ESTIMATE_VISIT_SHARE = 0.1;                     // [E] the visit's part of the error

constexpr std::uint64_t SALT_ESTIMATE = 0xA5E7000000000000ull;
constexpr std::uint64_t SALT_ESTIMATE_PHASE = 0x3C91000000000000ull;
constexpr std::uint64_t SALT_MEMORY_WEIGHT = 0x7D2B000000000000ull;

// The error's size from the item's record: narrow where many lots sold lately, wide where few did
inline double EstimateSize(AuctionIndex::Record const& item)
{
    double const sales = std::max(item.sales, 0.0);
    return ESTIMATE_NARROW + (ESTIMATE_WIDE - ESTIMATE_NARROW) * ESTIMATE_HALF_SALES / (ESTIMATE_HALF_SALES + sales);
}

// The estimate's period for a bot and an item; each pair's periods start at an offset of their own, so a bot's
// estimates do not all change at once, nor all bots' of one item
inline std::uint64_t EstimatePeriod(std::uint64_t bot, std::uint32_t item, std::int64_t now)
{
    double const phase = (DrawUnit(bot, SALT_ESTIMATE_PHASE ^ item) + 1.0) / 2.0;
    auto const offset = static_cast<std::int64_t>(phase * static_cast<double>(ESTIMATE_PERIOD_SECONDS));
    return static_cast<std::uint64_t>(std::max<std::int64_t>(now + offset, 0) / ESTIMATE_PERIOD_SECONDS);
}

// The lasting part of a bot's error on an item, in [-1, 1): the same within a period, new in the next
inline double EstimateUnit(std::uint64_t bot, std::uint32_t item, std::int64_t now)
{
    return DrawUnit(bot, SALT_ESTIMATE ^ (EstimatePeriod(bot, item, now) << 32) ^ item);
}

// The estimate's factor on a bot's expected price (a seller) or its worth (a buyer), in place of BeliefFactor's draw
// (R11: on the belief, never on a floor): 1 + the record's size x the lasting error, a small part of it the visit's,
// and the greed trait's part as in BeliefFactor. Neutral in the mean over bots
inline double EstimateFactor(std::uint64_t bot, std::uint32_t item, std::int64_t now, std::uint64_t visit,
                             AuctionIndex::Record const& record, double greed, DrawSide side)
{
    double const error =
        (1.0 - ESTIMATE_VISIT_SHARE) * EstimateUnit(bot, item, now) + ESTIMATE_VISIT_SHARE * DrawUnit(bot, visit);
    double const trait = std::clamp(greed, -1.0, 1.0) * (side == DrawSide::Seller ? 1.0 : -1.0);
    double const draw = (1.0 - DRAW_TRAIT_SHARE) * error + DRAW_TRAIT_SHARE * trait;
    return std::max(0.0, 1.0 + EstimateSize(record) * draw);
}

// A bot's habit: the weight it gives the short memory over the long one, in [0, 1]
inline double RecentWeight(std::uint64_t bot) { return (DrawUnit(bot, SALT_MEMORY_WEIGHT) + 1.0) / 2.0; }

// A bot's expected price from the two memories (AH.32): the long one (the typical price) and the short one (the
// recent price) blended by the bot's weight; the rest of the evidence stays the long memory's. Without a sale in the
// short window the short memory is the long one, so the blend is too
inline AuctionIndex::TypicalPrice ExpectedPrice(AuctionIndex::TypicalPrice const& typical,
                                                AuctionIndex::TypicalPrice const& recent, double recentWeight)
{
    AuctionIndex::TypicalPrice expected = typical;
    if (!typical.unitPrice || !recent.unitPrice)
        return expected;
    double const weight = std::clamp(recentWeight, 0.0, 1.0);
    expected.unitPrice = static_cast<std::uint32_t>(std::llround(
        (1.0 - weight) * static_cast<double>(typical.unitPrice) + weight * static_cast<double>(recent.unitPrice)));
    return expected;
}
}  // namespace AuctionRules

#endif
