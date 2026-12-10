/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONCONFIG_H
#define _PLAYERBOT_AUCTIONCONFIG_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

template <typename Struct>
struct ConfigFamily;

// The listing rule a market simulation runs beside today's (auction house plan AH10, the user's gate AH.7)
enum class AuctionListingRule : std::uint8_t
{
    Today,  // AuctionRules::Ask: the typical price, under the cheapest buyout, the start bid a share of the buyout
    Queue   // AuctionRules::QueueAsk: the highest price at which the lots ahead sell before the listing ends
};

// How the queue rule reads the market's state, which sets the listing's length
enum class AuctionStateBy : std::uint8_t
{
    Queue,     // from the lots ahead and the house's sales (AuctionRules::QueueState)
    ItemClass  // a fixed table by item class (AuctionRules::ClassState), AH.24's alternative
};

// The imperfect actors (AH26 to AH30, AH.32): each element a switch, all off in the struct's defaults (the market
// simulation sets them per arm); the server's switches are LiveAuctionConfig's, each on from the step that wires it
struct AuctionImperfection
{
    bool Estimate = false;     // a bot's error on an item's price, kept for a slow period
    bool Memories = false;     // a bot's own blend of the short and the long memory of the price
    bool Undercut = false;     // undercut, join or list above by chance: the stock ahead, patience, money sense, gold
    bool Habits = false;       // the depth and look of a price as the bot's habits
    bool NonReaders = false;   // a minority prices from its estimate without reading the shelf
    bool Speculation = false;  // a bot with money sense lists a rising, fast-selling good above the lowest
    bool Reserve = false;      // the start bid drawn between the lot's floor and the expected price
    bool Margin = false;       // the margin up to the buyout drawn
    bool Length = false;       // the listing's length drawn around the state's
    bool WayBack = false;      // an item a bot stopped listing returns (AH28's trace decides how)
    bool Unsold = false;       // after an unsold listing: lower, the same, to the bank or a vendor, by chance and trait
    bool Holders = false;      // holders whose bank stock sells above the long memory
    bool LotSizes = false;     // lots in varied sizes
    bool MarkUp = false;       // a crafter's mark-up over the materials' cost
    bool Demand = false;       // a visit's price limit per line drawn between the reference value and the ceiling
    bool Bidders = false;      // three kinds of bidder by bot
    bool NominalStart = false;  // the starting sale chance in nominal hours
};

// The numbers of persistent bots' auction house trade (Playerbots.Auction.*), read once at config load
// (PlayerbotAIConfig::Auction) through the rows in AuctionConfig.cpp; the initial values are the defaults. Kept apart
// from PlayerbotAIConfig.h so that later members do not rebuild every user of that header. Std only, so the selftests
// include it as it is.
struct AuctionConfig
{
    // Market.PublishSeconds (10-600): seconds between two snapshots of the house the world thread publishes for the
    // bots' prices
    std::uint32_t PublishSeconds = 60;
    // Market.SaveSeconds (60-3600): seconds between two asynchronous saves of the trade history when it changed; the
    // shutdown saves too
    std::uint32_t SaveSeconds = 300;
    // Market.HistoryDays (1-60): days of sales and expiries an item's price history keeps
    std::uint32_t HistoryDays = 7;
    // Market.StandingSeconds (60-86400): seconds an offer stands before its unit buyout is an item's standing price,
    // the typical price of an item without a recent sale (AH8): a price a visitor would have seen, not a lot that
    // flashed by
    std::uint32_t StandingSeconds = 3600;
    // Bid.OpenMax (0-20): bids a bot holds at once on auctions it does not lead to buy out
    std::uint32_t OpenBidsMax = 3;
    // Post.UndercutPercent (0-50): percent a bot's ask lies below the cheapest competing buyout of the same item
    std::uint32_t UndercutPercent = 3;
    // Post.RelistStepPercent (1-50): percent an expiry lowers the next ask (down to the floor) and a quick sale raises
    // it
    std::uint32_t RelistStepPercent = 10;
    // Post.RelistLimit (0-20): times an item that expired is listed again before the bot gives it to a vendor
    std::uint32_t RelistLimit = 3;
    // Post.FirstDurationHours, Post.RelistDurationHours (12-48): hours of a first listing and of a listing after an
    // expiry; the core takes 12, 24 or 48, the poster uses the longest of them not above the value
    std::uint32_t FirstDurationHours = 24;
    std::uint32_t RelistDurationHours = 48;
    // Chance.EvenHours (1-240): hours a listing of a kind the house never saw stands to sell at even odds: the
    // starting rate of the sale chance (AuctionRules::StartRate)
    std::uint32_t ChanceEvenHours = 24;
    // Chance.KindPriorHours (1-1000): listing hours of a kind the starting rate stands in for
    std::uint32_t ChanceKindPriorHours = 48;
    // Chance.ItemPriorHours (1-1000): listing hours of an item its kind's rate stands in for
    std::uint32_t ChanceItemPriorHours = 48;

    // Not rows (AH10): the market simulation sets these per arm, the server takes LiveAuctionConfig's. The listing rule
    // and how it reads the state; a bid of the bot's worth less a margin, waiting as long as the need allows (else the
    // least raise within two hours); the belief draw's size in percent of the belief (0: off); the running seconds
    // of a 12, 24 and 48 h listing (0: the nominal hours scaled by Rate.Auction.Time); the imperfect actors
    AuctionListingRule ListingRule = AuctionListingRule::Today;
    AuctionStateBy StateBy = AuctionStateBy::Queue;
    bool BidByWorth = false;
    std::uint32_t DrawPercent = 0;
    std::array<std::uint32_t, 3> RunningSeconds{};
    AuctionImperfection Imperfect;
};

