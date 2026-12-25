/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AUCTIONBUYLIST_H
#define _PLAYERBOT_AUCTIONBUYLIST_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

#include "AuctionPricing.h"

// What a bot wants from the market (auction house plan WA4a, PLAN 3.6, WA.5, WA.6, WA.17): the buy list's need lines,
// each from its owner, the gold the market may spend, the bot's open bids and the choice for one line among the
// house's current offers. Pure and std only: tests/auction-rules-selftest.cpp checks it
namespace AuctionRules
{
// The line owners (LineOwner) and the line (BuyLine) are in AuctionLineTypes.h, which a visit's state holds
constexpr std::array<std::string_view, 11> LINE_OWNER_WORDS = {
    "use", "bag", "path", "gear", "resale", "upgrade", "sale_input", "buff", "glyph", "order", "quest"};

inline std::string_view OwnerWord(LineOwner owner) { return LINE_OWNER_WORDS[static_cast<std::size_t>(owner)]; }

inline std::uint64_t CeilingOf(BuyLine const& line) { return Ceiling(line.ceiling); }

// A line within a visit, which decides each once: its item and the auction it names (0 for any offer). An input to make
// for sale and a guild order's material are lines apart from the bot's own need of the item (item ids stay far under
// the bits)
inline std::uint64_t DecidedKey(BuyLine const& line)
{
    return (static_cast<std::uint64_t>(line.auctionId) << 32) | line.item |
           (line.owner == LineOwner::SaleInput ? 0x80000000u
            : line.owner == LineOwner::Order   ? 0x40000000u
                                               : 0u);
}

// Any owner's line from value units; gettingValue < 0: no other way of getting it
inline BuyLine LineOf(LineOwner owner, std::uint32_t item, std::uint32_t units, double worthValue, double gettingValue,
                      float factor, std::uint64_t excessUnitWorth)
{
    BuyLine line;
    line.item = item;
    line.owner = owner;
    line.units = units;
    line.ceiling = {worthValue, gettingValue, factor};
    line.excessUnitWorth = excessUnitWorth;
    return line;
}

// A bot's copper weight as the planner keeps it (Planner::Goals::Need, Materials::Rates): a copper's neutral worth and
// the bot's need factor. The path counts its materials in copper at the neutral exchange; a price is paid at the factor
struct CopperWeight
{
    float exchange{0.0f};
    float factor{0.0f};
};

// The need factor against the neutral exchange (1 at the reserve, more for a bot short of gold); 0 unknown
inline float ShareOf(CopperWeight weight) { return weight.exchange > 0.0f ? weight.factor / weight.exchange : 0.0f; }

// The share a use or bag line pays at (AH.5): the bot's, or the reserve's 1 while its need is unknown (no plan yet)
inline float PriceShare(CopperWeight weight)
{
    float const share = ShareOf(weight);
    return share > 0.0f ? share : 1.0f;
}

// The share a use line pays at (AH.35 (b)): the bot's, at least the reserve's 1, so a flush bot pays at most the
// worth; a bag, gear, a path and the resale keep theirs
inline float WorthShare(CopperWeight weight) { return std::max(PriceShare(weight), 1.0f); }

// Item use's line (AH.5, PLAN 3.1 R3): the worth is copper at the neutral exchange and a price is paid at the need
// factor, so the ceiling is the worth over the bot's share (WorthShare), at most the vendor's price where a spawned
// vendor stocks the item (vendorCopperEach 0: none does)
inline BuyLine UseLine(std::uint32_t item, std::uint32_t units, std::uint32_t worthCopperEach,
                       std::uint32_t vendorCopperEach, std::uint32_t payoutCopperEach, CopperWeight weight)
{
    float const share = WorthShare(weight);
    return LineOf(LineOwner::Use, item, units, worthCopperEach,
                  vendorCopperEach ? static_cast<double>(vendorCopperEach) * share : -1.0, share, payoutCopperEach);
}

// A bag by the worth of the slots it adds (ItemWorthRules.h BagWorth: copper over the horizon at the neutral exchange),
// priced as a use line: over the bot's share, at most the price of a vendor that stocks it (vendorCopper 0: none)
inline BuyLine BagLine(std::uint32_t item, std::uint32_t worthCopper, std::uint32_t vendorCopper, CopperWeight weight)
{
    float const share = PriceShare(weight);
    return LineOf(LineOwner::Bag, item, 1, worthCopper, vendorCopper ? static_cast<double>(vendorCopper) * share : -1.0,
                  share, 0);
}

// The bag's worth as copper to the bot: its bag line's ceiling, which a vendor's purchase (ShouldBuyBag) takes as the
// worth too, so one bag has one worth to a bot (AH.5)
inline std::uint32_t BagCeiling(std::uint32_t worthCopper, std::uint32_t vendorCopper, CopperWeight weight)
{
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(CeilingOf(BagLine(0, worthCopper, vendorCopper, weight)),
                                                              std::numeric_limits<std::uint32_t>::max()));
}

