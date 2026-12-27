/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_VENDORBUYRULES_H
#define _PLAYERBOT_VENDORBUYRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "AuctionBuyList.h"
#include "BuyPriceRules.h"
#include "GearWorthRules.h"
#include "ScrollWorthRules.h"

// The one buy list of a vendor visit (consolidation 4 CN.91): which line comes next and how much gold it may take. A
// purchase changes the gold, the worn gear and the bags, so the list is never filled ahead: each line is read when its
// turn comes. A Source reads the lines and buys them: the live one is NewRpgVendorBuy.cpp, the selftest's
// (tests/vendor-buy-selftest.cpp) a drawn one. Player-free
namespace VendorBuy
{
enum class Need : std::uint8_t
{
    Stock,    // the supplies and tools of the trip's needs
    Mount,    // the riding need's mount
    PvpGear,  // the PvP set's picks; the world thread buys them
    Token,    // a piece paid in objective tokens
    Bag,      // the planner's ordered bag
    Gear,     // the upgrade worth most above its price, asked again after each piece
    Enchant,  // one enchanting item or gem a visit
    Shelf,    // what a quest in the log uses, a material the bot's professions lack, a hunter's quiver
    Craft     // the reagents of the town run's craft
};

// The order of the purchases, after the repair (CN.91).
// OPEN 1 (CN22c, the user): CN.91 does not place Need::Shelf. Its place is its position here and nowhere else
constexpr std::array<Need, 9> BUY_ORDER = {Need::Stock, Need::Mount,   Need::PvpGear, Need::Token, Need::Bag,
                                           Need::Gear,  Need::Enchant, Need::Shelf,   Need::Craft};

// OPEN 2 (CN22c, the user): the gold craft material may take, `kept` the copper the bot's needs keep in the purse.
// No limit would be: return money
inline std::uint64_t CraftShare(std::uint64_t money, std::uint64_t kept)
{
    return AuctionRules::Spendable(money, kept, 0);
}

// A bot with less gold buys no gear, enchant or shelf item: 10 silver
constexpr std::uint64_t MIN_BALANCE = 1000;

constexpr bool WantsBalance(Need need) { return need == Need::Gear || need == Need::Enchant || need == Need::Shelf; }

// Purchases of one consumable shelf item a visit; any other is bought once
constexpr std::uint32_t SHELF_CONSUMABLE_BUYS = 10;

// One line of the list
struct Line
{
    Need need{Need::Stock};
    std::uint32_t item{0};
    std::uint32_t wanted{1};    // lots the need asks for
    std::uint32_t lots{1};      // lots the share pays, at most `wanted`
    std::uint32_t buyPrice{0};  // the item's price of one lot, before the discount; 0 when no gold is charged
    float discount{1.0f};       // the vendor's reputation discount
    std::uint64_t share{0};     // the gold the line may take
    bool otherCurrency{false};  // paid in honor, points or tokens: the buyer checks them, no gold share applies
    std::size_t row{0};         // the source's own row
};

// The core's price of the lots (Player::BuyItemFromVendorSlot): one discount on the whole purchase, rounded down
inline std::uint64_t PriceOf(Line const& line, std::uint32_t lots)
{
    std::uint64_t const full = static_cast<std::uint64_t>(line.buyPrice) * lots;
    // Beyond the core's money limit, which it sells no such amount for
    if (full > std::numeric_limits<std::uint32_t>::max())
        return full;
    return BuyPriceRules::GoldCharged(static_cast<std::uint32_t>(full), line.discount, false, false);
}

// The most lots the gold pays, at most those wanted
inline std::uint32_t LotsWithin(Line const& line, std::uint64_t gold)
{
    std::uint32_t lots = line.wanted;
    while (lots && PriceOf(line, lots) > gold)
        --lots;
    return lots;
}

// Walks the list once at one vendor. A Source has:
//   std::uint64_t Money(), Kept()             the purse; the copper the needs keep in it, as they are now
//   std::size_t Rows(Need)                    reads a need's rows once (every need but Gear and Enchant)
//   std::uint32_t Times(Need, row)            purchases of the row, one line each
//   std::optional<Line> Read(Need, row)       the row's line now, none when it is not wanted. The share is the source's
//                                             for Stock, Mount and Shelf, the walk's for the other needs
//   bool Buy(Line const&)                     the purchase with its rows; false when it failed
//   void Short(Line const&)                   the share pays no lot
//   std::vector<GearWorth::Offer> GearOffers()
//   std::array<std::vector<GearWorth::Offer>, 2> EnchantOffers(spendable)    worn pieces', the stored set's
//   bool BuyOffer(Need, GearWorth::Offer const&, spendable)
//   void GearRefused(offers, refusals, spendable)
template <typename Source>
class Walk
{
public:
    explicit Walk(Source& source) : _source(source) {}

