/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CRAFTEDASKS_H
#define _PLAYERBOT_CRAFTEDASKS_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <tuple>
#include <vector>

#include "AuctionBuyList.h"
#include "CraftedUses.h"
#include "GearWorthRules.h"

// The bag and the piece of gear a bot asks for at an auction visit although nobody lists them (economy EC55a, EC.22):
// of what a player could make (CraftedUses::Pieces), the one most worth to the bot above its reference value, so
// tailors, smiths and leatherworkers learn what is wanted. At most one bag and one piece of gear a visit; an ask's
// limit is what the bot's bag or gear line would pay (its ceiling). No ask
// - for a piece above the bot's level, or one the caller's read gives no worth (it cannot use it, holds it or has as
//   good);
// - whose worth is not above the reference value, or whose limit lies under it: no crafter could serve it;
// - whose reference value the bot cannot pay: a want without the gold is a budget skip, no ask (IsUnmetAsk);
// - where an offer within the limit stands: the bot buys that, and its next visit asks on from there.
// Pure and std only; tests/gear-worth-selftest.cpp and tests/auction-rules-selftest.cpp check this code
namespace CraftedAsks
{
struct Buyer
{
    std::uint32_t level{0};
    std::uint64_t spendable{0};  // copper
    AuctionRules::CopperWeight weight;
    // UpgradeAsk weighs a scroll's reference value against its limit, what the bot would pay, not against its worth
    // (economy 2 ED2c). A gem's stays weighed against its worth; the bag and gear asks do not read this
    bool asksByPrice{true};
};

// What the caller reads of one piece for the bot
struct Read
{
    std::uint32_t worth{0};        // BagWorth or GearWorth::Worth; 0: of no use to it, held, or it has as good
    std::uint8_t slot{0};          // gear: the slot it would replace
    std::uint64_t offerCopper{0};  // the cheapest standing offer of it in this house; 0: none
    std::uint32_t bound{0};  // a scroll whose share decides (ScrollWorth::Value::bound): the most it pays; 0: none
};

struct Ask
{
    std::uint32_t item{0};
    std::uint32_t spell{0};
    std::uint8_t slot{GearWorth::NO_SLOT};  // gear: the slot asked for
    std::uint32_t worth{0};
    std::uint32_t reference{0};
    std::uint32_t limit{0};
    std::uint32_t bound{0};  // the line's upper price (GearWorth::GearLine), which no draw passes; 0: none
};

// The ask of one kind of piece (`takes`: Piece -> bool), or none, also where an offer within its limit stands. `read`:
// Piece -> Read; `wears`: Piece -> bool, the dear check, asked in the order of preference until its first yes. Of
// equals the cheaper to make, then the lower item: the pieces' order decides nothing
template <typename Takes, typename ReadPiece, typename Wears>
std::optional<Ask> Best(std::vector<CraftedUses::Piece> const& pieces, Buyer const& buyer, std::uint8_t slot,
                        Takes&& takes, ReadPiece&& read, Wears&& wears)
{
    struct Candidate
    {
        CraftedUses::Piece const* piece{nullptr};
        Ask ask;
    };
    std::vector<Candidate> asks;
    std::vector<CraftedUses::Piece const*> offered;
    for (CraftedUses::Piece const& piece : pieces)
    {
        if (piece.requiredLevel > buyer.level || !takes(piece))
            continue;
        Read const seen = read(piece);
        if (!seen.worth || (!piece.bag && seen.slot != slot))
            continue;
        std::uint32_t const limit = piece.bag ? AuctionRules::BagCeiling(seen.worth, 0, buyer.weight)
                                              : GearWorth::CeilingOf(seen.worth, 0, buyer.weight);
        if (seen.offerCopper && seen.offerCopper <= limit)
            offered.push_back(&piece);
        else if (seen.worth > piece.copper && limit >= piece.copper && buyer.spendable >= piece.copper)
            asks.push_back({&piece, {piece.item, piece.spell, slot, seen.worth, piece.copper, limit}});
    }
    if (asks.empty() || std::any_of(offered.begin(), offered.end(),
                                    [&wears](CraftedUses::Piece const* piece) { return wears(*piece); }))
        return std::nullopt;
    std::sort(asks.begin(), asks.end(),
              [](Candidate const& a, Candidate const& b)
              {
                  std::uint32_t const surplusA = a.ask.worth - a.ask.reference;
                  std::uint32_t const surplusB = b.ask.worth - b.ask.reference;
                  return std::tie(surplusB, a.ask.reference, a.ask.item) <
                         std::tie(surplusA, b.ask.reference, b.ask.item);
              });
    for (Candidate const& candidate : asks)
        if (wears(*candidate.piece))
            return candidate.ask;
    return std::nullopt;
}

// The bag asked for. `offered`: the visit found a bag line's offer (any bag, made or not)
template <typename ReadPiece>
std::optional<Ask> BagAsk(std::vector<CraftedUses::Piece> const& pieces, Buyer const& buyer, bool offered,
                          ReadPiece&& read)
{
    if (offered)
        return std::nullopt;
    return Best(
        pieces, buyer, GearWorth::NO_SLOT, [](CraftedUses::Piece const& piece) { return piece.bag; }, read,
        [](CraftedUses::Piece const&) { return true; });
}

// The piece of gear asked for: for the slot that lags most (`lags`: levels behind per slot, Strength::GearLag; 0 is not
// behind) of those without an offer, else the next one that lags; equal lags in slot order. Only the asked slots'
// pieces are read. `offered`: a bit per slot the visit found an offer for
template <typename ReadPiece, typename Wears>
std::optional<Ask> GearAsk(std::vector<CraftedUses::Piece> const& pieces, Buyer const& buyer,
                           std::array<float, GearWorth::EQUIPMENT_SLOTS> const& lags, std::uint32_t offered,
                           ReadPiece&& read, Wears&& wears)
{
    std::vector<std::uint8_t> slots;
    for (std::uint8_t slot = 0; slot < GearWorth::EQUIPMENT_SLOTS; ++slot)
        if (lags[slot] > 0.0f && !(offered & (1u << slot)))
            slots.push_back(slot);
    std::stable_sort(slots.begin(), slots.end(), [&lags](std::uint8_t a, std::uint8_t b) { return lags[a] > lags[b]; });
    for (std::uint8_t const slot : slots)
        if (std::optional<Ask> const ask = Best(
                pieces, buyer, slot, [slot](CraftedUses::Piece const& piece)
                { return !piece.bag && (piece.slots & (1u << slot)); }, read, wears))
            return ask;
    return std::nullopt;
}

// The scroll or gem asked for (profession coverage WPC48): none where the visit's upgrade line has an offer
// (`offered`). Of the unlisted ones (`read`: Upgrade -> Read; a listed one is the upgrade line's) the one the bot would
// pay most for above its reference value (without Buyer::asksByPrice: the most worth above it), of equals the cheaper
// to make, then the lower item. One the bot cannot pay is not read: its weighing is the dear part
template <typename ReadUpgrade>
std::optional<Ask> UpgradeAsk(std::vector<CraftedUses::Upgrade> const& upgrades, Buyer const& buyer, bool offered,
                              ReadUpgrade&& read)
{
    std::optional<Ask> best;
    std::uint32_t bestSurplus = 0;
    if (offered)
        return best;
    for (CraftedUses::Upgrade const& upgrade : upgrades)
    {
        if (buyer.spendable < upgrade.copper)
            continue;
        Read const seen = read(upgrade);
        std::uint32_t const limit = GearWorth::CeilingOf(seen.worth, seen.bound, buyer.weight);
        std::uint32_t const weighed = buyer.asksByPrice && Recipes::IsScrollKey(upgrade.spell) ? limit : seen.worth;
        if (seen.offerCopper || !seen.worth || weighed <= upgrade.copper || limit < upgrade.copper)
            continue;
        std::uint32_t const surplus = (buyer.asksByPrice ? limit : seen.worth) - upgrade.copper;
        // the pieces come by item, so among full equals the first stands
        if (!best || surplus > bestSurplus || (surplus == bestSurplus && upgrade.copper < best->reference))
        {
            best = Ask{upgrade.item, upgrade.spell, seen.slot, seen.worth, upgrade.copper, limit, seen.bound};
            bestSurplus = surplus;
        }
    }
    return best;
}
}  // namespace CraftedAsks

#endif
