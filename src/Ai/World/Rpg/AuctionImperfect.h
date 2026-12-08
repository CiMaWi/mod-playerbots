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

#include "AuctionBuyList.h"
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

// ---- the seller's price as chances (AH27, AH.32) ----
constexpr double UNDERCUT_STOCK = 0.6;   // [E] the chance to undercut added when no lot ahead sells in time
constexpr double UNDERCUT_HURRY = 0.25;  // [E] added by full impatience, and as much by a full need of gold
constexpr double UNDERCUT_SENSE = 0.2;   // [E] taken by full money sense where the lot sells in time at its belief
constexpr double ABOVE_WAIT = 0.3;  // [E] the chance to wait above lots that do not sell in time: by full patience,
                                    // as much again by a full purse
constexpr double DEPTH_PERCENT_LEAST = 1.0;  // [E] the few percent of a bot that undercuts by percent
constexpr double DEPTH_PERCENT_MOST = 5.0;   // [E]
constexpr double ROUND_SHARE = 0.5;          // [E] the bots that price in round sums
constexpr double NON_READER_SHARE = 0.15;    // [E] the bots that do not read the shelf at neutral thoroughness
constexpr double SPECULATE_NOTICE = 1.05;    // [E] a rise a bot notices: its short memory this far over the long one

constexpr std::uint64_t SALT_CHOICE = 0x51C4000000000000ull;
constexpr std::uint64_t SALT_SPECULATE = 0x9B3E000000000000ull;
constexpr std::uint64_t SALT_DEPTH = 0x2F68000000000000ull;
constexpr std::uint64_t SALT_DEPTH_SIZE = 0xE41D000000000000ull;
constexpr std::uint64_t SALT_LOOK = 0x6A05000000000000ull;
constexpr std::uint64_t SALT_NON_READER = 0xC7B2000000000000ull;

// What the seller's chances read of the bot: its id in the draws, the listing (one choice each), its traits in
// [-1, 1], its need of gold now and its two memories of the item's unit price
struct Seller
{
    std::uint64_t bot{0};
    std::uint64_t listing{0};
    double patience{0.0};
    double thrift{0.0};
    double thoroughness{0.0};
    CopperWeight weight;          // PlannerUpkeep.cpp CopperWeightOf at the purse now
    std::uint32_t longPrice{0};   // the typical price; 0 none
    std::uint32_t shortPrice{0};  // the recent price; 0 none
};

inline bool SellerChances(AuctionImperfection const& on)
{
    return on.Undercut || on.Habits || on.NonReaders || on.Speculation;
}

// A draw in [0, 1)
inline double DrawShare(std::uint64_t bot, std::uint64_t key) { return (DrawUnit(bot, key) + 1.0) / 2.0; }

// A trait in [-1, 1] as a share in [0, 1], 0.5 neutral
inline double TraitShare(double trait) { return (std::clamp(trait, -1.0, 1.0) + 1.0) / 2.0; }

// Money sense in [0, 1]: thrift and thoroughness
inline double MoneySense(Seller const& seller)
{
    return TraitShare((std::clamp(seller.thrift, -1.0, 1.0) + std::clamp(seller.thoroughness, -1.0, 1.0)) / 2.0);
}

// The need of gold in [-1, 1] from the need factor over the neutral exchange (1 at the reserve): for a bot short of
// gold the factor's part above the neutral, for a flush one minus its part under it; 0 unknown
inline double GoldNeed(CopperWeight weight)
{
    double const share = ShareOf(weight);
    if (!(share > 0.0))
        return 0.0;
    return share >= 1.0 ? 1.0 - 1.0 / share : share - 1.0;
}

