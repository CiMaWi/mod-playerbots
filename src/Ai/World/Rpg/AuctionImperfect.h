/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONIMPERFECT_H
#define _PLAYERBOT_AUCTIONIMPERFECT_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "AuctionBuyList.h"
#include "AuctionIndexRules.h"
#include "AuctionMemory.h"
#include "AuctionPricing.h"

// The imperfect actors of the market (AH.32): every choice a chance by state and bot, every estimate a bot's own,
// each behind a switch of AuctionImperfection. The market simulation and the server (AuctionSeller.h, from AH11c) read
// the same functions. Draws come from AuctionRules::DrawUnit with a salt per purpose, so no two
// chances of one bot are the same draw: keyed by bot, item and slow period an estimate, by bot and listing or visit a
// choice, by bot alone a habit
namespace AuctionRules
{
constexpr double ESTIMATE_NARROW = 0.05;  // [E] the error's size on an item that sells often
constexpr double ESTIMATE_WIDE = 0.30;    // [E] the error's size on an item the house never saw sell
constexpr std::int64_t ESTIMATE_PERIOD_SECONDS = 3 * 24 * 3600;  // [E] how long an error stays: a few game days
constexpr double ESTIMATE_VISIT_SHARE = 0.1;                     // [E] the visit's part of the error
constexpr double MADE_UP_LEAST = 0.5;  // [E] the least factor of a made-up price on the reference value
constexpr double MADE_UP_MOST = 2.0;   // [E] the most

constexpr std::uint64_t SALT_ESTIMATE = 0xA5E7000000000000ull;
constexpr std::uint64_t SALT_ESTIMATE_PHASE = 0x3C91000000000000ull;
constexpr std::uint64_t SALT_MEMORY_WEIGHT = 0x7D2B000000000000ull;

// The error's size from the item's record: narrow where many lots sold lately, wide where few did
inline double EstimateSize(AuctionIndex::Record const& item)
{
    return ESTIMATE_NARROW + (ESTIMATE_WIDE - ESTIMATE_NARROW) * UnprovenShare(item);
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

// A bot's draw on an item in [-1, 1]: the lasting error, a small part of it the visit's, and the greed trait's part
// as in BeliefFactor
inline double EstimateDraw(std::uint64_t bot, std::uint32_t item, std::int64_t now, std::uint64_t visit, double greed,
                           DrawSide side)
{
    double const error =
        (1.0 - ESTIMATE_VISIT_SHARE) * EstimateUnit(bot, item, now) + ESTIMATE_VISIT_SHARE * DrawUnit(bot, visit);
    double const trait = std::clamp(greed, -1.0, 1.0) * (side == DrawSide::Seller ? 1.0 : -1.0);
    return (1.0 - DRAW_TRAIT_SHARE) * error + DRAW_TRAIT_SHARE * trait;
}

// The estimate's factor on a bot's expected price (a seller) or its worth (a buyer), in place of BeliefFactor's draw
// (R11: on the belief, never on a floor): 1 + the record's size x the draw. Neutral in the mean over bots
inline double EstimateFactor(std::uint64_t bot, std::uint32_t item, std::int64_t now, std::uint64_t visit,
                             AuctionIndex::Record const& record, double greed, DrawSide side)
{
    return std::max(0.0, 1.0 + EstimateSize(record) * EstimateDraw(bot, item, now, visit, greed, side));
}

// The factor of a seller's made-up price (AH14b), for an item with neither a sale nor a standing price: the same draw,
// even in the logarithm between MADE_UP_LEAST and MADE_UP_MOST, so the median at the reference value
inline double MadeUpFactor(std::uint64_t bot, std::uint32_t item, std::int64_t now, std::uint64_t visit, double greed)
{
    double const draw = EstimateDraw(bot, item, now, visit, greed, DrawSide::Seller);
    return std::sqrt(MADE_UP_LEAST * MADE_UP_MOST) * std::pow(MADE_UP_MOST / MADE_UP_LEAST, draw / 2.0);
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
constexpr double RESERVE_HALF_SALES = 2.0;   // [E] lots sold while a listing runs at which its reserve may lie halfway
                                             // from the expected price down to the floor
constexpr double LENGTH_STEP = 0.5;  // [E] the chance of a length a step from the state's: shorter by full impatience,
                                     // as much again by a full need of gold; longer by full patience, as much again by
                                     // a full purse

constexpr std::uint64_t SALT_CHOICE = 0x51C4000000000000ull;
constexpr std::uint64_t SALT_SPECULATE = 0x9B3E000000000000ull;
constexpr std::uint64_t SALT_DEPTH = 0x2F68000000000000ull;
constexpr std::uint64_t SALT_DEPTH_SIZE = 0xE41D000000000000ull;
constexpr std::uint64_t SALT_LOOK = 0x6A05000000000000ull;
constexpr std::uint64_t SALT_NON_READER = 0xC7B2000000000000ull;
constexpr std::uint64_t SALT_RESERVE = 0x4E8A000000000000ull;
constexpr std::uint64_t SALT_MARGIN = 0xB317000000000000ull;
constexpr std::uint64_t SALT_LENGTH = 0x1D9C000000000000ull;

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

// The seller's price drawn: undercut, join or above, the habits, the non-readers, speculation
inline bool PriceChances(AuctionImperfection const& on)
{
    return on.Undercut || on.Habits || on.NonReaders || on.Speculation;
}

// Any of the seller's chances: its price or its terms (the reserve, the margin, the length)
inline bool SellerChances(AuctionImperfection const& on)
{
    return PriceChances(on) || on.Reserve || on.Margin || on.Length;
}

// A draw in [0, 1)
inline double DrawShare(std::uint64_t bot, std::uint64_t key) { return (DrawUnit(bot, key) + 1.0) / 2.0; }

// A trait in [-1, 1] as a share in [0, 1], 0.5 neutral
inline double TraitShare(double trait) { return (std::clamp(trait, -1.0, 1.0) + 1.0) / 2.0; }

// Money sense in [0, 1]: thrift and thoroughness
inline double MoneySense(double thrift, double thoroughness)
{
    return TraitShare((std::clamp(thrift, -1.0, 1.0) + std::clamp(thoroughness, -1.0, 1.0)) / 2.0);
}

inline double MoneySense(Seller const& seller) { return MoneySense(seller.thrift, seller.thoroughness); }

// The need of gold in [-1, 1] from the need factor over the neutral exchange (1 at the reserve): for a bot short of
// gold the factor's part above the neutral, for a flush one minus its part under it; 0 unknown
inline double GoldNeed(CopperWeight weight)
{
    double const share = ShareOf(weight);
    if (!(share > 0.0))
        return 0.0;
    return share >= 1.0 ? 1.0 - 1.0 / share : share - 1.0;
}

// The need of gold that hurries a seller, in [0, 1]. Where its lot sells in time at its belief (`sells`), a patient
// bot or one with money sense waits though short of gold: its calm discounts the need (AH.32, idea 3)
inline double HurryingNeed(Seller const& seller, bool sells)
{
    double const calm =
        sells ? std::max({std::clamp(seller.patience, 0.0, 1.0), 2.0 * MoneySense(seller) - 1.0, 0.0}) : 0.0;
    return std::max(GoldNeed(seller.weight), 0.0) * (1.0 - calm);
}

// The chance to undercut: the share of the lots ahead at the belief that do not sell in time, impatience and the
// hurrying need of gold raise it. Where the lot sells in time at its belief, money sense lowers it
inline double UndercutChance(double stock, bool sells, Seller const& seller)
{
    double const restraint = sells ? UNDERCUT_SENSE * MoneySense(seller) : 0.0;
    double const chance = UNDERCUT_STOCK * std::clamp(stock, 0.0, 1.0) +
                          UNDERCUT_HURRY * (TraitShare(-seller.patience) + HurryingNeed(seller, sells)) - restraint;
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

// ---- the seller's terms as chances (AH27b, AH.32) ----
// The margin between a listing's start bid and its buyout, drawn per listing: up to twice the step by which the rule
// raises an empty shelf's buyout over the belief, so the rule's step in the mean
inline double MarginShare(Seller const& seller, AuctionConfig const& config)
{
    double const step = static_cast<double>(std::min<std::uint32_t>(config.RelistStepPercent, 100)) / 100.0;
    return 2.0 * step * DrawShare(seller.bot, SALT_MARGIN ^ seller.listing);
}

// A price raised by a margin, at most the largest lot price
inline std::uint64_t RaisedBy(std::uint64_t price, double margin)
{
    double const lot = static_cast<double>(price) * (1.0 + std::max(margin, 0.0));
    return lot >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(lot);
}

// The start bid a margin under the buyout (rounded up, so an empty shelf's buyout raised by it gives the belief back),
// at most the belief, within the floor (`lowest`, at least 1) and the buyout. With no margin the rule's: the belief
// within the floor and the buyout
inline std::uint64_t MarginBid(std::uint64_t lowest, std::uint64_t belief, std::uint64_t buyout, double margin)
{
    auto const under =
        static_cast<std::uint64_t>(std::ceil(static_cast<double>(buyout) / (1.0 + std::max(margin, 0.0))));
    return std::min(std::max(std::min(belief, under), lowest), buyout);
}

// How fast an item sells, for the reserve, in [0, 1): the lots the house sells while the listing runs, halfway at
// RESERVE_HALF_SALES. Where it is high several bidders are likely, where it is low one or none
inline double SaleSpeed(double sales)
{
    double const lots = std::max(sales, 0.0);
    return lots / (lots + RESERVE_HALF_SALES);
}

// The start bid as a reserve (AH.32): drawn per listing between the least price worth selling at (the floor, `lowest`)
// and the belief, never over the buyout; the faster the item sells the deeper it may lie, the slower the nearer it
// stays to the belief
inline std::uint64_t ReserveBid(std::uint64_t lowest, std::uint64_t belief, std::uint64_t buyout, double sales,
                                Seller const& seller)
{
    std::uint64_t const top = std::max(std::min(belief, buyout), lowest);
    double const depth = SaleSpeed(sales) * DrawShare(seller.bot, SALT_RESERVE ^ seller.listing);
    auto const below = static_cast<std::uint64_t>(depth * static_cast<double>(top - lowest));
    return std::min(top - below, buyout);
}

// Whether a lot at the belief sells before the view's listing ends at even odds, behind the lots at or under it
inline bool SellsAtBelief(AskInput const& in, AuctionConfig const& config, QueueView const& view)
{
    std::uint64_t const units = Units(in.count);
    std::int64_t const ahead = LotsAheadAtEvenOdds(ExpectedSales(view, in, config, view.hours), view.queue.Standing());
    return ahead >= 0 && view.queue.Ahead((view.belief + units / 2) / units) <= static_cast<std::uint64_t>(ahead);
}

// The listing's length, a chance per listing around the state's: a step shorter by impatience and the hurrying need
// of gold (`sells` at the state's length, as for the undercut), a step longer by patience and a full purse; at the
// shortest or the longest of the three the state's
inline std::uint32_t DrawnHours(Seller const& seller, std::uint32_t stateHours, bool sells)
{
    auto const at = std::find(LISTING_HOURS.begin(), LISTING_HOURS.end(), stateHours);
    if (at == LISTING_HOURS.end())
        return stateHours;
    double const draw = DrawShare(seller.bot, SALT_LENGTH ^ seller.listing);
    if (draw < LENGTH_STEP * (TraitShare(-seller.patience) + HurryingNeed(seller, sells)))
        return at == LISTING_HOURS.begin() ? stateHours : *(at - 1);
    if (draw >= 1.0 - LENGTH_STEP * (TraitShare(seller.patience) + std::max(-GoldNeed(seller.weight), 0.0)))
        return at + 1 == LISTING_HOURS.end() ? stateHours : *(at + 1);
    return stateHours;
}

// The price a seller draws before the floor is read, for the length in the view. A bot that does not read the shelf
// asks its belief; on an empty shelf the rule's step above it, or with the margin drawn that margin; else the tendency,
// a depth under the first price level past the lots that sell in time and at most the belief. From the tendency a
// speculator lists above the lowest standing price by the rise it noticed, or the listing's choice goes under the
// lowest or waits at the belief. The habits set the depth and the look. The way names the choice (AuctionWords)
struct DrawnPrice
{
    std::uint64_t ask{0};
    AuctionWords::Reason way{AuctionWords::Reason::Join};
};

inline DrawnPrice PriceAtBelief(AskInput const& in, Seller const& seller, AuctionConfig const& config,
                                QueueView const& view)
{
    using AuctionWords::Reason;
    AuctionImperfection const& on = config.Imperfect;
    bool const round = on.Habits && RoundSums(seller.bot);
    std::uint64_t const belief = view.belief;
    std::uint64_t const standing = view.queue.Standing();
    if (on.NonReaders && NonReader(seller))
        return {round ? RoundSum(belief, false) : belief, Reason::Unread};
    if (!standing)
    {
        std::uint64_t const top = on.Margin ? RaisedBy(belief, MarginShare(seller, config)) : TopAsk(belief, config);
        return {round ? RoundSum(top, false) : top, Reason::Empty};
    }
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
    Reason way = Reason::Join;
    if (on.Speculation && Speculates(seller, view.state))
    {
        double const raised = std::ceil(static_cast<double>(lowest * units) * NoticedRise(seller));
        ask = std::max(
            ask, raised >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(raised));
        way = Reason::Speculate;
    }
    else if (on.Undercut)
    {
        PriceChoice const choice = ChoosePrice(stock, sells, seller);
        if (choice == PriceChoice::Under)
        {
            ask = std::min(ask, UnderPrice(lowest, percent) * units);
            way = Reason::Undercut;
        }
        else if (choice == PriceChoice::Above)
        {
            ask = std::max(ask, belief);
            way = Reason::Above;
        }
    }
    return {round ? RoundSum(ask, ask < belief) : ask, way};
}

// The price a seller draws: at its own belief, raised by the asks left unbought (EC53) up to their price and no
// further, whatever it draws above its belief (the margin on an empty shelf, speculation, a round sum)
inline DrawnPrice DrawPrice(AskInput const& in, Seller const& seller, AuctionConfig const& config,
                            QueueView const& view)
{
    DrawnPrice raised = PriceAtBelief(in, seller, config, view);
    std::uint64_t const ownBelief = OwnBelief(in, config);
    if (view.belief <= ownBelief)
        return raised;
    QueueView before = view;
    before.belief = ownBelief;
    DrawnPrice const own = PriceAtBelief(in, seller, config, before);
    std::uint64_t const ask = RaisedByAsks(in, own.ask, raised.ask);
    if (ask == own.ask)
        return own;
    raised.ask = ask;
    return raised;
}

inline std::uint64_t DrawnAsk(AskInput const& in, Seller const& seller, AuctionConfig const& config,
                              QueueView const& view)
{
    return DrawPrice(in, seller, config, view).ask;
}

inline bool AtOrOverFloor(AskResult const& result) { return result.floor != NEVER_LISTS && result.ask >= result.floor; }

// The queue rule's terms at the view's length and the drawn price as it is. A drawn price under its floor is never
// raised to it (AH.36): behind lots that do not sell before the listing ends its chance is near zero and the floor
// at that chance far above what the item fetches, so a raised price would stand as the cheapest ask while nothing sells
inline AskResult DrawnTerms(AskInput const& in, Seller const& seller, AuctionConfig const& config,
                            QueueView const& view)
{
    DrawnPrice const drawn = DrawPrice(in, seller, config, view);
    AskResult result = QueueTerms(in, config, view, drawn.ask, view.hours);
    result.way = drawn.way;
    return result;
}

// The seller's ask: the queue rule's terms at the drawn length and price, the chance and floor at both. Where that
// does not list, the state's length; where that does not either, the rule's terms (its ask, or the lot held). So every
// listed ask is the drawn price or the rule's, no draw lists under a floor or moves one (R11), and a drawn length never
// holds a lot the state's length lists. The start bid then: the reserve, else
// the drawn margin under the buyout, else the rule's. Away from the auctioneer there is no shelf to read (R1) and with
// the switches off nothing is drawn: Ask's, so a lot is judged stock and listed by one rule; the start bid and the
// margin do not change what a listing is worth (the deposit does not read the start bid). The result names the price's
// choice (`way`, the rule's where neither drawn length lists) and the belief
inline AskResult SellerAsk(AskInput const& in, Seller const& seller, AuctionConfig const& config)
{
    AuctionImperfection const& on = config.Imperfect;
    if (!in.shelf || !SellerChances(on))
        return Ask(in, config);
    QueueView view = ViewQueue(in, config);
    std::uint32_t const stateHours = view.hours;
    if (on.Length)
        view.hours = DrawnHours(seller, stateHours, SellsAtBelief(in, config, view));
    AskResult result = DrawnTerms(in, seller, config, view);
    if (!AtOrOverFloor(result) && view.hours != stateHours)
    {
        view.hours = stateHours;
        result = DrawnTerms(in, seller, config, view);
    }
    if (!AtOrOverFloor(result))
        result = Ask(in, config);
    result.belief = view.belief;
    std::uint64_t const lowest = result.floor == NEVER_LISTS ? 1 : std::max<std::uint64_t>(result.floor, 1);
    std::uint64_t const buyout = std::max<std::uint64_t>(result.ask, 1);
    if (on.Reserve)
        result.startBid =
            ReserveBid(lowest, view.belief, buyout, ExpectedSales(view, in, config, result.hours), seller);
    else if (on.Margin)
        result.startBid = MarginBid(lowest, view.belief, buyout, MarginShare(seller, config));
    return result;
}

// ---- the way back (AH28, AH.32) ----
constexpr std::int64_t FORGET_SECONDS_LEAST = 24 * 3600;  // [E] a bot lists an item it gave up on again after a day,
constexpr std::int64_t FORGET_SECONDS_MOST = 72 * 3600;   // [E] or as late as three, by bot

constexpr std::uint64_t SALT_FORGET = 0x8F51000000000000ull;

// A bot's habit: how long its unsold steps on an item last without a new one
inline std::int64_t ForgetSeconds(std::uint64_t bot)
{
    return FORGET_SECONDS_LEAST +
           static_cast<std::int64_t>(DrawShare(bot, SALT_FORGET) *
                                     static_cast<double>(FORGET_SECONDS_MOST - FORGET_SECONDS_LEAST));
}

// The steps a bot still counts on an item. Past the relist limit it gives every new lot of the item to a vendor, and
// only its own sale of the item resets the steps, so without forgetting an item all bots gave up on never returns
// (AH28's trace). The steps are forgotten once the bot's habit's time passed since the last one
inline std::uint32_t RememberedSteps(std::uint32_t steps, std::int64_t sinceLastStep, std::uint64_t bot)
{
    return sinceLastStep >= ForgetSeconds(bot) ? 0 : steps;
}

// ---- the seller's stock (AH28, AH.32) ----
constexpr double UNSOLD_VENDOR = 0.3;  // [E] the chance an unsold lot goes to a vendor: by full impatience, as much
                                       // again by a full need of gold, none by full money sense
constexpr double UNSOLD_SAME = 0.4;    // [E] the chance it is listed again without the step down: by full patience
constexpr double UNSOLD_BANK = 0.4;    // [E] the chance a holder banks it: by full money sense, while the bank has room
constexpr double HOLDER_SHARE = 0.3;   // [E] the bots that keep stock in the bank, at neutral money sense
constexpr std::size_t BANK_SLOTS = 28;  // [E] the bank slots a holder gives its stock: a bank's own slots
constexpr double HOLD_SPAN = 0.1;       // [E] the price's distance under (over) the long memory at which a holder keeps
                                        // (sells) every lot it can
constexpr double BANK_SELL_POWER = 2.0;  // [E] how a full bank's willingness grows: the filled share to this power
constexpr std::array<double, 4> LOT_SHARES = {0.2, 0.5, 1.0, 2.0};  // [E] the lot sizes of the habits, over the
                                                                    // units a good comes by in
constexpr double MARKUP_LEAST = 0.2;  // [E] a crafter's mark-up over the materials' cost, between the least
constexpr double MARKUP_MOST = 0.6;   // [E] and the most

constexpr std::uint64_t SALT_UNSOLD = 0x7A43000000000000ull;
constexpr std::uint64_t SALT_HOLDER = 0xD16E000000000000ull;
constexpr std::uint64_t SALT_BANK_KEEP = 0x35F9000000000000ull;
constexpr std::uint64_t SALT_BANK_SELL = 0x8C27000000000000ull;
constexpr std::uint64_t SALT_LOT_SIZE = 0x4B90000000000000ull;
constexpr std::uint64_t SALT_MARKUP = 0xE6D5000000000000ull;

enum class UnsoldChoice : std::uint8_t
{
    Lower,  // the rule's: listed again a step lower
    Same,   // listed again without the step down
    Bank,   // kept in the bank (a holder's)
    Vendor  // sold to a vendor at once
};
constexpr std::size_t UNSOLD_CHOICE_COUNT = 4;

// The reaction to an unsold listing (AH.32, idea 8), one draw per listing: to a vendor by impatience and the need of
// gold, held back by money sense; else listed again without the step down by patience; else to the bank by money
// sense, as far as the bank has room (`room` its free share with the lot in it; 0 no bank); else a step lower. The
// relist limit stays the bound: every unsold listing is a step of the bot's memory whatever it chose
inline UnsoldChoice ChooseUnsold(Seller const& seller, double room)
{
    double const draw = DrawShare(seller.bot, SALT_UNSOLD ^ seller.listing);
    double const vendor =
        std::clamp(UNSOLD_VENDOR * (TraitShare(-seller.patience) + std::max(GoldNeed(seller.weight), 0.0)) *
                       (1.0 - MoneySense(seller)),
                   0.0, 1.0);
    if (draw < vendor)
        return UnsoldChoice::Vendor;
    double const same = vendor + (1.0 - vendor) * UNSOLD_SAME * TraitShare(seller.patience);
    if (draw < same)
        return UnsoldChoice::Same;
    if (draw < same + (1.0 - same) * UNSOLD_BANK * MoneySense(seller) * std::clamp(room, 0.0, 1.0))
        return UnsoldChoice::Bank;
    return UnsoldChoice::Lower;
}

// The unsold steps a lot's price reads: the bot's steps less those after which it chose to list the same again
// (`kept`). The relist limit reads all of them (WithinRelistLimit)
inline std::uint32_t PricedSteps(std::uint32_t steps, std::uint32_t kept) { return steps - std::min(kept, steps); }

// The unsold steps a bot counts on an item (AH28, AH28b): `all` its memory's, none once forgotten with the way back
// (the relist limit reads them); `priced` those its price reads, less the steps it listed the same after
struct UnsoldSteps
{
    std::uint32_t all{0};
    std::uint32_t priced{0};
};

inline UnsoldSteps StepsOf(AuctionMemory::ItemMemory const& item, std::int64_t now, std::uint64_t bot,
                           AuctionImperfection const& on)
{
    UnsoldSteps steps;
    steps.all = item.expiredSteps;
    if (on.WayBack && steps.all)
        steps.all = RememberedSteps(steps.all, now - item.lastStepAt, bot);
    steps.priced = on.Unsold ? PricedSteps(steps.all, item.kept) : steps.all;
    return steps;
}

// Before an unsold step (a hold or an expiry): with the way back a forgotten item's memory starts again at the first
// step; the step's time is kept, and the steps listed the same go with the steps they counted
inline void BeforeStep(AuctionMemory::SellerMemory& memory, std::uint32_t entry, std::int64_t now, std::uint64_t bot,
                       AuctionImperfection const& on)
{
    AuctionMemory::ItemMemory const known = memory.Of(entry);
    if (on.WayBack && known.expiredSteps && !StepsOf(known, now, bot, on).all)
        memory.Forget(entry);
    AuctionMemory::ItemMemory& item = memory.Item(entry);
    item.lastStepAt = now;
    if (!item.expiredSteps)
        item.kept = 0;
}

// A made lot is worth its materials' cost to its crafter, who could have sold them: undrawn, so no listing of it lies
// under that cost and no draw moves its floor (R11)
inline std::uint64_t MadeKeepWorth(std::uint64_t materials, std::uint32_t units)
{
    double const worth = static_cast<double>(materials) * static_cast<double>(Units(units));
    return worth >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(worth);
}

// A lot made for sale has one listing past the relist limit and none after (EC52). The steps are the item's, so lots
// that end unsold together may pass the limit by more than one: what spends the listing is a listing past the limit
inline bool LastListing(AskInput const& in, std::uint32_t steps, AuctionConfig const& config)
{
    return in.madeForSale && in.paidEach && steps > config.RelistLimit && in.listedSteps <= config.RelistLimit;
}

// The terms of that last listing: floor, ask and start bid the paid materials, at the state's length. The mark-up, the
// asks' price, the belief's steps and draw and the seller's chances all leave it. It lists only where listing beats
// what a vendor pays, at the visit and away alike
inline AskResult LastListingTerms(AskInput const& in, AuctionConfig const& config)
{
    std::uint32_t const units = Units(in.count);
    QueueView const view = ViewQueue(in, config);
    AskResult result;
    result.state = view.state;
    result.hours = view.hours;
    result.belief = view.belief;
    result.reason = AuctionWords::Reason::Expired;
    result.ask = MadeKeepWorth(in.paidEach, units);
    result.floor = result.ask;
    result.startBid = result.ask;
    result.p =
        QueueChance(view.queue.Ahead((result.ask + units / 2) / units), ExpectedSales(view, in, config, result.hours));
    result.deposit = Deposit(in.fees, in.sellPrice, units, result.hours * SECONDS_PER_HOUR);
    result.cut = Cut(in.fees, static_cast<std::uint32_t>(result.ask));
    result.expected = ListingValue(result.p, result.ask, result.cut, result.deposit, in.vendorPayout);
    if (result.expected > static_cast<double>(in.vendorPayout))
        result.kind = AskResult::Kind::List;
    return result;
}

// The relist limit over all the unsold steps where the price read fewer: past it no lot lists (QueueTerms' hold), but
// a lot made for sale has its last listing (EC52)
inline AskResult WithinRelistLimit(AskResult result, AskInput const& in, std::uint32_t steps,
                                   AuctionConfig const& config)
{
    if (LastListing(in, steps, config))
        return LastListingTerms(in, config);
    if (result.kind == AskResult::Kind::List && steps > config.RelistLimit)
    {
        result.kind = AskResult::Kind::Hold;
        result.reason = AuctionWords::Reason::Expired;
    }
    return result;
}

// What a lot is worth as stock away from the auctioneer under the relist limit over all the unsold steps (AH.37): the
// seller's own terms at its belief with the shelf unread (R1), at the length it draws, then the state's, as SellerAsk
// orders them, so a lot the visit would list is not sent to a vendor. Nothing past the limit but a made lot's last
// listing (EC52); with the seller's chances off StockWorth's
inline std::uint32_t StockWorthWithin(AskInput const& in, Seller const& seller, std::uint32_t steps,
                                      AuctionConfig const& config)
{
    if (LastListing(in, steps, config))
        return ListedWorth(LastListingTerms(in, config));
    if (steps > config.RelistLimit)
        return 0;
    if (!SellerChances(config.Imperfect))
        return StockWorth(in, config);
    AskInput away = in;
    away.shelf = nullptr;
    QueueView view = ViewQueue(away, config);
    std::uint32_t const stateHours = view.hours;
    if (config.Imperfect.Length)
        view.hours = DrawnHours(seller, stateHours, SellsAtBelief(away, config, view));
    AskResult result = QueueTerms(away, config, view, view.belief, view.hours);
    if (!AtOrOverFloor(result) && view.hours != stateHours)
        result = QueueTerms(away, config, view, view.belief, stateHours);
    return ListedWorth(result);
}

// A bot that keeps stock in its bank (AH.32, idea 7), a habit: none without money sense, twice the share at full
inline bool Holder(Seller const& seller)
{
    return DrawShare(seller.bot, SALT_HOLDER) < 2.0 * HOLDER_SHARE * MoneySense(seller);
}

// The price now against the bot's long memory: its short memory over its long one; 1 without both
inline double PriceToMemory(Seller const& seller)
{
    if (!seller.longPrice || !seller.shortPrice)
        return 1.0;
    return static_cast<double>(seller.shortPrice) / static_cast<double>(seller.longPrice);
}

// The bank's filled share with `lots` lots in it, one slot each
inline double BankFill(std::size_t lots)
{
    return std::min(static_cast<double>(lots) / static_cast<double>(BANK_SLOTS), 1.0);
}

// The chance a holder keeps a lot in the bank instead of listing it: where the price lies under its long memory, the
// more the deeper, and the less the fuller the bank would be with it: never into the last slot, so stock never fills a
// bank
inline double KeepChance(double toMemory, std::size_t banked)
{
    double const below = std::clamp((1.0 - toMemory) / HOLD_SPAN, 0.0, 1.0);
    return below * (1.0 - BankFill(banked + 1));
}

// The chance a holder takes a banked lot out to list: where the price lies over its long memory, the more the higher;
// at any price the more willing the fuller the bank
inline double BankSellChance(double toMemory, std::size_t banked)
{
    double const above = std::clamp((toMemory - 1.0) / HOLD_SPAN, 0.0, 1.0);
    return above + (1.0 - above) * std::pow(BankFill(banked), BANK_SELL_POWER);
}

// A holder's draws per lot of a visit (the glue's listing key names the lot): keep it in the bank, take it out
inline double KeepDraw(Seller const& seller) { return DrawShare(seller.bot, SALT_BANK_KEEP ^ seller.listing); }

inline double SellDraw(Seller const& seller) { return DrawShare(seller.bot, SALT_BANK_SELL ^ seller.listing); }

inline bool KeepsInBank(Seller const& seller, std::size_t banked)
{
    return KeepDraw(seller) < KeepChance(PriceToMemory(seller), banked);
}

// A holder waits only for a price it knows: without both memories of the item there is none to wait for, and
// PriceToMemory's neutral 1 would keep a banked lot for good on an empty bank (EC29b)
inline bool KnowsPrice(Seller const& seller) { return seller.longPrice && seller.shortPrice; }

// The chance a holder takes this banked lot out to list: BankSellChance, every lot without a known price
inline double SellChance(Seller const& seller, std::size_t banked)
{
    return KnowsPrice(seller) ? BankSellChance(PriceToMemory(seller), banked) : 1.0;
}

inline bool SellsFromBank(Seller const& seller, std::size_t banked)
{
    return SellDraw(seller) < SellChance(seller, banked);
}

// The glue the server and the market simulation share (AH11f, R4); `holds` is Holder's answer (a test may force it)
// and `banked` the holder's stock lots in its bank. The unsold reaction's room (ChooseUnsold): the free share with the
// lot in it, none for a bot that holds no stock or a full bank
inline double UnsoldRoom(bool holds, std::size_t banked, bool bankFull)
{
    return holds && !bankFull ? 1.0 - BankFill(banked + 1) : 0.0;
}

// The bank has room for a stock lot: a stock lot never takes the bank's last free slot (the server's bankFull)
inline bool BankHasRoom(std::size_t freeSlots) { return freeSlots > 1; }

// A holder banks a lot it carries instead of listing it
inline bool BanksCarried(bool holds, Seller const& seller, std::size_t banked)
{
    return holds && KeepsInBank(seller, banked);
}

// A holder leaves a banked lot in the bank instead of taking it out to list
inline bool KeepsBanked(bool holds, Seller const& seller, std::size_t banked)
{
    return holds && !SellsFromBank(seller, banked);
}

// The server's listing key for a holder's draws on a stack (the simulation's names the lot's place in the visit): its
// item guid and the period, so a trip's bank stop and auction stop draw alike and a later period anew
constexpr std::int64_t HOLD_PERIOD = 3 * 3600;  // [E] seconds of game time

inline std::int64_t HoldPeriod(std::int64_t now) { return std::max<std::int64_t>(now, 0) / HOLD_PERIOD; }

inline std::uint64_t HoldKey(std::uint64_t itemGuid, std::int64_t now)
{
    return (static_cast<std::uint64_t>(HoldPeriod(now)) << 32) ^ itemGuid;
}

// A bot's habit (AH.32, idea 9): the units of its lots of a good, a share of the units the good comes by in, at least
// one. A good that comes by one at a time does not stack
inline std::uint32_t LotUnits(std::uint64_t bot, std::uint32_t item, std::uint32_t units)
{
    if (units <= 1)
        return units;
    auto const at = static_cast<std::size_t>(DrawShare(bot, SALT_LOT_SIZE ^ item) * LOT_SHARES.size());
    double const share = LOT_SHARES[std::min(at, LOT_SHARES.size() - 1)];
    return std::max<std::uint32_t>(static_cast<std::uint32_t>(std::lround(static_cast<double>(units) * share)), 1);
}

// A crafter's mark-up on a product (AH.32), a habit per crafter and product: the time to gather or buy the materials,
// to craft what it does not use and to list it, which nothing measures; no cast-time term
inline double MarkUp(std::uint64_t bot, std::uint32_t item)
{
    return MARKUP_LEAST + (MARKUP_MOST - MARKUP_LEAST) * DrawShare(bot, SALT_MARKUP ^ item);
}

// A unit's cost to its crafter: the materials' cost raised by its mark-up. The first ask's belief where the house has
// no price, and the least price the crafter makes the product for; unsold it steps down as any lot
inline std::uint64_t MarkedUpCost(std::uint64_t materials, std::uint64_t bot, std::uint32_t item)
{
    double const cost = std::ceil(static_cast<double>(materials) * (1.0 + MarkUp(bot, item)));
    return cost >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(cost);
}

// A made lot's ask (AH.17, AH.32), one shape for the server's listing, the simulation's and a path's first lot (R4):
// `materials` per unit (0: not made): what the crafter paid where it bought them, as the simulation passes it. The
// server's made lot still carries the path's valued cost (SkillPathLive RememberMade, below what was paid for a bought
// input); EC40b feeds it the paid copper. Made for sale, the mark-up raises it to the least price and the lot is worth
// its materials to the crafter; made for skill or use, the cost is a belief only and steps down past it. `askedEach`
// (EC47): where the asks buyers left unbought price the product (Market::AsksPriceEach, their median limit per unit;
// 0 none), a lot made for sale first asks that, never under its marked-up materials, and never lists under the
// materials
inline void AsMade(AskInput& in, std::uint64_t materials, bool forSale, std::uint64_t bot, std::uint32_t item,
                   AuctionImperfection const& on, std::uint64_t askedEach = 0)
{
    if (!materials)
        return;
    in.costToMake = materials;
    in.madeForSale = forSale;
    in.paidEach = forSale ? materials : 0;
    if (forSale && on.MarkUp)
    {
        in.costToMake = MarkedUpCost(materials, bot, item);
        in.keepWorth = MadeKeepWorth(materials, in.count);
    }
    if (forSale)
        in.costToMake = std::max(in.costToMake, std::min(askedEach, MAX_LOT_PRICE));
}

// ---- the buyer and the bidders (AH29, AH29b, AH.32, AH.34) ----
constexpr double WORTH_BIDDER_SHARE = 1.0 / 3.0;  // [E] the bots that bid their worth at once, at neutral patience

constexpr std::uint64_t SALT_BIDDER = 0x2C7F000000000000ull;
constexpr std::uint64_t SALT_DEMAND = 0x93D1000000000000ull;
constexpr std::uint64_t SALT_SPREAD = 0x4B1D000000000000ull;

// The buyer's spread over near-equal lots at one visit (EC24, BandPick): a draw per bot, visit and item, no stored
// state, so a line decided again after a refusal draws among the lots left as before
inline BuyInput SpreadBuyer(BuyInput buyer, std::uint64_t bot, std::uint64_t visit, std::uint32_t item)
{
    buyer.spreadPercent = SPREAD_BAND_PERCENT;
    buyer.spreadDraw = DrawShare(bot, SALT_SPREAD ^ (visit << 32) ^ item);
    return buyer;
}

// Whether a line answers price against worth (AH.34): every line but the bag for full bags, which pays up to its
// ceiling (AH.5), and the flipper's resale line, whose ceiling follows the price from below (AH.35),
// and an input to make for sale, whose ceiling is the margin's (EC40b), where the item's
// reference value lies under the line's ceiling, both as the bot estimates them (factor: the draw its worth carries,
// DrawnLine)
inline bool AnswersPrice(BuyLine const& line, std::uint64_t reference, double factor)
{
    return line.owner != LineOwner::Bag && line.owner != LineOwner::Resale && line.owner != LineOwner::SaleInput &&
           reference && static_cast<double>(reference) * std::max(factor, 0.0) < static_cast<double>(CeilingOf(line));
}

// A line's price limit per unit at one visit (AH.34), drawn evenly between the item's reference value and the line's
// ceiling, both as the bot estimates them: a lot at or under the reference value is bought as without a limit, above
// it the dearer the lot the less likely at this visit, never above the ceiling. A draw per bot, visit and item, no
// stored state; a line that does not answer price keeps its ceiling
inline std::uint64_t DemandLimit(BuyLine const& line, std::uint64_t reference, double factor, std::uint64_t bot,
                                 std::uint64_t visit)
{
    std::uint64_t const ceiling = CeilingOf(line);
    if (!AnswersPrice(line, reference, factor))
        return ceiling;
    double const low = static_cast<double>(reference) * std::max(factor, 0.0);
    double const draw = DrawShare(bot, SALT_DEMAND ^ (visit << 32) ^ line.item);
    return static_cast<std::uint64_t>(std::llround(low + (static_cast<double>(ceiling) - low) * (1.0 - draw)));
}

// One line at the auctioneer with demand: ChooseLine at the visit's limit in place of the ceiling, so a worth bidder
// bids the limit less the margin. The line's ceiling, the purse and the reserve are not drawn (R11)
inline BuyChoice ChooseDemand(AuctionIndex::CurrentOffers const& offers, BuyLine const& line, std::uint8_t houseId,
                              std::vector<std::uint32_t> const& excluded, BuyInput buyer, std::uint64_t limit)
{
    buyer.ceilingPerUnit = std::min(CeilingOf(line), limit);
    return ChooseBuy(OffersFor(offers, line, houseId, excluded), buyer);
}

// One line at the auctioneer as the server and the simulation decide it (AH11e): with demand ChooseDemand at the
// visit's limit, and a lot the line's ceiling would take but the limit does not is skipped over_limit; without demand
// ChooseLine at the ceiling
inline BuyChoice ChooseAtVisit(AuctionIndex::CurrentOffers const& offers, BuyLine const& line, std::uint8_t houseId,
                               std::vector<std::uint32_t> const& excluded, BuyInput const& buyer, std::uint64_t limit,
                               bool demand)
{
    if (!demand)
        return ChooseLine(offers, line, houseId, excluded, buyer);
    BuyChoice choice = ChooseDemand(offers, line, houseId, excluded, buyer, limit);
    if (choice.kind != BuyKind::Skip || choice.reason != AuctionWords::Reason::OverCeiling || limit >= CeilingOf(line))
        return choice;
    BuyChoice const atCeiling = ChooseLine(offers, line, houseId, excluded, buyer);
    if (atCeiling.kind != BuyKind::Skip || atCeiling.reason != AuctionWords::Reason::OverCeiling)
        choice.reason = AuctionWords::Reason::OverLimit;
    return choice;
}

enum class BidderKind : std::uint8_t
{
    LeastRaise,  // the least raise, as long as the line waits
    Worth,       // the worth less the margin, as long as the line waits
    AtEnd        // the worth less the margin, only near a listing's end
};
constexpr std::size_t BIDDER_KIND_COUNT = 3;

// A bot's kind of bidder (AH.32, idea 6), a habit: impatience bids the worth at once (a third of the bots at neutral
// patience, none at full patience); of the others, money sense raises the least and the rest wait for the end
inline BidderKind BidderOf(std::uint64_t bot, double patience, double moneySense)
{
    double const draw = DrawShare(bot, SALT_BIDDER);
    double const worth = std::clamp(2.0 * WORTH_BIDDER_SHARE * TraitShare(-patience), 0.0, 1.0);
    if (draw < worth)
        return BidderKind::Worth;
    if (draw < worth + (1.0 - worth) * std::clamp(moneySense, 0.0, 1.0))
        return BidderKind::LeastRaise;
    return BidderKind::AtEnd;
}

// The buyer of a line as its kind of bidder bids: the least raise or the worth less the margin, waiting as long as the
// line's need allows; near the end at most today's two hours
inline BuyInput BidderBuyer(BuyInput buyer, BidderKind kind, LineOwner owner, Fees const& fees,
                            AuctionConfig const& config)
{
    std::int64_t const patience = LinePatienceSeconds(owner, fees, config);
    buyer.bidByWorth = kind != BidderKind::LeastRaise;
    buyer.patienceSeconds = kind == BidderKind::AtEnd ? std::min(patience, BID_PATIENCE_SECONDS) : patience;
    return buyer;
}

// With the bidders any bid may stand for a whole listing, so the units of the lots a bot leads are on their way as
// with bids by worth (LineAfterBids)
inline BuyLine BidderLineAfterBids(BuyLine line, AuctionIndex::CurrentOffers const& offers, std::uint64_t bidder,
                                   AuctionConfig config)
{
    config.BidByWorth = config.BidByWorth || config.Imperfect.Bidders;
    return LineAfterBids(line, offers, bidder, config);
}

// The buyer of a line at a visit, the server's and the simulation's: the queue rule's, then with the bidders its kind's
inline BuyInput VisitBuyer(BuyInput buyer, BidderKind kind, LineOwner owner, Fees const& fees,
                           AuctionConfig const& config)
{
    buyer = RuleBuyer(buyer, owner, fees, config);
    return config.Imperfect.Bidders ? BidderBuyer(buyer, kind, owner, fees, config) : buyer;
}

// ---- the flipper (AH.7, AH.26, AH.35; AH22) ----
constexpr double RESALE_MARGIN = 0.1;     // [E] of the expected price: what a resale leaves beyond the cut and deposit
constexpr double FLIPPER_JITTER = 0.01;   // under one step of a trait (TraitRules::Unit): it orders equal greed only
constexpr double FLIPPER_SCORE = 1.0034;  // [E] 1 in 100 rolled bots (auction-rules-selftest CheckFlipperRules)

constexpr std::uint64_t SALT_FLIPPER = 0x5E61000000000000ull;
constexpr std::uint64_t SALT_RESALE_KINDS = 0xA9C4000000000000ull;

// Whether a bot is a flipper, a habit (AH.7: the greediest 1 in 100 bots): its greed with a jitter that orders the
// bots of equal greed, as many sit at the trait's bound
inline bool IsFlipper(std::uint64_t bot, double greed)
{
    return greed + FLIPPER_JITTER * DrawShare(bot, SALT_FLIPPER) >= FLIPPER_SCORE;
}

// A kind of commodity a flipper may know: the core's item class and subclass
struct ResaleKind
{
    std::uint32_t itemClass{0};
    std::uint32_t subClass{0};

    bool operator==(ResaleKind const&) const = default;
};

constexpr std::uint32_t ITEM_CLASS_CONSUMABLE = 0;  // the core's ItemClass
constexpr std::uint32_t ITEM_CLASS_TRADE_GOODS = 7;

// [E] The commodities: trade goods' cloth, leather, metal and stone, meat, herb, elemental and enchanting; potion,
// elixir and flask
constexpr std::array<ResaleKind, 10> RESALE_KINDS = {{{ITEM_CLASS_TRADE_GOODS, 5},
                                                      {ITEM_CLASS_TRADE_GOODS, 6},
                                                      {ITEM_CLASS_TRADE_GOODS, 7},
                                                      {ITEM_CLASS_TRADE_GOODS, 8},
                                                      {ITEM_CLASS_TRADE_GOODS, 9},
                                                      {ITEM_CLASS_TRADE_GOODS, 10},
                                                      {ITEM_CLASS_TRADE_GOODS, 12},
                                                      {ITEM_CLASS_CONSUMABLE, 1},
                                                      {ITEM_CLASS_CONSUMABLE, 2},
                                                      {ITEM_CLASS_CONSUMABLE, 3}}};
constexpr std::size_t RESALE_KINDS_KNOWN = 3;  // [E] a flipper knows a few kinds, not the whole house (AH.26)

using ResaleKindSet = std::array<ResaleKind, RESALE_KINDS_KNOWN>;

// The kinds a flipper knows, a habit: RESALE_KINDS_KNOWN of RESALE_KINDS drawn by bot, no two the same
inline ResaleKindSet ResaleKinds(std::uint64_t bot)
{
    std::array<ResaleKind, RESALE_KINDS.size()> pool = RESALE_KINDS;
    ResaleKindSet known{};
    for (std::size_t at = 0; at < known.size(); ++at)
    {
        std::size_t const left = pool.size() - at;
        auto const pick = static_cast<std::size_t>(DrawShare(bot, SALT_RESALE_KINDS ^ at) * static_cast<double>(left));
        std::swap(pool[at], pool[at + std::min(pick, left - 1)]);
        known[at] = pool[at];
    }
    return known;
}

// An item as the flipper's view reads it: its template, where its typical price comes from and whether the reference
// table values it (MayBeStock's `valued`)
struct ResaleItem
{
    std::uint32_t itemClass{0};
    std::uint32_t subClass{0};
    std::uint32_t quality{0};
    std::uint32_t inventoryType{0};
    std::uint32_t sellPrice{0};
    std::uint32_t bonding{0};
    AuctionIndex::PriceBasis basis{AuctionIndex::PriceBasis::None};
    bool valued{false};
};

// What a flipper looks at in the house: an item of a kind it knows that may be stock, whose typical price comes from
// sales (a standing price can be one seller's ask) and that it has no line of its own for this visit; the ordered
// visit's item whatever its kind
inline bool InResaleView(ResaleKindSet const& kinds, ResaleItem const& item, bool ownLine, bool ordered)
{
    if (ownLine || item.basis != AuctionIndex::PriceBasis::Sales ||
        !MayBeStock(item.itemClass, item.quality, item.inventoryType, item.sellPrice, item.bonding, item.valued))
        return false;
    return ordered || std::find(kinds.begin(), kinds.end(), ResaleKind{item.itemClass, item.subClass}) != kinds.end();
}

// A flipper's line for a lot (AH.26, AH.35): its units at the typical unit price less the cut, the deposit of a day's
// listing and the margin (ResaleCeiling); no typical price, no ceiling. Built at the visit, never away (R1)
inline BuyLine ResaleLine(BuyLine line, std::uint64_t typicalUnit, std::uint32_t sellPrice, Fees const& fees)
{
    std::uint32_t const units = Units(line.units);
    line.owner = LineOwner::Resale;
    line.ceiling = ResaleCeiling(fees, typicalUnit * units, units, sellPrice, LISTING_HOURS[1], RESALE_MARGIN);
    return line;
}
}  // namespace AuctionRules

#endif
