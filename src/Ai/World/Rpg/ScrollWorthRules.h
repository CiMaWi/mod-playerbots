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
// Pure and std only: tests/gear-worth-selftest.cpp checks this code and prints its worths by level and slot
namespace ScrollWorth
{
constexpr std::size_t NO_PIECE = std::numeric_limits<std::size_t>::max();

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

// The enchant's worth on one piece, in copper: 0 where the enchant rule does not let it on
inline std::uint32_t WorthOn(Piece const& piece, EnchantRules::Enchant const& enchant, Bot const& bot)
{
    if (!EnchantRules::Takes(piece.piece, enchant))
        return 0;
    return GearWorth::Worth(InputOf(piece, bot));
}

// Where a scroll goes and what it is worth there
struct Target
{
    std::size_t piece = NO_PIECE;  // its position in worn
    std::uint32_t worth = 0;
};

// The scroll's piece: of the worn pieces, the one its enchant is worth most on (the first of equals); none when it is
// worth nothing on any, so a scroll whose piece was replaced goes on another fitting piece or back to the market
inline Target Best(std::vector<Piece> const& worn, EnchantRules::Enchant const& enchant, Bot const& bot)
{
    Target best;
    for (std::size_t i = 0; i < worn.size(); ++i)
    {
        std::uint32_t const worth = WorthOn(worn[i], enchant, bot);
        if (worth > best.worth)
            best = {i, worth};
    }
    return best;
}

// A listed scroll as gear's offer: the slot its piece is in, the price and the ceiling for the bot's copper weight
inline GearWorth::Offer OfferOf(std::uint32_t item, std::uint8_t slot, std::uint32_t worth, std::uint32_t price,
                                AuctionRules::CopperWeight weight)
{
    GearWorth::Offer offer;
    offer.item = item;
    offer.slot = slot;
    offer.slots = 0;  // a scroll fills no slot: one scroll line per visit
    offer.worth = worth;
    offer.price = price;
    offer.ceiling = GearWorth::CeilingOf(worth, 0, weight);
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
// bought one whose lot was under the market (its ceiling below the typical price) is stock again
inline bool Applies(std::uint32_t worth, std::uint32_t typicalCopper, AuctionRules::CopperWeight weight)
{
    if (!worth)
        return false;
    return !typicalCopper || GearWorth::CeilingOf(worth, 0, weight) >= typicalCopper;
}
}  // namespace ScrollWorth

#endif