// The server's rule (AH11c, AH.7): the queue rule with the seller's chances, the way back, the unsold reaction (AH11d)
// and the buyer's demand (AH11e), the holders (AH11f), the crafter's mark-up (AH11g) and the bidders (AH22); the rows
// keep their defaults until the config walk
inline AuctionConfig LiveAuctionConfig()
{
    AuctionConfig config;
    config.ListingRule = AuctionListingRule::Queue;
    AuctionImperfection& on = config.Imperfect;
    on.Estimate = true;
    on.Memories = true;
    on.Undercut = true;
    on.Habits = true;
    on.NonReaders = true;
    on.Speculation = true;
    on.Reserve = true;
    on.Margin = true;
    on.Length = true;
    on.WayBack = true;
    on.Unsold = true;
    on.LotSizes = true;
    on.NominalStart = true;
    on.Demand = true;
    on.Holders = true;
    on.MarkUp = true;
    on.Bidders = true;
    return config;
}

extern ConfigFamily<AuctionConfig> const AuctionFamily;

// The one instance (AuctionConfig.cpp), filled by the config walk. Only PlayerbotAIConfig's constructor calls this:
// readers use sPlayerbotAIConfig.Auction.
AuctionConfig& AuctionConfigStorage();

// The auction plan's words (PLAN 3.10), fixed here once; .claude/docs/world-log.md lists them
namespace AuctionWords
{
// Event types: AuctionPost, AuctionSale, AuctionExpire, AuctionBid, AuctionBuy, AuctionOutbid, AuctionWon and one
// AuctionVisit per visit (EventTypes.h). Gold and items move through GoldIn/GoldOut and ItemIn/ItemOut with the
// source `auction`

// The `auction` decision row's choices and reasons (WorldLogFormat::DecisionKind::Auction); amounts in copper
enum class Choice : std::uint8_t
{
    Post,
    Hold,
    Relist,
    Buy,
    Bid,
    Skip,
    Chance,   // the second row of a post, relist or hold (AH6): its sale chance in permille, the hours beside it
    Factor,   // the second row of a buy, bid or skip (AH9): the line's need factor against the exchange in percent
    Refused,  // a buyout or bid the core did not take (AH19): the reason is the core's answer
    Terms,    // the third row of a post or relist (AH11c): the price's choice, the running seconds the core announced
    Unsold    // the reaction to an unsold listing (AH11d): the reason is the choice, the value the auction's id
};
constexpr std::size_t CHOICE_COUNT = 11;
constexpr std::array<std::string_view, CHOICE_COUNT> CHOICE_WORDS = {
    "post", "hold", "relist", "buy", "bid", "skip", "chance", "factor", "refused", "terms", "unsold"};

enum class Reason : std::uint8_t
{
    AboveVendor,
    BelowFloor,
    Expired,
    NoOffer,
    OverCeiling,
    Budget,
    BidCap,
    DetourTooLong,
    UnderCeiling,  // a buyout's row (WA4b): the line cost within the ceiling and in hand
    // A refused row's (AH19): the auction is gone, it is the bot's own (or its account's), the account may not bid,
    // the purse lacks the price, or the core gave no answer (a price under the next bid, an auctioneer out of reach)
    Gone,
    Own,
    Restricted,
    Purse,
    Unanswered,
    // A terms row's (AH11c), the seller's price: under the lowest standing price, the tendency, its belief over lots
    // that do not sell in time, its estimate without reading the shelf, above the lowest by a rise it noticed, over an
    // empty shelf, or the rule's terms where the drawn ones do not list
    Undercut,
    Join,
    Above,
    Unread,
    Speculate,
    Empty,
    Rule,
    // An unsold row's (AH11d): listed again a step lower, listed the same again, or sold to a vendor
    Lower,
    Same,
    Vendor,
    OverLimit,  // a skip's (AH11e): the lot lies within the line's ceiling but above the visit's drawn limit
    Bank        // an unsold row's and a hold's (AH11f): a holder keeps the lot in its bank
};
constexpr std::size_t REASON_COUNT = 26;
constexpr std::array<std::string_view, REASON_COUNT> REASON_WORDS = {
    "above_vendor",    "below_floor",   "expired", "no_offer",   "over_ceiling", "budget", "bid_cap",
    "detour_too_long", "under_ceiling", "gone",    "own",        "restricted",   "purse",  "unanswered",
    "undercut",        "join",          "above",   "unread",     "speculate",    "empty",  "rule",
    "lower",           "same",          "vendor",  "over_limit", "bank"};

constexpr std::string_view ChoiceWord(Choice choice)
{
    std::size_t const index = static_cast<std::size_t>(choice);
    return index < CHOICE_COUNT ? CHOICE_WORDS[index] : std::string_view("other");
}

constexpr std::string_view ReasonWord(Reason reason)
{
    std::size_t const index = static_cast<std::size_t>(reason);
    return index < REASON_COUNT ? REASON_WORDS[index] : std::string_view("other");
}

static_assert(static_cast<std::size_t>(Choice::Unsold) + 1 == CHOICE_COUNT, "a word for every auction choice");
static_assert(static_cast<std::size_t>(Reason::Bank) + 1 == REASON_COUNT, "a word for every auction reason");
}  // namespace AuctionWords

#endif