    void Run(std::span<Need const> order = BUY_ORDER)
    {
        for (Need const need : order)
        {
            if (WantsBalance(need) && !Balanced())
                continue;
            if (need == Need::Gear)
                Gear();
            else if (need == Need::Enchant)
                Enchant();
            else
                Rows(need);
        }
    }

private:
    // Asked once, at the first need that wants it
    bool Balanced()
    {
        if (!_balanced)
            _balanced = _source.Money() >= MIN_BALANCE;
        return *_balanced;
    }

    // What the needs keep, read once after the bag for all that follows
    std::uint64_t Kept()
    {
        if (!_kept)
            _kept = _source.Kept();
        return *_kept;
    }

    std::uint64_t ShareOf(Line const& line)
    {
        std::uint64_t const money = _source.Money();
        switch (line.need)
        {
            case Need::Bag:
                return AuctionRules::Spendable(money, _source.Kept(), 0);
            case Need::Craft:
                return CraftShare(money, Kept());
            default:
                return std::min(line.share, money);
        }
    }

    void Rows(Need need)
    {
        std::size_t const rows = _source.Rows(need);
        for (std::size_t row = 0; row < rows; ++row)
            for (std::uint32_t left = _source.Times(need, row); left; --left)
            {
                std::optional<Line> line = _source.Read(need, row);
                if (!line)
                    break;
                if (!line->otherCurrency)
                {
                    line->share = ShareOf(*line);
                    line->lots = LotsWithin(*line, line->share);
                    if (!line->lots)
                    {
                        _source.Short(*line);
                        break;
                    }
                }
                if (!_source.Buy(*line))
                    break;
            }
    }

    void DropFailed(std::vector<GearWorth::Offer>& offers) const
    {
        std::erase_if(offers, [this](GearWorth::Offer const& offer)
                      { return std::find(_failed.begin(), _failed.end(), offer.item) != _failed.end(); });
    }

    void Gear()
    {
        std::uint32_t filled = 0;  // one bit per equipment slot a purchase of the visit fills
        while (true)
        {
            std::vector<GearWorth::Offer> offers = _source.GearOffers();
            DropFailed(offers);
            std::erase_if(offers, [filled](GearWorth::Offer const& offer) { return offer.slots & filled; });
            if (offers.empty())
                return;
            std::uint64_t const spendable = AuctionRules::Spendable(_source.Money(), Kept(), 0);
            std::size_t const best = GearWorth::BestBuy(offers, filled, spendable);
            if (best == GearWorth::NO_OFFER)
            {
                _source.GearRefused(offers, GearWorth::Refusals(offers, filled, 0), spendable);
                return;
            }
            if (_source.BuyOffer(Need::Gear, offers[best], spendable))
                filled |= offers[best].slots;
            else
                _failed.push_back(offers[best].item);
        }
    }

    void Enchant()
    {
        while (true)
        {
            std::uint64_t const spendable = AuctionRules::Spendable(_source.Money(), Kept(), 0);
            std::array<std::vector<GearWorth::Offer>, 2> offers = _source.EnchantOffers(spendable);
            for (std::vector<GearWorth::Offer>& body : offers)
                DropFailed(body);
            ScrollWorth::Ordered const best = ScrollWorth::PickInOrder(offers[0], offers[1], spendable);
            if (best.offer == GearWorth::NO_OFFER)
                return;
            GearWorth::Offer const& offer = offers[best.stored ? 1 : 0][best.offer];
            // The piece reads free until the buff tick puts the item on: one purchase a visit
            if (_source.BuyOffer(Need::Enchant, offer, spendable))
                return;
            _failed.push_back(offer.item);
        }
    }

    Source& _source;
    std::optional<bool> _balanced;
    std::optional<std::uint64_t> _kept;
    std::vector<std::uint32_t> _failed;  // gear and enchanting items the vendor did not hand over
};
}  // namespace VendorBuy

#endif
