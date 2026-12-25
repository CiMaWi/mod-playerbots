/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_SCROLLWORTHRULES_H
#define _PLAYERBOT_SCROLLWORTHRULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

#include "AuctionBuyList.h"
#include "EnchantRules.h"
#include "GearWorthRules.h"

// What an enchanting scroll is worth to a bot (profession coverage WPC36, DECISIONS WPC.25 and WPC.26): gear's worth
// rule (GearWorthRules.h) applied to the score the enchant adds on one worn piece, worn as long as gear wears that
// piece. The item gear's rule reads is the piece with the new enchant, the worn one the piece with its present enchant,
// so the gain is the enchant's score above the present one's over everything the bot then wears, and the hours are
// the piece's own: the levels until its item level is OUTGROWN_LEVELS below the bot's, times the band's hours per
// level (gear's replacement horizon, WG4). A levelling bot's piece is outgrown within a few levels, so it pays little;
// at the cap a piece is worn the cap's horizon. The piece is the one the enchant rule lets the enchant go on
// (EnchantRules::Takes: it fits, its level is the spell's, its present enchant is none or worth less), so a scroll is
// worth nothing over an equal or better enchant. The price follows from the worth as gear's does (GearWorth::CeilingOf,
// AH.19's share: never more than the worth in the bot's own value), and no other way of getting the scroll is counted
// (a vendor sale is the same rule, BuyAction::BuyUpgradesByWorth; WPC.27's lower of the two is then the worth).
// An enchant gives what no amount of time does (economy 2 ED2a, EC.19), so the worth is the larger of that time worth
// and a share of what the bot may spend, scaled by the enchant's gain (ValueOf). A caller that leaves Bot::spendable
// at 0 gets the time worth alone.
// Pure and std only: tests/gear-worth-selftest.cpp checks this code and prints its worths by level and slot
namespace ScrollWorth
{
constexpr std::size_t NO_PIECE = std::numeric_limits<std::size_t>::max();

constexpr double SPEND_SHARE = 0.05;  // [E] the most one scroll takes of what the bot may spend at a visit
constexpr double FULL_GAIN = 0.05;    // [E] the gain (GearWorth::Gain) that is worth the whole share

// One worn piece as the scroll's worth reads it
struct Piece
{
    EnchantRules::Piece piece;    // the enchant rule's view (slot, fit, level, present enchant, scores)
    std::uint32_t itemLevel = 0;  // ItemTemplate::ItemLevel: gear's horizon reads it
};

// The bot as gear's worth reads it, but for the item
struct Bot
{
    float summedScore = 0.0f;  // the positive scores of everything worn, as it is (enchants and gems included)
    std::uint32_t level = 0;
    float earnCopperPerMinute = 0.0f;  // the band's e (WorldTravel::SlotRates)
    float hoursPerLevel = 0.0f;        // GearWorth::HoursPerLevel(level)
    std::uint64_t spendable = 0;       // copper the bot may spend now (AuctionRules::Spendable); 0: time worth alone
    float priceShare = 1.0f;           // AuctionRules::PriceShare of the weight its line is priced with
};

// Gear's worth input for the enchant on the piece
inline GearWorth::WorthInput InputOf(Piece const& piece, Bot const& bot)
{
    GearWorth::WorthInput in;
    in.itemScore = piece.piece.score;
    in.wornScore = piece.piece.present ? piece.piece.presentScore : 0.0f;
    float const added = std::max(piece.piece.score - std::max(in.wornScore, 0.0f), 0.0f);
    in.summedScore = std::isfinite(added) ? bot.summedScore + added : bot.summedScore;
    in.level = bot.level;
    in.itemLevel = piece.itemLevel;
    in.earnCopperPerMinute = bot.earnCopperPerMinute;
    in.hoursPerLevel = bot.hoursPerLevel;
    return in;
}

// The most a gain is worth to the purse, a price in copper: SPEND_SHARE of the spendable gold at FULL_GAIN or more,
// less in proportion under it. Exact, and in whole copper as a line's upper price
inline double ExactBound(double gain, std::uint64_t spendable)
{
    return SPEND_SHARE * static_cast<double>(spendable) * std::min(std::max(gain, 0.0) / FULL_GAIN, 1.0);
}

inline std::uint32_t SpendBound(double gain, std::uint64_t spendable)
{
    return static_cast<std::uint32_t>(
        std::min(std::floor(ExactBound(gain, spendable)), static_cast<double>(WorldTravel::WORTH_PRICELESS - 1)));
}

struct Value
{
    std::uint32_t worth = 0;  // copper at the neutral exchange, as GearWorth::Worth
    std::uint32_t bound = 0;  // the line's upper price (GearLine's vendorCopper) where the share decides; 0: time does
    std::uint32_t time = 0;   // the time worth alone
};

// The worth beyond time: the larger of the time worth and the spend bound; nothing for a piece worn no more hours. The
// bound is a price and a line divides its worth by the bot's PriceShare, so the bound is lifted by that share before
// the two meet: else a flush bot would take the bound where its time worth pays more, and pay less than without it
// (they meet before either is rounded: a draw moves only the time worth's price past the bound, so rounding that turns
// the choice as the gain rises would let a larger gain pay less)
inline Value ValueOf(GearWorth::WorthInput const& in, Bot const& bot)
{
    Value value;
    if (!(GearWorth::HoursWorn(in) > 0.0))
        return value;
    value.time = GearWorth::Worth(in);
    value.worth = value.time;
    double const gain = GearWorth::Gain(in);
    double const share = static_cast<double>(bot.priceShare);
    std::uint32_t const bound = SpendBound(gain, bot.spendable);
    if (!bound || !(ExactBound(gain, bot.spendable) * share > GearWorth::ExactWorth(in)))
        return value;
    value.worth = std::max(value.time,
                           static_cast<std::uint32_t>(std::min(std::ceil(static_cast<double>(bound) * share),
                                                               static_cast<double>(WorldTravel::WORTH_PRICELESS - 1))));
    value.bound = bound;
    return value;
}

// The enchant's value on one piece: 0 where the enchant rule does not let it on
inline Value ValueOn(Piece const& piece, EnchantRules::Enchant const& enchant, Bot const& bot)
{
    return EnchantRules::Takes(piece.piece, enchant) ? ValueOf(InputOf(piece, bot), bot) : Value{};
}

inline std::uint32_t WorthOn(Piece const& piece, EnchantRules::Enchant const& enchant, Bot const& bot)
{
    return ValueOn(piece, enchant, bot).worth;
}

// Where a scroll goes and what it is worth there
struct Target
{
    std::size_t piece = NO_PIECE;  // its position in worn
    std::uint32_t worth = 0;
    std::uint32_t bound = 0;  // Value::bound there
};

// The scroll's piece: of the worn pieces, the one its enchant is worth most on (of equals the one of the most time
// worth, then the first: the share does not read how long a piece is worn); none when it is worth nothing on any, so a
// scroll whose piece was replaced goes on another fitting piece or back to the market
inline Target Best(std::vector<Piece> const& worn, EnchantRules::Enchant const& enchant, Bot const& bot)
{
    Target best;
    std::uint32_t bestTime = 0;
    for (std::size_t i = 0; i < worn.size(); ++i)
    {
        Value const value = ValueOn(worn[i], enchant, bot);
        if (value.worth > best.worth || (value.worth && value.worth == best.worth && value.time > bestTime))
        {
            best = {i, value.worth, value.bound};
            bestTime = value.time;
        }
    }
    return best;
}

// A listed scroll as gear's offer: the slot its piece is in, the price and the ceiling for the bot's copper weight.
// The line of the chosen offer takes the same bound
inline GearWorth::Offer OfferOf(std::uint32_t item, std::uint8_t slot, std::uint32_t worth, std::uint32_t price,
                                AuctionRules::CopperWeight weight, std::uint32_t bound = 0)
{
    GearWorth::Offer offer;
    offer.item = item;
    offer.slot = slot;
    offer.slots = 0;  // a scroll fills no slot: one scroll line per visit
    offer.worth = worth;
    offer.price = price;
    offer.ceiling = GearWorth::CeilingOf(worth, bound, weight);
    offer.bound = bound;
    return offer;
}

// The one scroll a visit buys: within its ceiling and the spendable gold, the one worth most above its price (gear's
// BestBuy, the first of equals); GearWorth::NO_OFFER when none
inline std::size_t Pick(std::vector<GearWorth::Offer> const& offers, std::uint64_t spendable)
{
    return GearWorth::BestBuy(offers, 0, spendable);
}

// The visit's scroll line (WPC36b): the one Pick buys, else the offer of the most worth (the first of equals), whose
// line the buy step then skips with the reason it fails on (over its ceiling, beyond the gold), so a scroll worth
// something that is not bought writes its row; NO_OFFER only without offers
inline std::size_t Choose(std::vector<GearWorth::Offer> const& offers, std::uint64_t spendable)
{
    std::size_t const picked = Pick(offers, spendable);
    if (picked != GearWorth::NO_OFFER)
        return picked;
    std::size_t nearest = GearWorth::NO_OFFER;
    for (std::size_t i = 0; i < offers.size(); ++i)
        if (nearest == GearWorth::NO_OFFER || offers[i].worth > offers[nearest].worth)
            nearest = i;
    return nearest;
}

// An offer of one of two lists: a worn piece's or a stored PvP set's (VL22)
struct Ordered
{
    bool stored = false;
    std::size_t offer = GearWorth::NO_OFFER;  // its position in that list
};

// The visit's one upgrade over both lists, the worn pieces first: a worn piece's purchase when there is one; none when
// a worn piece's upgrade is worth its price and only the gold is short (the bot saves for it); else the stored set's
inline Ordered PickInOrder(std::vector<GearWorth::Offer> const& worn, std::vector<GearWorth::Offer> const& stored,
                           std::uint64_t spendable)
{
    if (std::size_t const picked = Pick(worn, spendable); picked != GearWorth::NO_OFFER)
        return {false, picked};
    if (Pick(worn, std::numeric_limits<std::uint64_t>::max()) != GearWorth::NO_OFFER)
        return {};
    return {true, Pick(stored, spendable)};
}

// Choose over both lists: PickInOrder's, else the line that names why nothing is bought, a worn piece's first
inline Ordered ChooseInOrder(std::vector<GearWorth::Offer> const& worn, std::vector<GearWorth::Offer> const& stored,
                             std::uint64_t spendable)
{
    if (Ordered const picked = PickInOrder(worn, stored, spendable); picked.offer != GearWorth::NO_OFFER)
        return picked;
    if (!worn.empty())
        return {false, Choose(worn, spendable)};
    return {true, Choose(stored, spendable)};
}

// Whether a held scroll is put on now rather than kept as stock: its worth to the bot, priced as a purchase, reaches
// what the market pays for it (typicalCopper, 0 when nothing is known: then any worth). One rule for a bought and a
// made scroll, so no purchase needs a mark: a made one goes on its maker only when wearing it beats selling it, and a
// bought one whose lot was under the market (its ceiling below the typical price) is stock again. A worth beyond time
// falls with the purse the scroll was paid from: weigh a held scroll with its typical price added to Bot::spendable
inline bool Applies(std::uint32_t worth, std::uint32_t typicalCopper, AuctionRules::CopperWeight weight)
{
    if (!worth)
        return false;
    return !typicalCopper || GearWorth::CeilingOf(worth, 0, weight) >= typicalCopper;
}
}  // namespace ScrollWorth

#endif
