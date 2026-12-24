/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONPRICING_H
#define _PLAYERBOT_AUCTIONPRICING_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

#include "AuctionConfig.h"
#include "AuctionIndexRules.h"
#include "AuctionLineTypes.h"

// What a bot asks and what it pays at most (auction house plan WA2b, PLAN 3.4 and 3.6, WA.2, WA.5, WA.17): the fees
// as the core computes them, whether a listing beats a vendor, the ask from the evidence and the bot's own outcomes,
// the ceiling, and buyout or bid over offers ranked by what the need costs. Pure and std only: AuctionReference.cpp
// copies the houses' fee rows and the rates out once at startup; tests/auction-rules-selftest.cpp checks this code.
// The fee formulas are re-implemented from AzerothCore's AuctionHouseMgr.cpp (GetAuctionDeposit, GetAuctionCut,
// CalculateAuctionOutBid; GPL v2) in the core's operation order and binary32 arithmetic.
namespace AuctionRules
{
// ---- refusals ----
// The core's answers to a bid under the next one (AuctionHouseMgr.h, checked in AuctionVisit.cpp)
constexpr std::uint32_t ERROR_HIGHER_BID = 5;
constexpr std::uint32_t ERROR_BID_INCREMENT = 7;

// Why the core did not take a purchase, for the errors with no reason of their own (ED10b)
inline AuctionWords::Reason UnnamedRefusalOf(std::uint32_t error, bool purseShort)
{
    if (error == ERROR_HIGHER_BID || error == ERROR_BID_INCREMENT)
        return AuctionWords::Reason::Outbid;
    return purseShort ? AuctionWords::Reason::Purse : AuctionWords::Reason::Unanswered;
}

// ---- fees ----
// The houses as the core stores them (AuctionHouseId)
constexpr std::uint8_t HOUSE_ALLIANCE = 2;
constexpr std::uint8_t HOUSE_HORDE = 6;
constexpr std::uint8_t HOUSE_NEUTRAL = 7;
constexpr std::uint32_t MINIMUM_DEPOSIT = 100;  // AuctionHouseMgr.cpp AH_MINIMUM_DEPOSIT
constexpr std::uint32_t OUTBID_PERCENT = 5;
constexpr std::uint32_t SECONDS_PER_HOUR = 3600;
constexpr std::array<std::uint32_t, 3> LISTING_HOURS = {12, 24, 48};                // the durations the client offers
constexpr std::uint64_t MAX_LOT_PRICE = std::numeric_limits<std::uint32_t>::max();  // the core's bid is a uint32
constexpr std::uint64_t NEVER_LISTS = std::numeric_limits<std::uint64_t>::max();

struct FeeRow  // AuctionHouseEntry::depositPercent, cutPercent
{
    std::uint32_t depositPercent{5};
    std::uint32_t cutPercent{5};
};

struct FeeRates  // Rate.Auction.Deposit, .Cut, .Time
{
    float deposit{1.0f};
    float cut{1.0f};
    float time{1.0f};
};

struct Fees  // one house, copied out at startup
{
    FeeRow row;
    FeeRates rates;
};

// The core's CalculatePct (Util.h) on a float base; one operation per statement keeps binary32 rounding
inline float PctOf(float base, std::uint32_t percent)
{
    float const scaled = base * static_cast<float>(percent);
    return scaled / 100.0f;
}

inline std::uint32_t FloatToCopper(float value)
{
    if (!(value > 0.0f))
        return 0;
    return value >= 4294967296.0f ? std::numeric_limits<std::uint32_t>::max() : static_cast<std::uint32_t>(value);
}

// The deposit before the minimum; durationSeconds as the client sends it (hours x 3600), sellPrice per unit
inline std::uint32_t RawDeposit(Fees const& fees, std::uint32_t sellPrice, std::uint32_t count,
                                std::uint32_t durationSeconds)
{
    float const multiplier = PctOf(static_cast<float>(fees.row.depositPercent), 3);
    std::uint32_t const twelveHours = durationSeconds / 60 / 60 / 12;
    float value = multiplier * static_cast<float>(sellPrice);
    value = value * static_cast<float>(count);
    value = value / 3.0f;
    value = value * static_cast<float>(twelveHours);
    value = value * 3.0f;
    value = value * fees.rates.deposit;
    return FloatToCopper(value);
}

// GetAuctionDeposit: the minimum scales with the rate, also for an item without a sell price
inline std::uint32_t Deposit(Fees const& fees, std::uint32_t sellPrice, std::uint32_t count,
                             std::uint32_t durationSeconds)
{
    float const minimum = static_cast<float>(MINIMUM_DEPOSIT) * fees.rates.deposit;
    if (!sellPrice)
        return FloatToCopper(minimum);
    std::uint32_t const deposit = RawDeposit(fees, sellPrice, count, durationSeconds);
    if (static_cast<float>(deposit) < minimum)
        return FloatToCopper(minimum);
    return deposit;
}

// GetAuctionCut: the percentage truncated first, then the rate and a second truncation
inline std::uint32_t Cut(Fees const& fees, std::uint32_t bid)
{
    std::uint32_t const base = FloatToCopper(PctOf(static_cast<float>(bid), fees.row.cutPercent));
    float const scaled = static_cast<float>(base) * fees.rates.cut;
    return FloatToCopper(scaled);
}

// CalculateAuctionOutBid: the least raise over a bid
inline std::uint32_t OutBid(std::uint32_t bid)
{
    std::uint32_t const raise = FloatToCopper(PctOf(static_cast<float>(bid), OUTBID_PERCENT));
    return raise ? raise : 1;
}

// How long a listing really runs: the handler scales the nominal seconds by Rate.Auction.Time
inline std::uint32_t ExpirySeconds(Fees const& fees, std::uint32_t durationHours)
{
    float const nominal = static_cast<float>(durationHours * SECONDS_PER_HOUR);
    return FloatToCopper(nominal * fees.rates.time);
}

// ---- worth listing (WA.17) ----
// All amounts are for the whole lot in copper; V is what a vendor pays for the lot now (worn gear pays less)
inline double ListingValue(double p, std::uint64_t ask, std::uint64_t cut, std::uint64_t deposit, std::uint64_t vendor)
{
    double const sold = static_cast<double>(ask) - static_cast<double>(cut);
    double const expired = static_cast<double>(vendor) - static_cast<double>(deposit);
    return p * sold + (1.0 - p) * expired;
}

inline bool WorthListing(double p, std::uint64_t ask, std::uint64_t cut, std::uint64_t deposit, std::uint64_t vendor)
{
    return ListingValue(p, ask, cut, deposit, vendor) > static_cast<double>(vendor);
}

// The sale chance at which listing and the vendor are even; infinity when a sale nets no more than the vendor
inline double BreakEvenP(std::uint64_t ask, std::uint64_t cut, std::uint64_t deposit, std::uint64_t vendor)
{
    double const sold = static_cast<double>(ask) - static_cast<double>(cut);
    if (sold <= static_cast<double>(vendor))
        return std::numeric_limits<double>::infinity();
    return static_cast<double>(deposit) / (sold - static_cast<double>(vendor) + static_cast<double>(deposit));
}

constexpr double CUT_FLOAT_MARGIN = 1e-6;  // bounds the binary32 rounding of the cut from above
constexpr std::uint32_t FLOOR_SCAN = 64;   // copper the floor walks down from its safe bound

// The lowest lot ask from which every higher ask is worth listing, NEVER_LISTS when none is. The net of a sale is
// not monotone in the ask by a copper (the cut's two truncations), so the floor starts at a bound every higher ask
// meets and walks down while each ask stays worth listing
inline std::uint64_t ListFloor(Fees const& fees, double p, std::uint32_t sellPrice, std::uint32_t count,
                               std::uint64_t vendor, std::uint32_t hours)
{
    if (!(p > 0.0))
        return NEVER_LISTS;
    std::uint32_t const deposit = Deposit(fees, sellPrice, count, hours * SECONDS_PER_HOUR);
    double const share = static_cast<double>(fees.row.cutPercent) * fees.rates.cut / 100.0 * (1.0 + CUT_FLOAT_MARGIN);
    if (share >= 1.0)
        return NEVER_LISTS;
    // worth listing: p (B - cut) > p V + (1 - p) D, and cut <= B x share
    double const needed = static_cast<double>(vendor) + (1.0 - p) * static_cast<double>(deposit) / p;
    double const bound = std::floor(needed / (1.0 - share)) + 2.0;
    if (bound > static_cast<double>(MAX_LOT_PRICE))
        return NEVER_LISTS;
    auto worth = [&](std::uint64_t ask)
    { return WorthListing(p, ask, Cut(fees, static_cast<std::uint32_t>(ask)), deposit, vendor); };
    std::uint64_t floor = static_cast<std::uint64_t>(bound);
    if (!worth(floor))
        return NEVER_LISTS;
    for (std::uint32_t step = 0; step < FLOOR_SCAN && floor > 1 && worth(floor - 1); ++step)
        --floor;
    return floor;
}

// ---- the ask ----
constexpr std::uint32_t OUTCOME_STEPS_MAX = 64;  // expiries counted for the step down; more change nothing
constexpr double ESTIMATE_HALF_SALES = 4.0;      // [E] recent lots sold at which an item lies halfway to well known
constexpr double UNPROVEN_STEP = 0.40;           // [E] the step down where the house never saw the item sell

// ---- the sale chance (PLAN 3.3, AH.4, AH.42) ----
// Rates are sales (lots) per lot hour listed. An item never listed sells at the starting rate, chosen so that a listing
// of Chance.EvenHours sells at even odds
inline double StartRate(AuctionConfig const& config)
{
    return std::log(2.0) / static_cast<double>(std::max<std::uint32_t>(config.ChanceEvenHours, 1));
}

// The item's sales per listing hour, the starting rate standing in for its first Chance.ItemPriorHours: only the
// item's own record moves it (AH.42), and an item left alone drifts back to the start as its record decays
inline double ItemRate(AuctionIndex::Record const& item, AuctionConfig const& config)
{
    if (item.Empty())
        return StartRate(config);
    double const prior = static_cast<double>(std::max<std::uint32_t>(config.ChanceItemPriorHours, 1));
    return (item.sales + prior * StartRate(config)) / (item.hours + prior);
}

// The chance a listing standing `hours` (its real hours, ExpirySeconds) sells: 1 - e^(-rate x hours). Without a
// record, 1 - 2^(-hours / even hours) in exact steps: 1/2 at 24 h, 3/4 at 48 h
inline double SaleChance(AuctionIndex::Record const& item, double hours, AuctionConfig const& config)
{
    if (!(hours > 0.0))
        return 0.0;
    if (item.Empty())
        return 1.0 - std::exp2(-hours / static_cast<double>(std::max<std::uint32_t>(config.ChanceEvenHours, 1)));
    return 1.0 - std::exp(-ItemRate(item, config) * hours);
}

// The starting sale chance in nominal hours (AH30, AH.7): the even odds' hours scaled by the time rate, as the hours a
// listing of that nominal length runs (24 nominal hours run 4 at 1/6)
inline std::uint32_t NominalEvenHours(std::uint32_t evenHours, double timeRate)
{
    return static_cast<std::uint32_t>(std::max<long long>(std::llround(static_cast<double>(evenHours) * timeRate), 1));
}

// The config a house's sale chances read: its even odds at the house's time rate (the nominal start)
inline AuctionConfig AtClock(AuctionConfig config, Fees const& fees)
{
    config.ChanceEvenHours = NominalEvenHours(config.ChanceEvenHours, fees.rates.time);
    return config;
}

struct AskInput
{
    std::uint32_t count{1};
    std::uint32_t sellPrice{0};        // per unit, the template's
    std::uint64_t vendorPayout{0};     // the lot, V: what a vendor pays for it now
    std::uint64_t keepWorth{0};        // the lot, to the bot: a made lot's materials, at least its disenchant worth
    std::uint64_t disenchantWorth{0};  // the lot: what its disenchant materials bring at auction (AH14c); 0 none
    std::uint64_t reference{0};        // per unit, ItemReference::copper; 0 none
    AuctionIndex::TypicalPrice typical;
    AuctionIndex::Record itemRecord;  // the sale chance's evidence (Snapshot::EvidenceOf)
    std::uint32_t expiredSteps{0};    // the bot's expiries of this item since its last sale
    Fees fees;
    // The house's offers of the item at the auctioneer (none away, R1), the house, a crafter's cost to make a unit of a
    // product (AH.17; 0 none), whether the lot was made for sale (not for skill or use) and the draw's factor on the
    // belief
    AuctionIndex::CurrentOffers const* shelf{nullptr};
    std::uint8_t houseId{0};  // 0: the shelf's lots of every house
    std::uint64_t costToMake{0};
    bool madeForSale{false};
    std::uint64_t paidEach{0};     // a unit of a lot made for sale: the materials its crafter paid (EC52); 0 else
    std::uint32_t listedSteps{0};  // the unsold steps at the bot's latest listing of the item (EC52)
    // Economy EC53 (EC.21): what the buyers left without the item would have paid a unit, while no offer answers their
    // asks (Market::OpenAsksEach); 0 none. Only the market simulation sets it
    std::uint64_t askedEach{0};
    double beliefFactor{1.0};
    // The lot lists at its floor even where its belief lies above it (WithDisenchantOnce); only the market simulation
    bool atFloor{false};
};

// The market's state the queue rule read for a listing (AH10); None before it is read
enum class ListingState : std::uint8_t
{
    None,
    Scarce,
    Plenty,
    Slow
};

struct AskResult
{
    enum class Kind : std::uint8_t
    {
        List,
        Hold
    };
    Kind kind{Kind::Hold};
    AuctionWords::Reason reason{AuctionWords::Reason::BelowFloor};
    std::uint64_t ask{0};  // the lot's buyout; also when holding: what it would ask
    std::uint64_t floor{0};
    std::uint64_t startBid{0};
    std::uint32_t deposit{0};
    std::uint32_t cut{0};  // of the buyout
    std::uint32_t hours{0};
    double p{0.0};
    double expected{0.0};  // ListingValue at the buyout
    ListingState state{ListingState::None};
    // The seller's (AuctionRules::SellerAsk): the price's choice and the belief it read; the rule's and 0 elsewhere
    AuctionWords::Reason way{AuctionWords::Reason::Rule};
    std::uint64_t belief{0};
};

inline std::uint32_t Units(std::uint32_t count) { return std::max<std::uint32_t>(count, 1); }

inline std::uint64_t SellTotal(AskInput const& in)
{
    return static_cast<std::uint64_t>(in.sellPrice) * Units(in.count);
}

// What the lot's disenchant materials bring at auction, one unit's `worthEach` (AH14c): a floor for every seller, so
// it never lists under it (AH.45); set after AsMade, whose keep worth it raises
inline void WithDisenchant(AskInput& in, std::uint64_t worthEach)
{
    in.disenchantWorth = std::min(worthEach * Units(in.count), MAX_LOT_PRICE);
    in.keepWorth = std::max(in.keepWorth, in.disenchantWorth);
}

// The lot at the typical price, else at the reference value
inline std::uint64_t BaseAsk(AskInput const& in)
{
    std::uint64_t const unit = in.typical.unitPrice ? in.typical.unitPrice : in.reference;
    return std::min(unit * Units(in.count), MAX_LOT_PRICE);
}

// How little the house has seen an item sell, in (0, 1]: 1 never, a half at ESTIMATE_HALF_SALES recent sales
inline double UnprovenShare(AuctionIndex::Record const& item)
{
    return ESTIMATE_HALF_SALES / (ESTIMATE_HALF_SALES + std::max(item.sales, 0.0));
}

// A price nobody has proven (AH14b): an item with neither a typical price nor a cost to make (a
// crafter's own product keeps its marked-up cost, AH.17) asks a made-up price
inline bool MadeUpPrice(AskInput const& in) { return !in.typical.unitPrice && !in.costToMake; }

// The share one unsold step lowers the lot by: the configured step, growing (AH14b) towards
// UNPROVEN_STEP as the item is less proven
inline double UnsoldStep(AskInput const& in, AuctionConfig const& config)
{
    double const step = static_cast<double>(std::min<std::uint32_t>(config.RelistStepPercent, 100)) / 100.0;
    return step + (std::max(step, UNPROVEN_STEP) - step) * UnprovenShare(in.itemRecord);
}

// A lot whose floor backs its price, so the queue rule lists it at its floor where its own price lies under it: a lot
// made for sale where no lot stands ahead (AH.17), and a lot whose price lies under what its disenchant materials
// bring until an unsold step: then it gives up (AH.45). A lot set to its floor (AskInput::atFloor) always does
inline bool ListsAtFloor(AskInput const& in, std::uint64_t belief, bool standing)
{
    if (in.atFloor)
        return true;
    if (in.madeForSale)
        return !standing;
    return in.disenchantWorth > belief && !in.expiredSteps;
}

// The lot at what the asks left unbought offered (EC53): a unit's limit times the units, never rounded below it
inline std::uint64_t AskedAsk(AskInput const& in)
{
    return in.askedEach >= MAX_LOT_PRICE ? MAX_LOT_PRICE : std::min(in.askedEach * Units(in.count), MAX_LOT_PRICE);
}

// The seller's own belief of the lot's price, without the asks (AH10): the base, a crafter's cost to make standing in
// for the house's price of a product nobody sold (AH.17), an expiry lowering it by a step (UnsoldStep), times the bot's
// draw (R11: on the belief, never on a floor). No step up after a quick sale: a lot behind few others sells early in
// its listing in any market that clears, so it is no sign of a shortage; the ask rises on an empty shelf (TopAsk)
inline std::uint64_t OwnBelief(AskInput const& in, AuctionConfig const& config)
{
    AskInput evidence = in;
    if (!in.typical.unitPrice && in.costToMake)
        evidence.reference = in.costToMake;
    double stepped = static_cast<double>(BaseAsk(evidence));
    double const down = UnsoldStep(in, config);
    for (std::uint32_t n = std::min(in.expiredSteps, OUTCOME_STEPS_MAX); n; --n)
        stepped *= 1.0 - down;
    std::uint64_t const base =
        stepped >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(stepped);
    double const lot = static_cast<double>(base) * std::max(in.beliefFactor, 0.0);
    return lot >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(lot);
}

// A green's floor with one step down (economy 2 ED2a, for AH.45): WithDisenchant's whole worth, and the first time the
// lot went unsold and its belief lies under that worth, one listing at what a buyer who disenchants it pays
// (`buyerEach` a unit, SaleInputs::BuyerPays) before it gives up. A lot made for sale keeps its own rule. Set last, as
// the belief is read. Only the market simulation calls it
inline void WithDisenchantOnce(AskInput& in, AuctionConfig const& config, std::uint64_t worthEach,
                               std::uint64_t buyerEach)
{
    std::uint64_t const worth = std::min(worthEach * Units(in.count), MAX_LOT_PRICE);
    auto const under = [&in, &config, worth](std::uint32_t steps)
    {
        AskInput at = in;
        at.expiredSteps = steps;
        return OwnBelief(at, config) < worth;
    };
    in.atFloor = !in.madeForSale && buyerEach && in.expiredSteps && under(in.expiredSteps) &&
                 (in.expiredSteps == 1 || !under(in.expiredSteps - 1));
    WithDisenchant(in, in.atFloor ? buyerEach : worthEach);
}

// The belief: the seller's own, at least what the buyers left without the item would have paid (EC53), read after the
// steps and the draw. Once a lot at that price answers the asks they raise nothing and the price can fall again
inline std::uint64_t BeliefAsk(AskInput const& in, AuctionConfig const& config)
{
    return std::max(OwnBelief(in, config), AskedAsk(in));
}

// An ask the asks left unbought raised (EC53): from what the seller asks by its own belief up to what it asks by the
// raised one, never over the asks' price. A seller whose own ask lies above that keeps it
inline std::uint64_t RaisedByAsks(AskInput const& in, std::uint64_t own, std::uint64_t raised)
{
    return std::max(own, std::min(raised, AskedAsk(in)));
}

// ---- what a vendor pays and stock (WA3a, WA.17) ----
// The core's deduction for a worn item (ItemHandler.cpp HandleSellItemOpcode, GPL v2): the lost durability times the
// item level's multiplier for its subclass (a uint32 product) and the quality's factor, rounded up, at least 1
inline std::uint32_t DurabilityDeduction(std::uint32_t lost, std::uint32_t multiplier, float qualityMod)
{
    double const deduction = std::ceil(static_cast<double>(lost * multiplier) * static_cast<double>(qualityMod));
    return std::max<std::uint32_t>(static_cast<std::uint32_t>(deduction), 1);
}

// V: what a vendor pays for count units now, in the core's order: the sell price, less the deduction when the item
// lost durability; a deduction above the price pays 1 copper, an equal one 0
inline std::uint32_t VendorPayout(std::uint32_t sellPrice, std::uint32_t count, std::uint32_t lost,
                                  std::uint32_t multiplier, float qualityMod)
{
    std::uint32_t const money = sellPrice * count;  // the core's uint32
    if (!lost)
        return money;
    std::uint32_t const deduction = DurabilityDeduction(lost, multiplier, qualityMod);
    return deduction > money ? 1 : money - deduction;
}

// A listing's expected value as stock, rounded up: a lot lists only where that beats a vendor's payout (ListFloor),
// and a lot at its floor would round down to the payout; 0 when it holds
inline std::uint32_t ListedWorth(AskResult const& result)
{
    if (result.kind != AskResult::Kind::List || !(result.expected > 0.0))
        return 0;
    return static_cast<std::uint32_t>(
        std::min(std::ceil(result.expected), static_cast<double>(std::numeric_limits<std::uint32_t>::max())));
}

// ---- what a bot pays at most, buyout or bid (PLAN 3.4, 3.6, WA.5) ----
constexpr std::int64_t BID_PATIENCE_SECONDS = 2 * 3600;  // [E] a bid only on an auction that ends this soon
constexpr std::uint32_t LOT_UNITS_MAX = 1u << 20;        // keeps the ranking's cross products in 64 bits

// The ceiling of a CeilingInput (AuctionLineTypes.h): the lesser of worth and getting as copper at the bot's need
// factor, per unit. No use: 0; no way of getting it: the worth alone
inline std::uint64_t Ceiling(CeilingInput const& in)
{
    if (!(in.factor > 0.0f) || !(in.worthValue > 0.0))
        return 0;
    double const value = in.gettingValue >= 0.0 ? std::min(in.worthValue, in.gettingValue) : in.worthValue;
    double const copper = std::floor(value / static_cast<double>(in.factor));
    return copper >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(copper);
}

// One auction for a line of a need. The caller leaves out the bot's own auctions (AuctionFacts has no owner)
struct OfferInput
{
    AuctionIndex::AuctionFacts line;
    std::uint32_t unitsNeeded{1};
    std::uint64_t excessUnitWorth{0};  // a unit beyond the need: its vendor payout or keep worth
};

struct BuyInput
{
    std::uint64_t ceilingPerUnit{0};
    std::uint64_t spendable{0};  // gold above the reserve, open bids already counted as spent
    std::uint32_t openBids{0};   // the index's auctions whose bidder the bot is
    std::uint32_t openBidsMax{3};
    std::int64_t now{0};
    std::int64_t patienceSeconds{BID_PATIENCE_SECONDS};
    std::uint64_t ownGuid{0};
    bool bidByWorth{false};  // AH10's buyer (BidderBuyer): a bid of the worth less a margin, not the least raise
    // EC24 (SpreadBuyer): the band over the cheapest line cost per unit a buyout is drawn in, percent (0: the
    // cheapest), and the buyer's draw in [0, 1) that picks within it
    std::uint32_t spreadPercent{0};
    double spreadDraw{0.0};
};

enum class BuyKind : std::uint8_t
{
    Buyout,
    Bid,
    Skip
};

// reason: for a Skip why; for a Bid why not the buyout (no_offer: none); unused for a Buyout
struct BuyChoice
{
    BuyKind kind{BuyKind::Skip};
    std::uint64_t price{0};
    std::uint32_t auctionId{0};
    AuctionWords::Reason reason{AuctionWords::Reason::NoOffer};
};

inline std::uint32_t LotUnits(AuctionIndex::AuctionFacts const& line)
{
    return std::min(Units(line.count), LOT_UNITS_MAX);
}

// The units of the need a lot covers
inline std::uint32_t Covered(OfferInput const& offer)
{
    return std::min(LotUnits(offer.line), Units(offer.unitsNeeded));
}

// What a lot bought whole at price costs the line: the price less what its units beyond the need are worth
inline std::uint64_t LineCost(OfferInput const& offer, std::uint64_t price)
{
    std::uint64_t const beyond = LotUnits(offer.line) - Covered(offer);
    return price - std::min(price, beyond * offer.excessUnitWorth);
}

// The least bid the core takes now: the start bid, or the current bid plus the outbid step
inline std::uint64_t NextBid(AuctionIndex::AuctionFacts const& line)
{
    if (!line.bid)
        return std::max<std::uint32_t>(line.startBid, 1);
    std::uint64_t const raised = static_cast<std::uint64_t>(line.bid) + OutBid(line.bid);
    return std::max<std::uint64_t>(line.startBid, raised);
}

// The price an offer is ranked at: its buyout, else its next bid
inline std::uint64_t RankPrice(AuctionIndex::AuctionFacts const& line)
{
    return line.buyout ? line.buyout : NextBid(line);
}

// [E] Within the ceiling: the line cost at most the ceiling for each unit of the need the lot covers
inline bool WithinCeiling(OfferInput const& offer, std::uint64_t ceilingPerUnit, std::uint64_t price)
{
    return LineCost(offer, price) <= ceilingPerUnit * Covered(offer);
}

// a before b: less line cost per unit of the need covered, then the lower unit price, then the auction id
inline bool RankedBefore(OfferInput const& a, OfferInput const& b)
{
    std::uint64_t const costA = LineCost(a, RankPrice(a.line)) * Covered(b);
    std::uint64_t const costB = LineCost(b, RankPrice(b.line)) * Covered(a);
    if (costA != costB)
        return costA < costB;
    std::uint64_t const unitA = RankPrice(a.line) * LotUnits(b.line);
    std::uint64_t const unitB = RankPrice(b.line) * LotUnits(a.line);
    if (unitA != unitB)
        return unitA < unitB;
    return a.line.id < b.line.id;
}

// At most OFFER_LINES_MAX lines: a sort of a handful
inline std::vector<std::size_t> Rank(std::vector<OfferInput> const& offers)
{
    std::vector<std::size_t> order(offers.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::sort(order.begin(), order.end(),
              [&offers](std::size_t a, std::size_t b) { return RankedBefore(offers[a], offers[b]); });
    return order;
}

constexpr std::uint32_t BID_MARGIN_PERCENT = 5;  // [E] a bid by worth leaves one outbid step of the worth

// A bid by worth (AH10): what the lot is worth to the bot (the units of the need at the ceiling, the rest at their
// excess worth) less the margin, under the buyout; the core takes it at or above the next bid
inline std::uint64_t WorthBid(OfferInput const& offer, std::uint64_t ceilingPerUnit)
{
    std::uint64_t const beyond = LotUnits(offer.line) - Covered(offer);
    std::uint64_t const worth = ceilingPerUnit * Covered(offer) + beyond * offer.excessUnitWorth;
    std::uint64_t const bid = std::min(worth, MAX_LOT_PRICE) * (100 - BID_MARGIN_PERCENT) / 100;
    return offer.line.buyout ? std::min<std::uint64_t>(bid, offer.line.buyout - 1) : bid;
}

// One offer: its buyout when within the ceiling and in hand; else a bid when the buyout is missing, over the
// ceiling or not in hand, the auction ends within the patience, a bid slot is free, the bid is within the
// ceiling and in hand: the next bid, or by worth when at least the next. The full price must be in hand (the core
// checks it so even for a raise or a leader's buyout). A bot that leads an auction does not raise its own bid
inline BuyChoice Consider(OfferInput const& offer, BuyInput const& in)
{
    using AuctionWords::Reason;
    AuctionIndex::AuctionFacts const& line = offer.line;
    BuyChoice choice;
    choice.auctionId = line.id;
    if (line.endTime < in.now)
        return choice;
    bool budget = false;
    if (line.buyout && WithinCeiling(offer, in.ceilingPerUnit, line.buyout))
    {
        if (in.spendable >= line.buyout)
        {
            choice.kind = BuyKind::Buyout;
            choice.price = line.buyout;
            return choice;
        }
        budget = true;
    }
    std::uint64_t const next = NextBid(line);
    std::uint64_t const bid = in.bidByWorth ? WorthBid(offer, in.ceilingPerUnit) : next;
    bool const biddable = line.bidder != in.ownGuid && (!line.buyout || next < line.buyout) &&
                          line.endTime - in.now <= in.patienceSeconds;
    bool cap = false;
    if (biddable && bid >= next && WithinCeiling(offer, in.ceilingPerUnit, bid))
    {
        if (in.openBids >= in.openBidsMax)
            cap = true;
        else if (in.spendable < bid)
            budget = true;
        else
        {
            choice.kind = BuyKind::Bid;
            choice.price = bid;
            choice.reason = !line.buyout ? Reason::NoOffer : budget ? Reason::Budget : Reason::OverCeiling;
            return choice;
        }
    }
    choice.reason = budget                      ? Reason::Budget
                    : cap                       ? Reason::BidCap
                    : (line.buyout || biddable) ? Reason::OverCeiling
                                                : Reason::NoOffer;
    return choice;
}

// How near a skip came to a purchase: a skip of the market names its nearest
inline int SkipWeight(AuctionWords::Reason reason)
{
    using AuctionWords::Reason;
    return reason == Reason::Budget ? 3 : reason == Reason::BidCap ? 2 : reason == Reason::OverCeiling ? 1 : 0;
}

constexpr std::uint32_t SPREAD_BAND_PERCENT =
    15;  // [E] EC24: a buyout is drawn among the lots this much over the cheapest
constexpr std::uint32_t SPREAD_BAND_MAX = 100;  // keeps the band's cross products in 64 bits (LOT_UNITS_MAX)

// Whether an offer's line cost per unit lies within percent over the base offer's (EC24)
inline bool WithinBand(OfferInput const& base, std::uint64_t baseCost, OfferInput const& offer, std::uint64_t cost,
                       std::uint32_t percent)
{
    return cost * Covered(base) * 100 <= baseCost * Covered(offer) * (100 + std::min(percent, SPREAD_BAND_MAX));
}

// The buyout a buyer takes among near-equal lots (EC24): from the first offer in rank order it buys out (at `first`),
// the later ones it buys out too whose line cost per unit lies within the band over the first's form the band, and the
// buyer's draw picks one. Buyers who read the same offers at once so spread over them instead of all taking the
// cheapest, which the core gives to one and refuses to the others. Only buyouts are drawn: a bid and a skip stay the
// first in rank order, so a skip's nearest reason is unchanged, and a band of 0 is the cheapest
inline BuyChoice BandPick(std::vector<OfferInput> const& offers, std::vector<std::size_t> const& order,
                          std::size_t first, BuyChoice const& firstChoice, BuyInput const& in)
{
    OfferInput const& base = offers[order[first]];
    std::uint64_t const baseCost = LineCost(base, firstChoice.price);
    std::vector<BuyChoice> band{firstChoice};
    for (std::size_t at = first + 1; at < order.size(); ++at)
    {
        OfferInput const& offer = offers[order[at]];
        BuyChoice const choice = Consider(offer, in);
        if (choice.kind != BuyKind::Buyout)
            continue;
        // A buyout's rank price is its buyout, so the rank orders the later buyouts by this cost: the first out ends it
        if (!WithinBand(base, baseCost, offer, LineCost(offer, choice.price), in.spreadPercent))
            break;
        band.push_back(choice);
    }
    double const draw = std::clamp(in.spreadDraw, 0.0, 1.0);
    std::size_t const pick =
        std::min(static_cast<std::size_t>(draw * static_cast<double>(band.size())), band.size() - 1);
    return band[pick];
}

// The first offer in rank order the bot buys out or bids on, a buyout drawn within the buyer's band (BandPick); else a
// skip with the nearest reason
inline BuyChoice ChooseBuy(std::vector<OfferInput> const& offers, BuyInput const& in)
{
    BuyChoice skip;
    bool seen = false;
    std::vector<std::size_t> const order = Rank(offers);
    for (std::size_t at = 0; at < order.size(); ++at)
    {
        BuyChoice const choice = Consider(offers[order[at]], in);
        if (choice.kind == BuyKind::Buyout && in.spreadPercent)
            return BandPick(offers, order, at, choice, in);
        if (choice.kind != BuyKind::Skip)
            return choice;
        if (!seen || SkipWeight(choice.reason) > SkipWeight(skip.reason))
            skip = choice;
        seen = true;
    }
    return skip;
}

// An ask left unbought (EC39, EC.13): a skip because no offer stood or none lay within the buyer's limit (no_offer,
// over_ceiling, over_limit). A skip for lack of gold (budget) or of bid room (bid_cap) is none, and so is a flipper's
// resale line and a crafter's input to make for sale (they buy to list, for no need of their own) and a line that lost
// an offer it had chosen to the core at this visit (lostRace: the house offered it within the limit, another buyer was
// first)
inline bool IsUnmetAsk(BuyChoice const& choice, LineOwner owner, bool lostRace)
{
    using AuctionWords::Reason;
    return choice.kind == BuyKind::Skip && owner != LineOwner::Resale && owner != LineOwner::SaleInput && !lostRace &&
           (choice.reason == Reason::NoOffer || choice.reason == Reason::OverCeiling ||
            choice.reason == Reason::OverLimit);
}

// What the buyer of an unmet ask would have paid per unit, copper: the line's ceiling, at most the visit's drawn limit
// (AuctionRules::ChooseAtVisit)
inline std::uint32_t UnmetLimitEach(std::uint64_t ceilingEach, std::uint64_t limit)
{
    std::uint64_t const each = std::min(ceilingEach, limit);
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(each, std::numeric_limits<std::uint32_t>::max()));
}

// ---- the queue rule (AH10, PLAN 3.12) ----
// One rule for every item (AH.24): ask the highest price at which the lots ahead of the lot sell before the listing
// ends, at most the belief raised by a step; the start bid is the belief, never above the buyout nor below the floor.
// Buyers take the cheapest first and the oldest among equals, so a new lot stands behind every lot at or under its
// price; the house sells QueueRate lots an hour, and a lot sells before its listing ends when its chance behind them
// is at least even. The market's state sets the length: scarce (the standing lots and this one sell within the
// shortest listing) 12 h, plenty (a lone lot sells within 24 h) 24 h, slow 48 h. The floor is the listing's own, at
// its length and its chance behind the lots ahead; a lot whose price falls under it is held and pays no deposit
constexpr double EVEN_ODDS = 0.5;          // [E] a lot sells before its listing ends when it more likely does than not
constexpr double ODDS_TOLERANCE = 1e-9;    // an item without a record sells at exactly even odds in Chance.EvenHours
constexpr double DRAW_TRAIT_SHARE = 0.25;  // [E] the greed trait's part of the belief draw, the rest the visit's
constexpr std::uint64_t QUEUE_OPEN = std::numeric_limits<std::uint64_t>::max();  // every standing lot sells first
constexpr std::uint32_t ITEM_CLASS_CONTAINER = 1;                                // the core's ItemClass
constexpr std::uint32_t ITEM_CLASS_WEAPON = 2;
constexpr std::uint32_t ITEM_CLASS_ARMOR = 4;
constexpr std::uint32_t ITEM_CLASS_RECIPE = 9;

constexpr std::uint32_t QUALITY_NORMAL = 1;  // the core's ItemQualities, InventoryType and ItemBondingType
constexpr std::uint32_t INVENTORY_SHIRT = 4;
constexpr std::uint32_t INVENTORY_TABARD = 19;
constexpr std::uint32_t BONDING_ON_PICKUP = 1;

// White gear is vendor goods (AH.29): a common weapon or armour piece, shirts and tabards apart, is never auction stock
// and fetches nothing listed; the bot wears it if it is an upgrade, else a vendor buys it
constexpr bool IsWhiteGear(std::uint32_t itemClass, std::uint32_t quality, std::uint32_t inventoryType)
{
    return quality == QUALITY_NORMAL && (itemClass == ITEM_CLASS_WEAPON || itemClass == ITEM_CLASS_ARMOR) &&
           inventoryType != INVENTORY_SHIRT && inventoryType != INVENTORY_TABARD;
}

// May an item of this template be auction stock: a vendor pays for it or the reference table values it (`valued`,
// Table::Values: a made good no vendor pays for, such as a vellum; profession coverage WPC32), it is common or better,
// not bound on pickup and not white gear. Consumables are stock like any other good: the bot's own use claims its units
// first. The table leaves conjured, quest, account-bound and timed templates out, and no conjured template has a sell
// price, so a conjured item never is stock. Whether this instance is soulbound, and what else a reader excludes, stays
// with the reader
constexpr bool MayBeStock(std::uint32_t itemClass, std::uint32_t quality, std::uint32_t inventoryType,
                          std::uint32_t sellPrice, std::uint32_t bonding, bool valued)
{
    return (sellPrice > 0 || valued) && quality >= QUALITY_NORMAL && bonding != BONDING_ON_PICKUP &&
           !IsWhiteGear(itemClass, quality, inventoryType);
}

// Economy EC26: a product no bot ever lists (the negation of MayBeStock): a craft is not learned or made for the
// first-lot worth of it, a vendor's price being all it fetches
constexpr bool NeverListed(std::uint32_t itemClass, std::uint32_t quality, std::uint32_t inventoryType,
                           std::uint32_t sellPrice, std::uint32_t bonding, bool valued)
{
    return !MayBeStock(itemClass, quality, inventoryType, sellPrice, bonding, valued);
}

// Economy EC27: does a stack count for a sell trip: the item usage sells it (vendor or auction house) and a vendor pays
// for it (a vellum, sell price 0, is auction stock only and no vendor takes it)
constexpr bool VendorBuys(bool usageSells, std::uint32_t sellPrice) { return usageSells && sellPrice > 0; }

// Economy EC27: a sell trip is worth the walk past one unit counted by VendorBuys
constexpr bool SellTripWorthIt(std::uint32_t vendorCount) { return vendorCount > 1; }

// Economy EC20: the spell a recipe item teaches, by the core's convention (ItemTemplate.h,
// ITEM_SPELLTRIGGER_LEARN_SPELL_ID, checked at load by ObjectMgr): its second item spell, whose trigger is "learn"; the
// first is the learning cast (483). 0: the item teaches no spell
constexpr std::uint32_t SPELLTRIGGER_LEARN = 6;
constexpr std::uint32_t TaughtSpell(std::uint32_t secondSpell, std::uint32_t secondTrigger)
{
    return secondTrigger == SPELLTRIGGER_LEARN ? secondSpell : 0;
}

// Economy EC20: may a recipe item be auction stock, beside MayBeStock: only when a craft learns the spell it teaches
// (craftLearns: the recipe index has a recipe of it, whose item sources then hold the item, so a skill path may buy it
// at the house: SkillPathRules.h AuctionRecipeCopper, AuctionBuyList.h RecipeLines). One no craft learns, a class book
// for one, has no buyer on the world: a vendor buys it. Any other item: true
constexpr bool RecipeMayBeStock(std::uint32_t itemClass, bool craftLearns)
{
    return itemClass != ITEM_CLASS_RECIPE || craftLearns;
}

static_assert(LISTING_HOURS.size() == std::tuple_size_v<decltype(AuctionConfig::RunningSeconds)>,
              "a running time for every listing length");

// The seconds a listing of a nominal length runs: the simulation's free value for the length, else the nominal
// seconds scaled by the time rate (ExpirySeconds). The deposit follows the nominal hours either way
inline std::uint32_t ListingSeconds(Fees const& fees, AuctionConfig const& config, std::uint32_t hours)
{
    for (std::size_t index = 0; index < LISTING_HOURS.size(); ++index)
        if (LISTING_HOURS[index] == hours && config.RunningSeconds[index])
            return config.RunningSeconds[index];
    return ExpirySeconds(fees, hours);
}

inline double RunningHours(Fees const& fees, AuctionConfig const& config, std::uint32_t hours)
{
    return static_cast<double>(ListingSeconds(fees, config, hours)) / static_cast<double>(SECONDS_PER_HOUR);
}

// The lots of the item the house sells an hour: the sale rate per listed lot (ItemRate) times the lots its record saw
// standing on average, at least one (its lot hours over the record's weighed time: the half-life, half the history
// window, over ln 2). An item without a record of its own is one lot at the starting rate, so a lone lot's chance
// is SaleChance's
inline double QueueRate(AuctionIndex::Record const& item, AuctionConfig const& config)
{
    if (item.Empty())
        return StartRate(config);
    double const halfLifeHours = static_cast<double>(std::max<std::uint32_t>(config.HistoryDays, 1)) * 12.0;
    return ItemRate(item, config) * std::max(1.0, item.hours * std::log(2.0) / halfLifeHours);
}

// The chance a lot behind `ahead` lots sells before its listing ends when the house sells `expected` lots in the
// listing (Poisson): more than `ahead` sales. Behind none, 1 - e^(-expected), SaleChance's form
inline double QueueChance(std::uint64_t ahead, double expected)
{
    if (!(expected > 0.0))
        return 0.0;
    double const logExpected = std::log(expected);
    double logTerm = -expected;
    double below = 0.0;
    for (std::uint64_t k = 0; k <= ahead && below < 1.0; ++k)
    {
        if (k)
            logTerm += logExpected - std::log(static_cast<double>(k));
        below += std::exp(logTerm);
    }
    return std::clamp(1.0 - below, 0.0, 1.0);
}

// The most lots ahead, at most cap, with which a lot still sells before its listing ends at even odds; -1 when even a
// lone lot does not. O(the lesser of cap and the expected sales)
inline std::int64_t LotsAheadAtEvenOdds(double expected, std::uint64_t cap)
{
    std::int64_t ahead = -1;
    if (!(expected > 0.0))
        return ahead;
    double const logExpected = std::log(expected);
    double logTerm = -expected;
    double below = 0.0;
    for (std::uint64_t k = 0; k <= cap; ++k)
    {
        if (k)
            logTerm += logExpected - std::log(static_cast<double>(k));
        below += std::exp(logTerm);
        if (below > 1.0 - EVEN_ODDS + ODDS_TOLERANCE)
            break;
        ahead = static_cast<std::int64_t>(k);
    }
    return ahead;
}

// A lot's unit price as buyers rank it (its buyout, else its next bid), rounded half up
inline std::uint64_t LotUnitPrice(AuctionIndex::AuctionFacts const& line)
{
    std::uint64_t const units = LotUnits(line);
    return (RankPrice(line) + units / 2) / units;
}

// The lots of an item a new lot would stand behind at a house, as unit price levels, cheapest first. A snapshot lists
// only the OFFER_LINES_MAX cheapest and the lot frontier; the lots it only counts (all houses') stand ahead of every
// price from the last of the cheapest up, the cheapest they can be
struct Queue
{
    std::vector<std::pair<std::uint64_t, std::uint64_t>> levels;  // a unit price, the lots at or under it