// The chance to undercut: the share of the lots ahead at the belief that do not sell in time, impatience and a need
// of gold raise it. Where the lot sells in time at its belief, money sense lowers it, and a patient bot or one with
// money sense waits though short of gold: its calm discounts the need (AH.32, idea 3)
inline double UndercutChance(double stock, bool sells, Seller const& seller)
{
    double const sense = MoneySense(seller);
    double const calm = sells ? std::max({std::clamp(seller.patience, 0.0, 1.0), 2.0 * sense - 1.0, 0.0}) : 0.0;
    double const need = std::max(GoldNeed(seller.weight), 0.0) * (1.0 - calm);
    double const restraint = sells ? UNDERCUT_SENSE * sense : 0.0;
    double const chance = UNDERCUT_STOCK * std::clamp(stock, 0.0, 1.0) +
                          UNDERCUT_HURRY * (TraitShare(-seller.patience) + need) - restraint;
    return std::clamp(chance, 0.0, 1.0);
}

// The chance a bot that does not undercut waits above lots that do not sell in time: patience and a full purse
inline double AboveChance(Seller const& seller)
{
    return std::clamp(ABOVE_WAIT * (TraitShare(seller.patience) + std::max(-GoldNeed(seller.weight), 0.0)), 0.0, 1.0);
}

enum class PriceChoice : std::uint8_t
{
    Under,  // under the lowest standing price
    Join,   // the tendency: the highest price at which the lots ahead sell in time, at most the belief
    Above   // the belief, over lots ahead that do not sell in time
};

// The listing's choice, one draw per listing
inline PriceChoice ChoosePrice(double stock, bool sells, Seller const& seller)
{
    double const under = UndercutChance(stock, sells, seller);
    double const draw = DrawShare(seller.bot, SALT_CHOICE ^ seller.listing);
    if (draw < under)
        return PriceChoice::Under;
    if (!sells && draw < under + (1.0 - under) * AboveChance(seller))
        return PriceChoice::Above;
    return PriceChoice::Join;
}

// A bot's depth under a price, a habit: a copper a unit for about half the bots, a few percent for the rest; 0 a copper
inline double DepthPercent(std::uint64_t bot)
{
    if (DrawUnit(bot, SALT_DEPTH) < 0.0)
        return 0.0;
    return DEPTH_PERCENT_LEAST + (DEPTH_PERCENT_MOST - DEPTH_PERCENT_LEAST) * DrawShare(bot, SALT_DEPTH_SIZE);
}

// A unit price lowered by a depth: by the percent, at least a copper
inline std::uint64_t UnderPrice(std::uint64_t unitPrice, double percent)
{
    auto const cut = static_cast<std::uint64_t>(static_cast<double>(unitPrice) * std::max(percent, 0.0) / 100.0);
    return unitPrice - std::min(std::max<std::uint64_t>(cut, 1), unitPrice);
}

// A bot that prices in round sums, a habit
inline bool RoundSums(std::uint64_t bot) { return DrawShare(bot, SALT_LOOK) < ROUND_SHARE; }

// A price as a round sum: its two leading digits, the nearest, or the one at or under it for a price set under others
inline std::uint64_t RoundSum(std::uint64_t copper, bool down)
{
    std::uint64_t step = 1;
    while (copper / step >= 100)
        step *= 10;
    std::uint64_t const under = copper / step * step;
    return down || 2 * (copper - under) < step ? under : under + step;
}

// A bot that prices from its estimate without reading the shelf, a habit of a minority: none of the most thorough,
// twice the share of the least
inline bool NonReader(Seller const& seller)
{
    return DrawShare(seller.bot, SALT_NON_READER) < 2.0 * NON_READER_SHARE * (1.0 - TraitShare(seller.thoroughness));
}

// The rise of the item's price a bot notices: its short memory over its long one, from SPECULATE_NOTICE on; 1 none
inline double NoticedRise(Seller const& seller)
{
    if (!seller.longPrice || !seller.shortPrice)
        return 1.0;
    double const rise = static_cast<double>(seller.shortPrice) / static_cast<double>(seller.longPrice);
    return rise >= SPECULATE_NOTICE ? rise : 1.0;
}

// Speculation (AH.32, the user's idea): a bot with money sense that notices the price of a fast-selling good rise
// lists it above the lowest standing price; the chance per listing from none at neutral money sense to all at full
inline bool Speculates(Seller const& seller, ListingState state)
{
    if (state == ListingState::Slow || !(NoticedRise(seller) > 1.0))
        return false;
    return DrawShare(seller.bot, SALT_SPECULATE ^ seller.listing) < 2.0 * MoneySense(seller) - 1.0;
}

