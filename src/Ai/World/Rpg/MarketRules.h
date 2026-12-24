/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_MARKETRULES_H
#define _PLAYERBOT_MARKETRULES_H

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include "AuctionConfig.h"
#include "AuctionImperfect.h"
#include "AuctionIndexRules.h"
#include "AuctionPricing.h"

// The market a decision away from the auctioneer sees (auction house plan WA7a, PLAN 3.7, WA.4): per item the index's
// typical price, which a bot knows anywhere, never the current offers, which only the auction visit reads. A path,
// gathering or second-profession computation takes one view when its inputs are built (the published snapshot's
// shared pointer, read on any thread) and asks it per item. The typical price is recent sales, else the standing price
// (AH.2): an item nobody sold or listed long enough to be seen in the window, or no view, is no market; the decision is
// then the vendor-only one (the reference value is not a price anyone paid and is not read here). A standing price
// nobody buys at fetches little: ProceedsEach weighs it by the sale chance, which its unsold hours lower.
// Pure and std only: the selftests build views from their own snapshots.
namespace Market
{
constexpr std::uint32_t MAX_LOT = 20;  // [E] the units a bot lists at once at most: a common material stack

// What one unit is expected to fetch when the bot lists a lot of `lot` units at the typical price (PLAN 3.4, WA.17):
// the ask's expected value, the cut and the deposit taken off and the vendor's price after an expiry counted, over the
// units (AuctionRules::StockWorth on the evidence alone: the sale chance from the item's own record, no current
// offers, no expiries of the bot's own). 0 without a typical price, or when such a listing is not worth more
// than the vendor: the vendor is then the outlet, so a caller takes the larger of this and the vendor's price
inline double ProceedsEach(AuctionIndex::TypicalPrice const& typical, AuctionIndex::Record const& itemRecord,
                           std::uint32_t sellPrice, std::uint32_t lot, AuctionRules::Fees const& fees,
                           AuctionConfig const& config)
{
    if (!typical.unitPrice)
        return 0.0;
    AuctionRules::AskInput in;
    in.count = std::max<std::uint32_t>(lot, 1);
    in.sellPrice = sellPrice;
    in.vendorPayout = static_cast<std::uint64_t>(sellPrice) * in.count;
    in.typical = typical;
    in.itemRecord = itemRecord;
    in.fees = fees;
    return static_cast<double>(AuctionRules::StockWorth(in, config)) / in.count;
}

// What one unit of a product nobody lists is expected to fetch as the first lot of `lot` units its crafter makes for
// sale (AH11g, AH.17, AH.32): the materials' cost per unit raised by the crafter's mark-up is the belief, and the lot
// lists at its floor where no lot stands ahead, so the chance comes from the item's own record alone (no shelf away
// from the auctioneer, R1). 0 where such a lot never lists or its floor lies above that first ask
inline double FirstLotEach(AuctionIndex::Record const& itemRecord, std::uint32_t sellPrice, std::uint64_t materialsEach,
                           std::uint32_t lot, AuctionRules::Fees const& fees, AuctionConfig const& config,
                           std::uint64_t bot, std::uint32_t item)
{
    if (!materialsEach)
        return 0.0;
    AuctionRules::AskInput in;
    in.count = std::max<std::uint32_t>(lot, 1);
    in.sellPrice = sellPrice;
    in.vendorPayout = static_cast<std::uint64_t>(sellPrice) * in.count;
    in.itemRecord = itemRecord;
    in.fees = fees;
    AuctionRules::AsMade(in, materialsEach, true, bot, item);
    std::uint64_t const floor = AuctionRules::Ask(in, config).floor;
    if (floor == AuctionRules::NEVER_LISTS || floor > AuctionRules::BeliefAsk(in, config))
        return 0.0;
    return static_cast<double>(AuctionRules::StockWorth(in, config)) / in.count;
}

// The price the asks buyers left unbought offered (economy EC19, EC.13): the median of their limits per unit, the
// lower of the middle two; 0 without asks
inline std::uint32_t AskedEach(AuctionIndex::UnmetAsks const& asks)
{
    if (asks.limits.empty())
        return asks.topLimit;
    std::vector<std::uint32_t> limits = asks.limits;
    std::size_t const middle = (limits.size() - 1) / 2;
    std::nth_element(limits.begin(), limits.begin() + middle, limits.end());
    return limits[middle];
}

// The units the asks left unbought asked for that the standing offers do not answer (EC19): the offers count against
// them once the cheapest buyout lies at or under the asks' median limit (a lot made for them, the maker's own included,
// stands); an ask a dearer offer left unbought stays open
inline std::uint32_t OpenAskedUnits(AuctionIndex::ItemEntry const& entry)
{
    if (entry.unmet.Empty())
        return 0;
    std::uint32_t const cheapest = entry.offers.cheapestUnitBuyout;
    std::uint32_t const offered = cheapest && cheapest <= AskedEach(entry.unmet) ? entry.offers.units : 0;
    return entry.unmet.units > offered ? entry.unmet.units - offered : 0;
}

// What a product the asks price fetches a unit as a made lot's first ask (EC47, AuctionRules::AsMade): the asks'
// median limit (AskedEach, as SaleProceeds reads them) where open asks stand and no sale in the window priced it
// (View::PricedByAsks without the vendor's items, which are never made for sale); 0 otherwise
inline std::uint32_t AsksPriceEach(AuctionIndex::ItemEntry const* entry)
{
    return entry && OpenAskedUnits(*entry) && !entry->typical.sample ? AskedEach(entry->unmet) : 0;
}

// The least a seller believes a unit of an item is worth under economy EC53's rule (EC.21; AuctionRules::AskInput::
// askedEach), read by the market simulation alone: the asks' median limit while asks stand that no offer answers, sold
// before or not; 0 otherwise
inline std::uint32_t OpenAsksEach(AuctionIndex::ItemEntry const* entry)
{
    return entry && OpenAskedUnits(*entry) ? AskedEach(entry->unmet) : 0;
}

struct View
{
    std::shared_ptr<AuctionIndex::Snapshot const> snapshot;  // null: no market
    AuctionRules::Fees fees;  // the house a bot would sell at: the shared house's row (7, WA.9)
    AuctionConfig config;     // the poster's steps, limit and chances
    std::function<std::uint32_t(std::uint32_t)> lotOf;  // the units of an item listed at once (its stack); empty: 1
    std::function<bool(std::uint32_t)> vendorOnly{};    // an item never listed (AuctionRules::IsWhiteGear); empty: none
    // Profession coverage WPC18: per disenchant group (an item's DisenchantID), the lowest typical unit price of a
    // green of the group in the snapshot (SkillPathLive.cpp GreenPrices, once per snapshot); null: none
    std::shared_ptr<std::unordered_map<std::uint32_t, std::uint32_t> const> greens{};
    // Economy EC53: what a unit is expected to fetch follows the asks no offer answers (ProceedsOf). Only
    // the market simulation sets it
    bool sellersSeeAsks{false};