// A skill path's material (auction house WA7b and AH8, profession coverage WPC15 and WPC.27, PLAN 3.1 R3): as every
// line, the lesser of worth and getting over the bot's need factor, both counted by the path at the neutral exchange.
// Getting is what getting the unit otherwise costs this bot, its time included (otherCopperEach: PathLines passes the
// cheapest way but the auction, or the planned source's own cost), and so is the worth: without the unit the path pays
// that way, so the path never loses more. Where the auction is the only source (otherCopperEach 0) the worth is what
// the path counted for a unit there (copperEach): the bot pays up to the price its chosen climb assumed, and a dearer
// lot is over its ceiling. A material a spawned vendor stocks is paid at most the vendor's price (AH.19, as a bag:
// vendorCopperEach, 0 none), whatever the bot's factor was when the path counted it
inline BuyLine PathLine(std::uint32_t item, std::uint32_t units, std::uint32_t copperEach,
                        std::uint32_t otherCopperEach, CopperWeight weight, std::uint32_t payoutCopperEach,
                        std::uint32_t vendorCopperEach)
{
    float const share = ShareOf(weight);
    // The path multiplied the price by the need factor, a float, and the ceiling divides it out again: a hair above the
    // count, or 5 c counted as 1 at the share 0.2 comes back as 4.9999999 and the line refuses its own price
    constexpr double FACTOR_ROUNDING = 1e-6;
    double const worth = otherCopperEach ? otherCopperEach : copperEach * (1.0 + FACTOR_ROUNDING);
    double getting = otherCopperEach ? otherCopperEach : -1.0;
    if (vendorCopperEach)
    {
        double const vendor = static_cast<double>(vendorCopperEach) * share;
        getting = getting >= 0.0 ? std::min(getting, vendor) : vendor;
    }
    return LineOf(LineOwner::Path, item, units, worth, getting, share, payoutCopperEach);
}

// The skill path's lines (WPC15, WPC.27): each wanted material whatever its planned source, for the units the bot lacks
// now: its want when the path was computed, at most what the path uses beyond the units the bot holds at this moment
// (heldNow(item): bags and bank, as the path counts them). The kept path is older than the bags, so a bot that gathered
// or was sent the material since buys no unit it already holds, and one whose bags emptied never asks for more than the
// path's want. Getting it otherwise: for a material the auction sells cheapest (source == auctionKind, the pricer's
// Materials::Kind::Auction) the cheapest other way's cost (otherCopperEach, 0 auction-only); for any other its planned
// source's own cost (copperEach: a vendor's price, or the minutes of the kills, nodes and casts at what the bot's
// minute is worth), so a tailor that loots its cloth buys a lot under what its looting costs and none above. A blocked
// material (copperEach 0) has no line. Ranks stay with the trainers, recipes with them and the vendors but for
// RecipeLines' one. weight: the bot's copper weight now; payout(item): one unit's vendor payout in copper;
// vendor(item): a unit's price at a spawned vendor that stocks it, 0 none. runUnits(item) (economy ED5c): the units the
// bot's town run needs of it for its casts, 0 none: the line has at least those the bot lacks of them, at the same
// ceiling, also where the path's own short want is covered
struct NoRunUnits
{
    std::uint32_t operator()(std::uint32_t) const { return 0; }
};

