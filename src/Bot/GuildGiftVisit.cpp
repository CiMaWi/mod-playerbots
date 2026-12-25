/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildGiftVisit.h"

#include <algorithm>
#include <memory>

#include "AuctionIndex.h"
#include "AuctionPricing.h"
#include "AuctionVisit.h"
#include "GameTime.h"
#include "GuildBook.h"
#include "GuildGiftRules.h"
#include "GuildOrderBoard.h"
#include "Player.h"

namespace
{
bool IsInBotGuild(Player const* bot) { return bot->GetGuildId() && Guilds::View()->contains(bot->GetGuildId()); }

// What the thing may cost. The bot's own shortage of gold does not count, as it is not the bot that pays: its line's
// ceiling as with its reserve full
uint64 GiftCeiling(AuctionRules::BuyLine const& line)
{
    AuctionRules::CeilingInput input = line.ceiling;
    if (input.factor <= 0.0f)
        return 0;
    if (input.gettingValue >= 0.0)
        input.gettingValue /= input.factor;
    input.factor = 1.0f;
    return AuctionRules::Ceiling(input);
}
}  // namespace

bool Guilds::MayAskForGift(Player const* bot)
{
    if (!IsInBotGuild(bot))
        return false;

    GuildOrderRules::AskFacts facts;
    facts.kind = GuildOrderRules::Kind::Gift;
    GuildOrderRules::AddOwnOrders(facts, *OrdersOf(bot->GetGUID().GetCounter()), 0,
                                  static_cast<uint32>(GameTime::GetGameTime().count()));
    return facts.openOfAsker < GuildOrderRules::AskerMostOpen(facts.kind) &&
           facts.sinceUnfilled >= GuildOrderRules::ASK_AGAIN_AFTER;
}

void Guilds::AskForGift(Player const* bot, AuctionIndex::Snapshot const& index, uint8 houseId,
                        std::vector<AuctionRules::BuyLine> const& wanted, uint64 spendable)
{
    if (wanted.empty() || !MayAskForGift(bot))
        return;

    uint64 const ownGuid = bot->GetGUID().GetRawValue();
    int64 const now = static_cast<int64>(GameTime::GetGameTime().count());
    AuctionMemory::SellerMemory const memory = AuctionMemory::MemoryOf(bot->GetGUID().GetCounter());
    std::vector<GuildGiftRules::Offer> offers;
    for (AuctionRules::BuyLine const& line : wanted)
    {
        AuctionIndex::ItemEntry const* entry = index.Find(line.item);
        // It may lead a bid on one, or have it on order
        if (!entry || !AuctionRules::LineAfterBids(line, entry->offers, ownGuid).units)
            continue;

        AuctionIndex::OfferLine const* cheapest = nullptr;
        for (AuctionIndex::OfferLine const& lot : entry->offers.cheapest)
        {
            bool const own =
                std::any_of(memory.listings.begin(), memory.listings.end(),
                            [&lot](AuctionMemory::Listing const& listing) { return listing.auctionId == lot.id; });
            if ((!line.auctionId || line.auctionId == lot.id) && lot.houseId == houseId && lot.buyout &&
                lot.count == 1 && lot.endTime >= now && !own && !AuctionIndex::Gone(lot.id) &&
                (!cheapest || lot.buyout < cheapest->buyout))
                cheapest = &lot;
        }
        if (cheapest && cheapest->buyout <= GiftCeiling(line))
            offers.push_back({cheapest->id, line.item, 1, cheapest->buyout, static_cast<float>(line.ceiling.worthValue),
                              line.owner == AuctionRules::LineOwner::Bag    ? GuildGiftRules::Thing::Bag
                              : line.owner == AuctionRules::LineOwner::Gear ? GuildGiftRules::Thing::Gear
                                                                            : GuildGiftRules::Thing::Other});
    }

    if (GuildGiftRules::Offer const* offer = GuildGiftRules::PickOffer(offers, spendable))
        GuildBook::Instance().PushGiftWord({.bot = bot->GetGUID().GetCounter(), .wants = *offer});
}

void Guilds::TellSpareGold(Player const* bot, uint64 spare)
{
    if (IsInBotGuild(bot))
        GuildBook::Instance().PushGiftWord({.bot = bot->GetGUID().GetCounter(), .spare = spare});
}
