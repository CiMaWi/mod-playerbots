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
    // Market.HistoryDays (1-60): days of sales an item's price history keeps
    std::uint32_t HistoryDays = 7;
    // Market.StandingSeconds (60-86400): seconds an offer stands before its unit buyout is an item's standing price,
    // the typical price of an item without a recent sale (AH8): a price a visitor would have seen, not a lot that
    // flashed by
    std::uint32_t StandingSeconds = 3600;
    // Bid.OpenMax (0-20): bids a bot holds at once on auctions it does not lead to buy out
    std::uint32_t OpenBidsMax = 3;
    // Post.RelistStepPercent (1-50): percent an expiry lowers the belief of the next ask (AuctionRules::UnsoldStep)
    // and an empty shelf raises the buyout over it (AuctionRules::TopAsk)
    std::uint32_t RelistStepPercent = 10;
    // Post.RelistLimit (0-20): times an item that expired is listed again before the bot gives it to a vendor
    std::uint32_t RelistLimit = 3;
    // Chance.EvenHours (1-240): hours a listing of an item the house never saw stands to sell at even odds: the
    // starting rate of the sale chance (AuctionRules::StartRate)
    std::uint32_t ChanceEvenHours = 24;
    // Chance.ItemPriorHours (1-1000): listing hours of an item the starting rate stands in for
    std::uint32_t ChanceItemPriorHours = 48;

    // Not a row (AH10): the running seconds of a 12, 24 and 48 h listing (0: the nominal hours scaled by
    // Rate.Auction.Time); only the market simulation sets it
    std::array<std::uint32_t, 3> RunningSeconds{};
};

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
    // the purse lacks the price, or the core gave no answer (an auctioneer out of reach); a low bid is `Outbid`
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
    Bank,       // an unsold row's and a hold's (AH11f): a holder keeps the lot in its bank
    Outbid      // a refused row's (ED10b): the price is not above the standing bid and its increment
};
constexpr std::size_t REASON_COUNT = 27;
constexpr std::array<std::string_view, REASON_COUNT> REASON_WORDS = {
    "above_vendor",    "below_floor",   "expired", "no_offer",   "over_ceiling", "budget", "bid_cap",
    "detour_too_long", "under_ceiling", "gone",    "own",        "restricted",   "purse",  "unanswered",
    "undercut",        "join",          "above",   "unread",     "speculate",    "empty",  "rule",
    "lower",           "same",          "vendor",  "over_limit", "bank",         "outbid"};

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
static_assert(static_cast<std::size_t>(Reason::Outbid) + 1 == REASON_COUNT, "a word for every auction reason");
}  // namespace AuctionWords

#endif