// The price a seller draws before the floor is read. A bot that does not read the shelf asks its belief; on an empty
// shelf the rule's step above it; else the tendency, a depth under the first price level past the lots that sell in
// time and at most the belief. From the tendency a speculator lists above the lowest standing price by the rise it
// noticed, or the listing's choice goes under the lowest or waits at the belief. The habits set the depth and the look
inline std::uint64_t DrawnAsk(AskInput const& in, Seller const& seller, AuctionConfig const& config,
                              QueueView const& view)
{
    AuctionImperfection const& on = config.Imperfect;
    bool const round = on.Habits && RoundSums(seller.bot);
    std::uint64_t const belief = view.belief;
    std::uint64_t const standing = view.queue.Standing();
    if (on.NonReaders && NonReader(seller))
        return round ? RoundSum(belief, false) : belief;
    if (!standing)
        return round ? RoundSum(TopAsk(belief, config), false) : TopAsk(belief, config);
    std::uint64_t const units = Units(in.count);
    double const percent = on.Habits ? DepthPercent(seller.bot) : 0.0;
    std::int64_t const ahead = LotsAheadAtEvenOdds(ExpectedSales(view, in, config, view.hours), standing);
    auto const cleared = static_cast<std::uint64_t>(std::max<std::int64_t>(ahead, 0));
    std::uint64_t ask = belief;
    for (auto const& [price, lots] : view.queue.levels)
        if (lots > cleared)
        {
            ask = std::min(belief, std::min(UnderPrice(price, percent), MAX_LOT_PRICE) * units);
            break;
        }
    std::uint64_t const atBelief = view.queue.Ahead((belief + units / 2) / units);
    bool const sells = ahead >= 0 && atBelief <= cleared;
    double const stock =
        atBelief > cleared ? static_cast<double>(atBelief - cleared) / static_cast<double>(atBelief) : 0.0;
    std::uint64_t const lowest = std::min(view.queue.levels.front().first, MAX_LOT_PRICE);
    if (on.Speculation && Speculates(seller, view.state))
    {
        double const raised = std::ceil(static_cast<double>(lowest * units) * NoticedRise(seller));
        ask = std::max(
            ask, raised >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(raised));
    }
    else if (on.Undercut)
    {
        PriceChoice const choice = ChoosePrice(stock, sells, seller);
        if (choice == PriceChoice::Under)
            ask = std::min(ask, UnderPrice(lowest, percent) * units);
        else if (choice == PriceChoice::Above)
            ask = std::max(ask, belief);
    }
    return round ? RoundSum(ask, ask < belief) : ask;
}

// The seller's ask: the queue rule's terms at the drawn price. A drawn price under its floor is raised to the floor
// where that lists, else the seller does as the rule does, so no draw lists under a floor or moves one (R11). Away from
// the auctioneer there is no shelf to read (R1) and with the switches off nothing is drawn: Ask's, so a lot is judged
// stock and listed by one rule
inline AskResult SellerAsk(AskInput const& in, Seller const& seller, AuctionConfig const& config)
{
    if (config.ListingRule != AuctionListingRule::Queue || !in.shelf || !SellerChances(config.Imperfect))
        return Ask(in, config);
    QueueView const view = ViewQueue(in, config);
    AskResult const drawn = QueueTerms(in, config, view, DrawnAsk(in, seller, config, view), view.hours);
    if (drawn.floor != NEVER_LISTS && drawn.ask >= drawn.floor)
        return drawn;
    if (drawn.floor != NEVER_LISTS)
    {
        AskResult const raised = QueueTerms(in, config, view, drawn.floor, view.hours);
        if (raised.floor != NEVER_LISTS && raised.ask >= raised.floor)
            return raised;
    }
    return QueueAsk(in, config);
}
}  // namespace AuctionRules

#endif