    [[nodiscard]] bool Empty() const { return !snapshot || snapshot->items.empty(); }

    // The units of an item listed at once: its stack, at most MAX_LOT
    [[nodiscard]] std::uint32_t LotOf(std::uint32_t item) const
    {
        return lotOf ? std::clamp<std::uint32_t>(lotOf(item), 1, MAX_LOT) : 1;
    }

    [[nodiscard]] AuctionIndex::TypicalPrice Typical(std::uint32_t item) const
    {
        AuctionIndex::ItemEntry const* entry = snapshot ? snapshot->Find(item) : nullptr;
        return entry ? entry->typical : AuctionIndex::TypicalPrice{};
    }

    // The material rules' auction source (Materials::Bot::auctionCopper): per unit, the typical price a buyer pays;
    // 0 for an item without one; empty without a market
    [[nodiscard]] std::function<std::uint32_t(std::uint32_t)> BuyCopperOf() const
    {
        if (Empty())
            return {};
        return [prices = snapshot](std::uint32_t item)
        {
            AuctionIndex::ItemEntry const* entry = prices->Find(item);
            return entry ? entry->typical.unitPrice : 0u;
        };
    }

    // The material rules' bought green (Materials::Bot::greenCopper, WPC18): per disenchant group, the lowest typical
    // price of its greens; 0 for a group without one; empty without a market
    [[nodiscard]] std::function<std::uint32_t(std::uint32_t)> GreenCopperOf() const
    {
        if (Empty() || !greens || greens->empty())
            return {};
        return [prices = greens](std::uint32_t group)
        {
            auto const found = prices->find(group);
            return found == prices->end() ? 0u : found->second;
        };
    }

