/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MailRulesInput.h"

#include <algorithm>
#include <optional>

#include "AiObjectContext.h"
#include "BankMailConfig.h"
#include "GameTime.h"
#include "GuildBankStore.h"
#include "GuildOrderWork.h"
#include "ItemAnswerLive.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "ItemWorthRules.h"
#include "Mail.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "RandomPlayerbotMgr.h"
#include "RoomCandidates.h"

namespace BankMail
{
namespace
{
bool IsPlainBag(Bag const* bag)
{
    return bag && bag->GetTemplate()->Class == ITEM_CLASS_CONTAINER &&
           bag->GetTemplate()->SubClass == ITEM_SUBCLASS_CONTAINER;
}

void AddStackRoom(BagSpace& space, Item const* item)
{
    if (!item)
    {
        ++space.freeSlots;
        return;
    }

    uint32 const stackMax = item->GetTemplate()->GetMaxStackSize();
    if (stackMax <= item->GetCount())
        return;

    uint32 const entry = item->GetEntry();
    auto stack = std::find_if(space.stackRoom.begin(), space.stackRoom.end(),
                              [entry](StackRoom const& room) { return room.entry == entry; });
    if (stack == space.stackRoom.end())
        space.stackRoom.push_back({entry, stackMax - item->GetCount()});
    else
        stack->room += stackMax - item->GetCount();
}

// reader: of a bot that keeps its possessions; its items' worth is the item answer's. The others keep the worth by
// usage
MailItemIn ReadMailItem(PlayerbotAI* botAI, ObjectGuid::LowType itemGuid, Item* item, float sellMultiplier,
                        std::optional<ItemAnswer::LiveReader>& reader)
{
    Player* bot = botAI->GetBot();
    ItemTemplate const* proto = item->GetTemplate();
    MailItemIn in;
    in.itemGuid = itemGuid;
    in.entry = proto->ItemId;
    in.count = std::max<uint32>(item->GetCount(), 1);
    in.stackMax = std::max<uint32>(proto->GetMaxStackSize(), 1);
    // Which items go first is still the usage's word. Not the item answer's: that a carried unit is kept does not make
    // one more of it priceless
    ItemUsage const usage = ItemUsageValue::WithoutAnswer(botAI, std::to_string(proto->ItemId));
    in.worth = ItemUsageValue::ItemWorth(proto, usage, in.count, sellMultiplier);
    // R6: the core's own test (MaxCount, item limit category); the Item* overload excludes the item itself
    in.untakeable = bot->CanTakeMoreSimilarItems(item) != EQUIP_ERR_OK;
    // Upgrades, quest and kept items go first
    in.priority = in.worth == WorldTravel::WORTH_PRICELESS;
    if (reader)
        in.worth = WorldTravel::WorthOfUnits(*reader, proto->ItemId, item->GetItemRandomPropertyId(), in.count, true);
    else if (in.priority)
    {
        // Their worth stays finite so the seen worth stays a real number
        // A consumable demand lists is worth demand's worth per unit to the bot (item use WI9b)
        uint32 const demandEach =
            proto->Class == ITEM_CLASS_CONSUMABLE ? ItemUse::DemandWorthEach(botAI, proto->ItemId) : 0;
        in.worth = WorldTravel::ItemWorth(WorldTravel::SpaceClass::Use, proto->SellPrice,
                                          static_cast<uint32>(std::max<int32>(proto->BuyPrice, 0)), in.count,
                                          sellMultiplier, 0, demandEach);
    }
    return in;
}
}  // namespace

// Mail list read: the bot's own map thread or the world thread only (see BankMailState.h)
std::vector<MailIn> BuildMailIn(PlayerbotAI* botAI)
{
    std::vector<MailIn> mails;
    Player* bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot)
        return mails;

    time_t const now = GameTime::GetGameTime().count();
    float const sellMultiplier = static_cast<float>(sRandomPlayerbotMgr.GetSellMultiplier(bot));
    // One pass over the bags and bank for the whole list, made for its first item
    std::optional<ItemAnswer::LiveReader> reader;
    for (Mail const* mail : bot->GetMails())
    {
        if (mail->state == MAIL_STATE_DELETED || now > mail->expire_time)
            continue;

        MailIn in;
        in.id = mail->messageID;
        in.delivered = now >= mail->deliver_time;
        in.cod = mail->COD > 0;
        in.unread = !(mail->checked & MAIL_CHECK_MASK_READ);
        in.hasText = (mail->checked & MAIL_CHECK_MASK_HAS_BODY) != 0;
        in.money = mail->money;
        GuildOrderRules::MailRead const read = Guilds::ReadOrderMail(bot, mail);
        in.orderPending = read.step == GuildOrderRules::MailStep::Tell;
        in.orderOver = read.step == GuildOrderRules::MailStep::SendBack;
        in.order = read.tell ? read.order : 0;
        bool unresolved = false;
        for (MailItemInfo const& info : mail->items)
        {
            Item* item = bot->GetMItem(info.item_guid);
            if (!item)
            {
                unresolved = true;
                break;
            }
            if (!reader && botAI->KeepsPossessions())
                reader.emplace(botAI);
            in.items.push_back(ReadMailItem(botAI, info.item_guid, item, sellMultiplier, reader));
        }
        // A mail whose item the core did not load would look empty and be deleted with it: the bot does not see it
        if (!unresolved)
            mails.push_back(std::move(in));
    }
    return mails;
}

BagSpace BuildBagSpace(Player* bot)
{
    BagSpace space;
    if (!bot)
        return space;

    for (uint8 slot = INVENTORY_SLOT_ITEM_START; slot < INVENTORY_SLOT_ITEM_END; ++slot)
        AddStackRoom(space, bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot));
    for (uint8 bagSlot = INVENTORY_SLOT_BAG_START; bagSlot < INVENTORY_SLOT_BAG_END; ++bagSlot)
    {
        Bag const* bag = bot->GetBagByPos(bagSlot);
        if (!IsPlainBag(bag))
            continue;
        for (uint32 slot = 0; slot < bag->GetBagSize(); ++slot)
            AddStackRoom(space, bag->GetItemByPos(static_cast<uint8>(slot)));
    }
    return space;
}

MailOptions BuildMailOptions(std::vector<uint32_t> const& uniqueMails)
{
    MailOptions options;
    options.mailsPerVisit = sPlayerbotAIConfig.BankMail.MailsPerVisit;
    options.uniqueMails = uniqueMails;
    return options;
}

std::vector<SendItemIn> BuildSendIn(PlayerbotAI* botAI, MailSendOrder const& order)
{
    Player const* bot = botAI->GetBot();
    std::vector<SendItemIn> items;
    items.reserve(order.items.size());
    for (uint32 const itemGuid : order.items)
    {
        SendItemIn& in = items.emplace_back();
        Item const* item = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
        // The core would take worn and banked items too; an order is for the bags
        in.held = item && Player::IsInventoryPos(item->GetBagSlot(), item->GetSlot());
        if (!in.held)
            continue;
        in.entry = item->GetEntry();
        in.count = item->GetCount();
        in.free = order.order ? Guilds::MailUnitsFor(botAI, order.order, order.receiver, in.entry)
                              : GuildBankStore::FreeInBags(bot, in.entry);
        // The core's own tests (WorldSession::HandleSendMail)
        in.bound = !item->CanBeTraded(true) || item->GetTemplate()->HasFlag(ITEM_FLAG_CONJURED) ||
                   item->GetUInt32Value(ITEM_FIELD_DURATION);
    }
    return items;
}
}  // namespace BankMail