template <typename MaterialList, typename Held, typename Payout, typename Vendor, typename Run = NoRunUnits>
std::vector<BuyLine> PathLines(MaterialList const& materials, std::uint8_t auctionKind, CopperWeight weight,
                               Held const& heldNow, Payout const& payout, Vendor const& vendor,
                               Run const& runUnits = {})
{
    std::vector<BuyLine> lines;
    for (auto const& material : materials)
    {
        std::uint32_t const run = runUnits(material.item);
        if (!material.wanted && !run)
            continue;
        std::uint32_t const held = heldNow(material.item);
        auto const lacking = [held](std::uint32_t units) { return units > held ? units - held : 0u; };
        std::uint32_t const other = material.source == auctionKind ? material.otherCopperEach : material.copperEach;
        if (std::uint32_t const units =
                std::max(std::min<std::uint32_t>(material.wanted, lacking(material.used)), lacking(run)))
            lines.push_back(PathLine(material.item, units, material.copperEach, other, weight, payout(material.item),
                                     vendor(material.item)));
    }
    return lines;
}

// Whether a line is decided again after a buyout at the same visit: a quest's, whose lots are often single pieces, and
// a path line while the town run still lacks units of the item (economy ED5c). Any other line takes one lot a visit
constexpr bool ReopensAfterBuyout(LineOwner owner, bool runLacks)
{
    return owner == LineOwner::Quest || (owner == LineOwner::Path && runLacks);
}

// Economy ED5c: the casts left of a town run once the house gives no more of a reagent: those the units held and still
// planned at a vendor allow. The reagents after it are bought for these alone
constexpr std::uint32_t RunCastsLeft(std::uint32_t casts, std::uint32_t perCast, std::uint64_t held,
                                     std::uint64_t atVendor)
{
    return perCast ? static_cast<std::uint32_t>(std::min<std::uint64_t>(casts, (held + atVendor) / perCast)) : casts;
}

// Economy EC20 (DECISIONS EC.13): the skill path's recipe lines. A recipe its chosen stretch learns from a recipe item
// only the house lists (SkillPath::Purchase of kind learnKind with an item, priced at the item's typical price:
// SkillPathRules.h AuctionRecipeCopper) is one unit of a path line whose worth is the fee the path counted: the climb
// it chose pays that much for the recipe, so the bot pays up to it at its need factor, as for a material the auction
// alone sells (PathLine with no other way). No line for a rank or a trainer's recipe (no item), nor for a recipe the
// bot knows by now (known(spell)), whose item it holds (held(item): bags, bank and mail), whose item asks a standing
// it lacks (usable(item) false, WPC41: the core refuses its use, whoever sold it) or that a spawned vendor stocks for
// gold alone (vendor(item) > 0: the shop buys it, WR14b). payout(item): a unit's vendor payout in copper
template <typename PurchaseList, typename Kind, typename Known, typename Held, typename Usable, typename Payout,
          typename Vendor>
std::vector<BuyLine> RecipeLines(PurchaseList const& needs, Kind learnKind, CopperWeight weight, Known const& known,
                                 Held const& held, Usable const& usable, Payout const& payout, Vendor const& vendor)
{
    std::vector<BuyLine> lines;
    for (auto const& need : needs)
        if (need.kind == learnKind && need.item && need.copper && !known(need.spell) && !held(need.item) &&
            usable(need.item) && !vendor(need.item))
            lines.push_back(PathLine(need.item, 1, need.copper, 0, weight, payout(need.item), 0));
    return lines;
}

// The buy list: the lines with an item, units and a ceiling, in owner order (each owner's own order kept)
inline std::vector<BuyLine> BuyList(std::vector<BuyLine> lines)
{
    lines.erase(std::remove_if(lines.begin(), lines.end(),
                               [](BuyLine const& line) { return !line.item || !line.units || !CeilingOf(line); }),
                lines.end());
    // by owner, the glyphs before the buffs (economy EC62c: a glyph stays, a buff is gone in an hour), a quest's items
    // before the path's materials (the quest ends with them)
    auto const rank = [](LineOwner owner)
    {
        return owner == LineOwner::Glyph   ? 2 * static_cast<int>(LineOwner::Buff) - 1
               : owner == LineOwner::Quest ? 2 * static_cast<int>(LineOwner::Path) - 1
                                           : 2 * static_cast<int>(owner);
    };
    std::stable_sort(lines.begin(), lines.end(),
                     [&rank](BuyLine const& a, BuyLine const& b) { return rank(a.owner) < rank(b.owner); });
    return lines;
}

