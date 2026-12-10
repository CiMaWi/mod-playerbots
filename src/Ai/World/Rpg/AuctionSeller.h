/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONSELLER_H
#define _PLAYERBOT_AUCTIONSELLER_H

#include <algorithm>
#include <cstdint>

#include "AuctionBuyList.h"
#include "AuctionConfig.h"
#include "AuctionImperfect.h"
#include "AuctionIndexRules.h"
#include "AuctionPricing.h"

class Player;
class PlayerbotAI;

// The seller's side of a listing (auction house AH11c): what the rules read of a bot, built one way for the server
// (AuctionSeller.cpp) and the market simulation (tests/AuctionMarketSim.h), which fill the same plain struct
namespace AuctionRules
{
// A bot as the seller's chances read it: its id in the draws, its traits in [-1, 1] (GoalModel.h weights) and its need
// of gold now (PlannerUpkeep.cpp CopperWeightOf)
struct SellerFacts
{
    std::uint64_t drawId{0};
    double greed{0.0};
    double patience{0.0};
    double thrift{0.0};
    double thoroughness{0.0};
    CopperWeight weight;
};

// A choice's key in the draws: one per bot, second, item and side, so a listing and a visit's buy step draw once each
// and the next visit anew
inline std::uint64_t ChoiceKey(std::int64_t now, std::uint32_t item, DrawSide side)
{
    return (static_cast<std::uint64_t>(std::max<std::int64_t>(now, 0)) << 33) |
           (static_cast<std::uint64_t>(side) << 32) | item;
}

// The factor on a bot's belief: with the estimate (AH26) its error on the item, kept for a period and sized by the
// item's record; else the belief draw per visit
inline double BeliefDraw(std::uint64_t drawId, double greed, std::int64_t now, std::uint32_t item,
                         AuctionIndex::Record const& itemRecord, DrawSide side, AuctionConfig const& config)
{
    if (config.Imperfect.Estimate)
        return EstimateFactor(drawId, item, now, ChoiceKey(now, item, side), itemRecord, greed, side);
    return BeliefFactor(config.DrawPercent, drawId, ChoiceKey(now, item, side), greed, side);
}

// The factor on a seller's belief of a lot: with the estimate, an item with neither a typical price nor a cost to make
// (a crafter's own product keeps its marked-up cost, AH.17) asks a made-up price (AH14b); else BeliefDraw's
inline double SellerDraw(std::uint64_t drawId, double greed, std::int64_t now, std::uint32_t item, AskInput const& in,
                         AuctionConfig const& config)
{
    if (config.Imperfect.Estimate && !in.typical.unitPrice && !in.costToMake)
        return MadeUpFactor(drawId, item, now, ChoiceKey(now, item, DrawSide::Seller), greed);
    return BeliefDraw(drawId, greed, now, item, in.itemRecord, DrawSide::Seller, config);
}

// The expected price a bot reads of the house: the typical price, with the memories (AH26) its blend of the long and
// the short memory
inline AuctionIndex::TypicalPrice ExpectedOf(std::uint64_t drawId, AuctionIndex::Evidence const& evidence,
                                             AuctionConfig const& config)
{
    if (!config.Imperfect.Memories)
        return evidence.typical;
    return ExpectedPrice(evidence.typical, evidence.recent, RecentWeight(drawId));
}

// What the seller's chances (AH27) read of the bot for a listing of the item now: its traits, its need of gold and its
// two memories of the item; the listing's choice drawn once per bot, second and item
inline Seller SellerOf(SellerFacts const& bot, AuctionIndex::Evidence const& evidence, std::uint32_t item,
                       std::int64_t now)
{
    Seller seller;
    seller.bot = bot.drawId;
    seller.listing = ChoiceKey(now, item, DrawSide::Seller);
    seller.patience = bot.patience;
    seller.thrift = bot.thrift;
    seller.thoroughness = bot.thoroughness;
    seller.weight = bot.weight;
    seller.longPrice = evidence.typical.unitPrice;
    seller.shortPrice = evidence.recent.unitPrice;
    return seller;
}
}  // namespace AuctionRules

namespace AuctionSeller
{
// A live bot's id in the draws: its guid's counter, so its habits last across restarts
std::uint64_t DrawIdOf(Player const* bot);
// The bot's map thread: the live bot's facts
AuctionRules::SellerFacts FactsOf(PlayerbotAI* botAI);
}  // namespace AuctionSeller

#endif