    [[nodiscard]] std::uint64_t Standing() const { return levels.empty() ? 0 : levels.back().second; }

    [[nodiscard]] std::uint64_t Ahead(std::uint64_t unitPrice) const
    {
        std::uint64_t ahead = 0;
        for (auto const& [price, lots] : levels)
            if (price <= unitPrice)
                ahead = lots;
        return ahead;
    }

    // The highest unit price with at most `ahead` lots at or under it: a copper under the first level past them;
    // QUEUE_OPEN when every standing lot is
    [[nodiscard]] std::uint64_t Price(std::uint64_t ahead) const
    {
        for (auto const& [price, lots] : levels)
            if (lots > ahead)
                return price ? price - 1 : 0;
        return QUEUE_OPEN;
    }
};

inline Queue QueueOf(AuctionIndex::CurrentOffers const* shelf, std::uint8_t houseId)
{
    Queue queue;
    if (!shelf)
        return queue;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> lots;
    for (AuctionIndex::OfferLine const& line : shelf->cheapest)
        if (!houseId || line.houseId == houseId)
            lots.emplace_back(LotUnitPrice(line), 1);
    std::size_t const listed = shelf->cheapest.size();
    if (listed && shelf->auctions > listed)
        lots.emplace_back(LotUnitPrice(shelf->cheapest[std::min(listed, AuctionIndex::OFFER_LINES_MAX) - 1]),
                          shelf->auctions - listed);
    std::sort(lots.begin(), lots.end());
    for (auto const& [price, count] : lots)
    {
        if (!queue.levels.empty() && queue.levels.back().first == price)
            queue.levels.back().second += count;
        else
            queue.levels.emplace_back(price, queue.Standing() + count);
    }
    return queue;
}

// The state from the queue: scarce when the standing lots and this one sell within the shortest listing, plenty
// when a lone lot sells within the middle one, else slow
inline ListingState QueueState(std::uint64_t standing, double shortExpected, double middleExpected)
{
    if (LotsAheadAtEvenOdds(shortExpected, standing) >= static_cast<std::int64_t>(standing))
        return ListingState::Scarce;
    if (LotsAheadAtEvenOdds(middleExpected, 0) >= 0)
        return ListingState::Plenty;
    return ListingState::Slow;
}

// The length a state lists for: scarce the shortest, plenty the middle, slow the longest
inline std::uint32_t StateHours(ListingState state)
{
    return state == ListingState::Scarce ? LISTING_HOURS[0]
           : state == ListingState::Slow ? LISTING_HOURS[2]
                                         : LISTING_HOURS[1];
}

// The belief raised by a step (Post.RelistStepPercent): the buyout the bids under it make safe (AH.22), asked only
// where the buyers took every lot
inline std::uint64_t TopAsk(std::uint64_t belief, AuctionConfig const& config)
{
    double const step = static_cast<double>(std::min<std::uint32_t>(config.RelistStepPercent, 100)) / 100.0;
    double const lot = static_cast<double>(belief) * (1.0 + step);
    return lot >= static_cast<double>(MAX_LOT_PRICE) ? MAX_LOT_PRICE : static_cast<std::uint64_t>(lot);
}

// What the queue rule reads of a lot before it decides the ask: the lots it would stand behind, the house's sales an
// hour, the market's state, the length the state lists for and the belief
struct QueueView
{
    Queue queue;
    double rate{0.0};
    ListingState state{ListingState::None};
    std::uint32_t hours{0};
    std::uint64_t belief{0};
};

// The lots the house is expected to sell while a listing of `hours` runs
inline double ExpectedSales(QueueView const& view, AskInput const& in, AuctionConfig const& config, std::uint32_t hours)
{
    return view.rate * RunningHours(in.fees, config, hours);
}

inline QueueView ViewQueue(AskInput const& in, AuctionConfig const& config)
{
    QueueView view;
    view.queue = QueueOf(in.shelf, in.houseId);
    view.rate = QueueRate(in.itemRecord, config);
    view.state = QueueState(view.queue.Standing(), ExpectedSales(view, in, config, LISTING_HOURS[0]),
                            ExpectedSales(view, in, config, LISTING_HOURS[1]));
    view.hours = StateHours(view.state);
    view.belief = BeliefAsk(in, config);
    return view;
}

// The terms of a queue-rule listing at a decided ask and length: its chance behind the lots ahead at that price, the
// floor at that chance, deposit, cut and expected value, the start bid the belief within the floor and the ask. It
// lists unless the ask lies under the floor or the item expired more often than the relist limit
inline AskResult QueueTerms(AskInput const& in, AuctionConfig const& config, QueueView const& view, std::uint64_t ask,
                            std::uint32_t hours)
{
    std::uint32_t const units = Units(in.count);
    AskResult result;
    result.state = view.state;
    result.hours = hours;
    result.ask = std::min(ask, MAX_LOT_PRICE);
    auto const chanceAndFloor = [&]()
    {
        result.p =
            QueueChance(view.queue.Ahead((result.ask + units / 2) / units), ExpectedSales(view, in, config, hours));
        std::uint64_t const listing = ListFloor(in.fees, result.p, in.sellPrice, units, in.vendorPayout, result.hours);
        result.floor = listing == NEVER_LISTS ? NEVER_LISTS : std::max({listing, in.keepWorth, SellTotal(in)});
    };
    chanceAndFloor();
    // A lot whose floor backs its price lists at its floor (ListsAtFloor). Behind standing lots the chance is read
    // again at that price, and the lot holds where the floor at that chance lies above it (AH.36)
    if (result.floor != NEVER_LISTS && (result.ask < result.floor || in.atFloor) &&
        ListsAtFloor(in, view.belief, view.queue.Standing()))
    {
        result.ask = std::min(result.floor, MAX_LOT_PRICE);
        chanceAndFloor();
    }
    result.deposit = Deposit(in.fees, in.sellPrice, units, result.hours * SECONDS_PER_HOUR);
    result.cut = Cut(in.fees, static_cast<std::uint32_t>(result.ask));
    result.expected = ListingValue(result.p, result.ask, result.cut, result.deposit, in.vendorPayout);
    std::uint64_t const lowest = result.floor == NEVER_LISTS ? 1 : std::max<std::uint64_t>(result.floor, 1);
    result.startBid =
        std::min(std::max(std::min(view.belief, result.ask), lowest), std::max<std::uint64_t>(result.ask, 1));
    if (result.floor == NEVER_LISTS || result.ask < result.floor)
        return result;
    if (in.expiredSteps > config.RelistLimit)
    {
        result.reason = AuctionWords::Reason::Expired;
        return result;
    }
    result.kind = AskResult::Kind::List;
    result.reason = in.expiredSteps ? AuctionWords::Reason::Expired : AuctionWords::Reason::AboveVendor;
    return result;
}

// What a bot asks for a lot (PLAN 3.4, AH10's queue rule): the belief, lowered under the lots ahead that do not sell
// before the listing ends; a step above it (the start bid at it) only on an empty shelf. Lots that sell in time are no
// shortage, so they never lift the ask. Away from the auctioneer (no shelf, R1) the lot asks its belief at the length
// its sales give
inline AskResult Ask(AskInput const& in, AuctionConfig const& config)
{
    QueueView const view = ViewQueue(in, config);
    auto const askAt = [&](std::uint64_t belief)
    {
        if (!in.shelf)
            return belief;
        std::int64_t const ahead =
            LotsAheadAtEvenOdds(ExpectedSales(view, in, config, view.hours), view.queue.Standing());
        std::uint64_t const unit = view.queue.Price(static_cast<std::uint64_t>(std::max<std::int64_t>(ahead, 0)));
        if (!view.queue.Standing())
            return TopAsk(belief, config);
        return unit == QUEUE_OPEN ? belief : std::min(belief, std::min(unit, MAX_LOT_PRICE) * Units(in.count));
    };
    std::uint64_t const own = OwnBelief(in, config);
    std::uint64_t const ask = view.belief > own ? RaisedByAsks(in, askAt(own), askAt(view.belief)) : askAt(view.belief);
    return QueueTerms(in, config, view, ask, view.hours);
}

// What listing a lot as stock is worth (PLAN 3.5): Ask's expected value, rounded up, when its belief is itself worth
// listing; 0 when the belief lies below the floor, a price nothing backs, unless the floor backs it (ListsAtFloor, no
// shelf away), or when it holds
inline std::uint32_t StockWorth(AskInput const& in, AuctionConfig const& config)
{
    AskResult const result = Ask(in, config);
    std::uint64_t const belief = BeliefAsk(in, config);
    if (belief < result.floor && !ListsAtFloor(in, belief, false))
        return 0;
    return ListedWorth(result);
}

// ---- the queue rule's buyer, draw and resale (AH10) ----
// [E] How long a need waits for a bid to end: a skill's later material (path) and gear wait for any listing, the
// longest listing's running time; an item for use now and a bag for full bags wait today's two hours;
// an input to make for sale is crafted on the same visit, so it waits for no bid
inline std::int64_t LinePatienceSeconds(LineOwner owner, Fees const& fees, AuctionConfig const& config)
{
    if (owner == LineOwner::Path || owner == LineOwner::Gear)
        return ListingSeconds(fees, config, LISTING_HOURS.back());
    if (owner == LineOwner::SaleInput)
        return 0;
    return BID_PATIENCE_SECONDS;
}

// A bidder's bid may stand for a whole listing, so a need counts the units of the lots it leads as on their
// way and does not buy them twice; outbid, the core returns the bid and they are wanted again. The listed lines only,
// as OpenBids
inline BuyLine LineAfterBids(BuyLine line, AuctionIndex::CurrentOffers const& offers, std::uint64_t bidder)
{
    std::uint64_t led = 0;
    for (AuctionIndex::OfferLine const& offer : offers.cheapest)
        if (offer.bidder == bidder)
            led += LotUnits(offer);
    line.units -= static_cast<std::uint32_t>(std::min<std::uint64_t>(led, line.units));
    return line;
}

enum class DrawSide : std::uint8_t
{
    Seller,
    Buyer
};

// A uniform number in [-1, 1) from a hash (splitmix64's finaliser) of the bot and the decision: the same for one
// listing or visit, new for the next
inline double DrawUnit(std::uint64_t bot, std::uint64_t decision)
{
    std::uint64_t x = (bot * 0x9E3779B97F4A7C15ull) ^ (decision + 0x632BE59BD9B4E019ull);
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    x ^= x >> 31;
    return static_cast<double>(x >> 11) / static_cast<double>(1ull << 52) - 1.0;
}

// A buyer's line at its drawn worth: the worth carries the draw, the getting cost and the need factor do not. A skill
// path's line carries none (profession coverage WPC35, WPC.27): its worth is the path's own number (another way's
// cost, or the price its climb counted where the auction is the only source), not a belief, so no draw takes a bot
// under the lot its own path was priced on; nor does an input to make for sale, whose worth is the margin's bound, nor
// a guild order's material, whose worth is what the ordered item costs
inline BuyLine DrawnLine(BuyLine line, double factor)
{
    if (line.owner != LineOwner::Path && line.owner != LineOwner::SaleInput && line.owner != LineOwner::Order)
        line.ceiling.worthValue *= std::max(factor, 0.0);
    return line;
}

// The resale buyer's ceiling (AH.26; AuctionImperfect.h ResaleLine): per unit, the lot's expected price less the cut,
// the deposit of its listing and the margin (a share of the price), in copper; no use when nothing is left
inline CeilingInput ResaleCeiling(Fees const& fees, std::uint64_t lot, std::uint32_t units, std::uint32_t sellPrice,
                                  std::uint32_t hours, double margin)
{
    std::uint32_t const count = Units(units);
    double const keep = static_cast<double>(lot) - Cut(fees, static_cast<std::uint32_t>(std::min(lot, MAX_LOT_PRICE))) -
                        Deposit(fees, sellPrice, count, hours * SECONDS_PER_HOUR) -
                        static_cast<double>(lot) * std::max(margin, 0.0);
    return {keep > 0.0 ? keep / count : 0.0, -1.0, 1.0f};
}
}  // namespace AuctionRules

#endif
