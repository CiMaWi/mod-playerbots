/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONMARKETSHORT_H
#define _PLAYERBOT_AUCTIONMARKETSHORT_H

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "AuctionMarketSim.h"
#include "AuctionMarketStates.h"
#include "AuctionMarketUses.h"

// Economy EC53 (EC.21) in the market simulation: the markets that show what it does to a price that every seller sees
// what buyers asked for and did not get (--preset short-goods), each with the rule off and on. The sellers are the
// server's (LiveAuctionConfig, the live clock and deposit); every other number is an assumption [E]
namespace MarketStates
{
// [E] The material's sellers think it worth a little more than a vendor pays, as Copper Ore stood at 6 copper over a
// vendor's 5 while 200 bots found none
constexpr double SHORT_SELLER_REFERENCE = 0.3;

enum class ShortKind : std::uint8_t
{
    ShortFlush,  // half of what buyers use comes by; they have gold
    ShortPoor,   // the same, their gold at their reserve
    Ample,       // twice what they use comes by
    Flooded,     // short until a flood of the material at SHOCK_HOUR
    Path,        // short; crafters buy the material for a product they sell, and professions for their path
    Unasked,     // the same goods come by and nobody wants one
    Elixirs      // EC59a's: elixirs only a player makes
};
constexpr std::size_t SHORT_KINDS = 7;

struct ShortMarket
{
    ShortKind kind{ShortKind::ShortFlush};
    std::string name;
    std::string what;
    std::vector<std::uint32_t> goods;  // the goods the print and the stop condition read
    std::uint8_t buyerBand{BUYER_BAND};
};

inline std::vector<ShortMarket> ShortMarkets()
{
    std::vector<std::uint32_t> const invented = {MATERIAL, USE_ITEM, GEAR_ITEM};
    return {{ShortKind::ShortFlush, "short, rich buyers", "half of what 20 rich buyers use comes by", invented},
            {ShortKind::ShortPoor, "short, poor buyers", "half of what 20 poor buyers use comes by", invented},
            {ShortKind::Ample, "ample", "twice what 20 rich buyers use comes by", invented},
            {ShortKind::Flooded,
             "short, then a flood",
             "as the first, and a week's use of the material comes at once after 7 days",
             {MATERIAL}},
            {ShortKind::Path,
             "path material",
             "half comes by; 2 crafters buy the material for a product the buyers use, 2 professions for their path",
             {MATERIAL, SALE_PRODUCT}},
            {ShortKind::Unasked, "nobody asks", "the goods of the first come by and no bot wants one", invented},
            {ShortKind::Elixirs,
             "elixirs",
             "EC59a's 20 warriors and 2 alchemists with herbs",
             {LOW_BATTLE_ELIXIR, LOW_GUARDIAN_ELIXIR, HIGH_GUARDIAN_ELIXIR},
             LOW_BUYER_BAND}};
}

// What the invented markets need of the fixtures: the elixirs' goods and the two recipe indexes
struct ShortSources
{
    std::vector<UseGood> uses;
    std::vector<MarketSim::Goods> goods;
    std::shared_ptr<Recipes::RecipeIndex const> index;
    std::shared_ptr<Recipes::RecipeIndex const> productIndex;  // ProductDump's
};

inline MarketSim::Market ShortGoodsMarket(ShortKind kind, ShortSources const& sources, double clockRate,
                                          std::uint32_t seed, bool seesAsks, double hours = RUN_HOURS)
{
    Params params;
    params.supply = kind == ShortKind::Ample ? Supply::Glut : Supply::Scarce;
    params.wealth = kind == ShortKind::ShortPoor ? Wealth::Poor : Wealth::Flush;
    params.shock = kind == ShortKind::Flooded ? ShockKind::Flood : ShockKind::None;
    params.buyers = kind == ShortKind::Path ? BUYER_PROFESSION : 0;
    params.clockRate = clockRate;
    params.hours = hours;
    AuctionConfig const live = LiveAuctionConfig();
    params.arm.bidByWorth = live.BidByWorth;
    params.arm.drawPercent = live.DrawPercent;
    params.arm.imperfect = live.Imperfect;
    params.arm.nominalChance = live.Imperfect.NominalStart;
    params.arm.depositRate = clockRate;
    params.arm.sellerReference = SHORT_SELLER_REFERENCE;

    MarketSim::Market market;
    if (kind == ShortKind::Elixirs)
        market = CraftedUseMarket(sources.uses, sources.goods, sources.index, clockRate, seed, true);
    else if (kind == ShortKind::Path)
        market = SaleInputMarket(params, sources.productIndex, seed, true);
    else
        market = StateMarket(params, seed);
    market.hours = hours;
    if (kind == ShortKind::Unasked)
        for (MarketSim::BotSetup& bot : market.bots)
            bot.renewals.clear();
    market.sellersSeeAsks = seesAsks;
    if (seesAsks)
        if (auto const crafter = std::dynamic_pointer_cast<SaleCrafter>(market.crafts))
            crafter->SeeAsks();
    return market;
}
}  // namespace MarketStates

#endif