// The pass of a visit that decides a buy list's line: with the list's first lines, or later, with the gold the gear
// and resale lines left, the glyphs (economy EC62c) and then the buffs and coatings (EC59b)
constexpr int VisitPass(LineOwner owner) { return owner == LineOwner::Glyph ? 1 : owner == LineOwner::Buff ? 2 : 0; }

// The line's copper at its typical unit price (the index's TypicalPrice, known anywhere, WA.4) when that is under the
// ceiling: the market's claim in upkeep's order (UpkeepNeeds::MarketWant); 0 not wanted at that price
inline std::uint64_t TypicalCopper(BuyLine const& line, std::uint32_t typicalUnit)
{
    std::uint64_t const ceiling = CeilingOf(line);
    return typicalUnit && typicalUnit < ceiling ? static_cast<std::uint64_t>(typicalUnit) * line.units : 0;
}

// What the line adds to a stop's worth (WA4b, ErrandSnapshot::AuctionWantedWorth): the ceiling above the typical
// price for the units the spendable gold buys at it
inline std::uint64_t WantedWorth(BuyLine const& line, std::uint32_t typicalUnit, std::uint64_t spendable)
{
    std::uint64_t const ceiling = CeilingOf(line);
    if (!typicalUnit || typicalUnit >= ceiling)
        return 0;
    std::uint64_t const units = std::min<std::uint64_t>(line.units, spendable / typicalUnit);
    return (ceiling - typicalUnit) * units;
}

// The gold the market may spend now: the purse above the reserve, less what claims before it in upkeep's order
// still hold (the use items not bought yet). Open bids are not subtracted: the core takes a bid's copper from the
// purse when it is placed, so the purse already counts them as spent
inline std::uint64_t Spendable(std::uint64_t money, std::uint64_t reserve, std::uint64_t heldBefore)
{
    std::uint64_t const kept = reserve + heldBefore;
    return money > kept ? money - kept : 0;
}

// The bot's open bids: the index's listed auctions whose bidder it is (raw guid), in any house. Once per visit,
// O(listed lines). A held bid on a lot no short list keeps is not seen: the cap limits the bot, the core's own
// checks stay the guard
inline std::uint32_t OpenBids(AuctionIndex::Snapshot const& snapshot, std::uint64_t bidder)
{
    std::uint32_t open = 0;
    for (auto const& [item, entry] : snapshot.items)
        for (AuctionIndex::OfferLine const& line : entry.offers.cheapest)
            open += line.bidder == bidder ? 1 : 0;
    return open;
}

// The house's offers for a line: its lines of this house, without the excluded auctions (the visit passes those the
// core refused on it: gone, the bot's own, out of reach; AuctionFacts has no owner). A line that names an auction
// gets that one only
inline std::vector<OfferInput> OffersFor(AuctionIndex::CurrentOffers const& offers, BuyLine const& line,
                                         std::uint8_t houseId, std::vector<std::uint32_t> const& excluded)
{
    std::vector<OfferInput> inputs;
    for (AuctionIndex::OfferLine const& offer : offers.cheapest)
        if (offer.houseId == houseId && (!line.auctionId || offer.id == line.auctionId) &&
            std::find(excluded.begin(), excluded.end(), offer.id) == excluded.end())
            inputs.push_back({offer, line.units, line.excessUnitWorth});
    return inputs;
}

// One line at the auctioneer: buyout, bid or skip among the house's current offers. `buyer` holds the spendable gold,
// the open bids, the cap, the time and the bot's guid; the line sets the ceiling
inline BuyChoice ChooseLine(AuctionIndex::CurrentOffers const& offers, BuyLine const& line, std::uint8_t houseId,
                            std::vector<std::uint32_t> const& excluded, BuyInput buyer)
{
    buyer.ceilingPerUnit = CeilingOf(line);
    return ChooseBuy(OffersFor(offers, line, houseId, excluded), buyer);
}
}  // namespace AuctionRules

#endif