    // The sale side (PLAN 3.7): what one unit of an item is expected to fetch listed (ProceedsEach) in a lot of its
    // stack, at most MAX_LOT; 0 without a market or a typical price, when the vendor pays as much, or for an item never
    // listed. Yields carry it as Gather::Yield::otherCopper, the disenchant outlet as its other buyer's price. With
    // sellersSeeAsks at least what a lot for the open asks fetches at their price (AskedOf), as the seller believes it
    [[nodiscard]] double ProceedsOf(std::uint32_t item, std::uint32_t sellPrice) const
    {
        AuctionIndex::ItemEntry const* entry = Empty() ? nullptr : snapshot->Find(item);
        if (!entry || (vendorOnly && vendorOnly(item)))
            return 0.0;
        double const typical = ProceedsEach(entry->typical, entry->record, sellPrice, LotOf(item), fees, config);
        return sellersSeeAsks ? std::max(typical, AskedOf(item, sellPrice)) : typical;
    }

    // A product without a typical price (AH11g): what one unit fetches as a crafter's first lot of it (FirstLotEach,
    // `bot` the crafter's draws) at its own record; 0 without a market, for a priced item or one never listed
    [[nodiscard]] double FirstLotOf(std::uint32_t item, std::uint32_t sellPrice, std::uint64_t materialsEach,
                                    std::uint64_t bot) const
    {
        if (Empty() || (vendorOnly && vendorOnly(item)) || Typical(item).unitPrice)
            return 0.0;
        AuctionIndex::ItemEntry const* entry = snapshot->Find(item);
        return FirstLotEach(entry ? entry->record : AuctionIndex::Record{}, sellPrice, materialsEach, LotOf(item), fees,
                            config, bot, item);
    }

    // Economy EC19 (EC.13): the units the asks buyers left unbought (EC39's) still ask for: 0 without a market or an
    // entry (OpenAskedUnits)
    [[nodiscard]] std::uint32_t OpenAsks(std::uint32_t item) const
    {
        AuctionIndex::ItemEntry const* entry = Empty() ? nullptr : snapshot->Find(item);
        return entry ? OpenAskedUnits(*entry) : 0;
    }

    // An item buyers want (EC19): asks they left unbought that no offer answers yet, or a sale in the window (its
    // typical price's sales or its own record's); a product with neither is not made for sale
    [[nodiscard]] bool Wanted(std::uint32_t item) const
    {
        AuctionIndex::ItemEntry const* entry = Empty() ? nullptr : snapshot->Find(item);
        return entry && (OpenAskedUnits(*entry) || entry->typical.sample || entry->record.sales > 0.0);
    }

    // An item priced by its asks (EC19): open asks stand and no sale in the window priced it; the lot then follows the
    // asks
    [[nodiscard]] bool PricedByAsks(std::uint32_t item) const
    {
        AuctionIndex::ItemEntry const* entry = Empty() ? nullptr : snapshot->Find(item);
        return entry && OpenAskedUnits(*entry) && !entry->typical.sample && !(vendorOnly && vendorOnly(item));
    }

    // The units the open asks ask for, at most MAX_LOT: a lot made for them; 0 without open asks
    [[nodiscard]] std::uint32_t AskedLot(std::uint32_t item) const { return std::min(OpenAsks(item), MAX_LOT); }

    // What one unit of a lot made for the asks fetches (EC19): ProceedsEach at the asks' median limit as the price, in
    // a lot of the units asked, the chance from the item's own record; 0 without open asks or for a vendor's item.
    // Read beside the typical price while open asks stand (a product that sold once is still asked for by the buyers
    // left)
    [[nodiscard]] double AskedOf(std::uint32_t item, std::uint32_t sellPrice) const
    {
        AuctionIndex::ItemEntry const* entry = Empty() ? nullptr : snapshot->Find(item);
        if (!entry || !OpenAskedUnits(*entry) || (vendorOnly && vendorOnly(item)))
            return 0.0;
        AuctionIndex::TypicalPrice asked;
        asked.unitPrice = AskedEach(entry->unmet);
        return ProceedsEach(asked, entry->record, sellPrice, AskedLot(item), fees, config);
    }

    // A disenchant's or a craft's yield (economy 2 ED2a, EC.19): dust and essences are worth what their buyers' asks
    // pay, so the larger of a listing's proceeds and the open asks', whatever sellersSeeAsks says
    [[nodiscard]] double YieldProceedsOf(std::uint32_t item, std::uint32_t sellPrice) const
    {
        return std::max(ProceedsOf(item, sellPrice), AskedOf(item, sellPrice));
    }

    // What one unit fetches at best: the vendor's price or a listing's proceeds (the skill path's income term)
    [[nodiscard]] double SaleOf(std::uint32_t item, double vendorCopper) const
    {
        if (Empty())
            return vendorCopper;
        return std::max(vendorCopper, ProceedsOf(item, static_cast<std::uint32_t>(std::max(vendorCopper, 0.0))));
    }
};
}  // namespace Market

#endif
