/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GuildGiftVisit.h"

#include <algorithm>
#include <memory>

#include "AuctionBuyList.h"
#include "AuctionIndex.h"
#include "AuctionPricing.h"
#include "AuctionVisit.h"
#include "BankMailService.h"
#include "BankMailState.h"
#include "BotTraitMgr.h"
#include "GameTime.h"
#include "GuildBook.h"
#include "GuildGiftRules.h"
#include "GuildOrderBoard.h"
#include "GuildOrderWork.h"
#include "ItemTemplate.h"
#include "MailRules.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "UpkeepNeedRules.h"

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

bool HasToGive(Player* bot, GuildOrderRules::Order const& gift)
{
    if (Guilds::MailableInBags(bot, gift.item) >= gift.units)
        return true;
    // Read now: a buyout of this visit lies there already
    BankMail::MailKnowledge mail;
    BankMail::ReadMailUnits(bot, mail);
    return BankMail::UnitsOf(mail.units, gift.item) >= gift.units;
}
}  // namespace

void Guilds::TellMountGold(Player const* bot, UpkeepNeeds::NeedList const& needs)
{
    // No rank at all: the list was made without the riding trainers
    if (needs.ranks.empty() || !IsInBotGuild(bot))
        return;

    uint32 const guid = bot->GetGUID().GetCounter();
    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = OrdersOf(guid);
    GuildGiftRules::MountFacts facts;
    if (UpkeepNeeds::RankValue const* const rank = UpkeepNeeds::UnpaidFirstRank(needs))
    {
        facts.firstRank = true;
        facts.hadGold = orders->mountGold > 0;
        facts.level = bot->GetLevel();
        facts.reqLevel = rank->reqLevel;
        facts.price = static_cast<uint32>(rank->Price());
        facts.savings = rank->savings;
    }
    uint32 const missing = GuildGiftRules::MissingForMount(facts);

    auto const open = std::find_if(orders->asked.begin(), orders->asked.end(), &GuildOrderRules::IsGoldGift);
    if (open != orders->asked.end() ? missing < open->money : missing && MayAskForGift(bot))
        GuildBook::Instance().PushGiftWord({.bot = guid, .mount = missing});
}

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

std::optional<Guilds::GiftBuyout> Guilds::NextGiftBuyout(Player* bot, BankMail::AuctionVisitData const& visit,
                                                         AuctionIndex::Snapshot const& index, uint8 houseId)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    auto const listed = [](std::vector<uint32> const& ids, uint32 id)
    { return std::find(ids.begin(), ids.end(), id) != ids.end(); };
    std::shared_ptr<GuildOrderRules::BotOrders const> const orders = OrdersOf(guid);
    auto const gift = std::find_if(orders->toMake.begin(), orders->toMake.end(),
                                   [&visit, &listed](GuildOrderRules::Order const& order)
                                   {
                                       return order.kind == GuildOrderRules::Kind::Gift && order.item &&
                                              order.state == GuildOrderRules::State::Asked &&
                                              (visit.only.empty() || listed(visit.only, order.item));
                                   });
    ItemTemplate const* proto = gift != orders->toMake.end() ? sObjectMgr->GetItemTemplate(gift->item) : nullptr;
    if (!proto || HasToGive(bot, *gift))
        return std::nullopt;

    int64 const now = static_cast<int64>(GameTime::GetGameTime().count());
    // The seen lot stands while the index lists it for this item at its price: after a restart the core gives the ids
    // of ended auctions out again, so the id alone may name another thing. The index lists an item's cheapest lots
    // only: one pushed out of it since counts as gone
    bool seenStands = false;
    std::vector<GuildGiftRules::Lot> others;
    if (AuctionIndex::ItemEntry const* entry = index.Find(gift->item))
        for (AuctionIndex::OfferLine const& lot : entry->offers.cheapest)
        {
            if (lot.houseId != houseId || lot.count != gift->units || lot.endTime < now ||
                listed(visit.refusedAuctions, lot.id) || AuctionIndex::Gone(lot.id))
                continue;
            if (lot.id == gift->auction && lot.buyout == gift->money)
                seenStands = true;
            // A piece with a random suffix may be no upgrade with another one, and only its receiver's own thread can
            // judge that: such a piece is the seen lot or none
            else if (!proto->RandomProperty && !proto->RandomSuffix)
                others.push_back({lot.id, lot.buyout});
        }

    GuildGiftRules::Lot const lot =
        GuildGiftRules::PickLot(*gift, seenStands, others, AuctionRules::Spendable(bot->GetMoney(), visit.kept, 0),
                                orders->given.Today(static_cast<uint32>(now)),
                                BotTraitMgr::instance().Trait(guid, TraitRules::Trait::Generosity));
    if (!lot.auction)
    {
        GuildBook::Instance().TellOrder(gift->id, guid, GuildOrderRules::Event::GaveUp);
        return std::nullopt;
    }
    return GiftBuyout{gift->item, lot.auction, lot.price, gift->money};
}

void Guilds::NoteGiftPaid(Player const* bot, uint64 copper)
{
    GuildBook::Instance().PushGiftWord({.bot = bot->GetGUID().GetCounter(), .paid = copper + BankMail::POSTAGE_COPPER});
}
