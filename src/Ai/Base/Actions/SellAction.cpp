/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "SellAction.h"

#include <algorithm>
#include <map>

#include "AuctionPricing.h"
#include "BankRulesInput.h"
#include "ChatHelper.h"
#include "Event.h"
#include "EventLog.h"
#include "GuildBankStore.h"
#include "GuildOrderBoard.h"
#include "InventorySlots.h"
#include "ItemPackets.h"
#include "ItemUsageValue.h"
#include "ItemVisitors.h"
#include "PlaceFeed.h"
#include "PlannerService.h"
#include "Playerbots.h"
#include "ProfessionRules.h"

namespace
{
// A vendor buys what the item usage sells, at a vendor or the auction house, when it pays for it: an item no vendor
// pays for may still be auction stock (AuctionRules::MayBeStock, profession coverage WPC32)
bool MarkedForSale(ItemUsage usage, ItemTemplate const* proto)
{
    return AuctionRules::VendorBuys(usage == ITEM_USAGE_VENDOR || usage == ITEM_USAGE_AH, proto->SellPrice);
}

class CarriedItemsVisitor : public IterateItemsVisitor
{
public:
    bool Visit(Item* item) override
    {
        items.push_back(item);
        return true;
    }

    std::vector<Item*> items;
};

// The sale's word for what the item answer keeps
WorldTravel::SaleKeep WordOf(std::optional<ItemAnswer::Claim> why)
{
    using ItemAnswer::Claim;
    using WorldTravel::SaleKeep;
    if (!why)
        return SaleKeep::Untouchable;

    switch (*why)
    {
        case Claim::Order:
            return SaleKeep::Ordered;
        case Claim::Quest:
            return SaleKeep::Quest;
        case Claim::Reagent:
            return SaleKeep::Reagent;
        case Claim::Provision:
        case Claim::Ammo:
        case Claim::PetFood:
        case Claim::Potion:
        case Claim::NoPlanStacks:
            return SaleKeep::Stock;
        case Claim::GuildBank:
            return SaleKeep::Marked;
        case Claim::Path:
        case Claim::SaleCraft:
        case Claim::SaleInput:
        case Claim::TownRun:
            return SaleKeep::Plan;
        case Claim::GearLater:
        case Claim::RecipeLater:
        case Claim::WeaponToLearn:
            return SaleKeep::Later;
        case Claim::Gear:
        case Claim::Socket:
        case Claim::Glyph:
        case Claim::Token:
        case Claim::Tool:
            return SaleKeep::Own;
    }
    return SaleKeep::Untouchable;
}
}  // namespace

class SellItemsVisitor : public IterateItemsVisitor
{
public:
    SellItemsVisitor(SellAction* action) : IterateItemsVisitor(), action(action) {}

    bool Visit(Item* item) override
    {
        action->Sell(item);
        return true;
    }

private:
    SellAction* action;
};

class SellQualityItemsVisitor : public SellItemsVisitor
{
public:
    SellQualityItemsVisitor(SellAction* action, uint32 maxQuality, bool allClasses)
        : SellItemsVisitor(action), maxQuality(maxQuality), allClasses(allClasses)
    {
    }

    bool Visit(Item* item) override
    {
        ItemTemplate const* proto = item->GetTemplate();
        if (proto->Quality > maxQuality)
            return true;

        if (IsTool(proto))
            return true;

        if (!allClasses && proto->Quality > ITEM_QUALITY_POOR && !IsEquipment(proto))
            return true;

        return SellItemsVisitor::Visit(item);
    }

private:
    static bool IsEquipment(ItemTemplate const* proto)
    {
        return proto->Class == ITEM_CLASS_ARMOR || proto->Class == ITEM_CLASS_WEAPON;
    }

    // A profession tool (ProfessionRules, whatever its item class), or a misc weapon or pole of any kind
    static bool IsTool(ItemTemplate const* proto)
    {
        if (ProfessionRules::IsProfessionTool(proto->ItemId, proto->TotemCategory != 0))
            return true;

        return proto->Class == ITEM_CLASS_WEAPON &&
               (proto->SubClass == ITEM_SUBCLASS_WEAPON_MISC || proto->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE);
    }

    uint32 maxQuality;
    bool allClasses;
};

class SellVendorItemsVisitor : public SellItemsVisitor
{
public:
    SellVendorItemsVisitor(SellAction* action, AiObjectContext* con) : SellItemsVisitor(action) { context = con; }

    AiObjectContext* context;

    bool Visit(Item* item) override
    {
        ItemUsage usage = context->GetValue<ItemUsage>("item usage", item->GetEntry())->Get();
        if (!MarkedForSale(usage, item->GetTemplate()))
            return true;

        return SellItemsVisitor::Visit(item);
    }
};

bool SellAction::Execute(Event event)
{
    ForgetKeeps();
    std::string const text = event.getParam();
    if (text == "gray" || text == "*")
    {
        SellQualityItemsVisitor visitor(this, ITEM_QUALITY_POOR, false);
        IterateItems(&visitor);
        botAI->ConsolidateItems();  // re-stack what the partial sells fragmented
        return true;
    }

    // "vendor", or a visit's vendor guid: sell by usage (at that vendor)
    ObjectGuid const at = text.empty() ? event.getObject() : ObjectGuid::Empty;
    if (text == "vendor" || at)
    {
        BankMail::ReadCarriedKeeps(botAI);  // gear kept for a later level is not sold (ITEM_USAGE_BANK)
        sellAt = at;
        SellVendorItemsVisitor visitor(this, context);
        IterateItems(&visitor);
        sellAt = ObjectGuid::Empty;
        botAI->ConsolidateItems();  // re-stack what the partial sells fragmented
        return true;
    }

    std::string quality = text;
    bool allClasses = false;

    size_t const split = quality.rfind(' ');
    if (split != std::string::npos && quality.substr(split + 1) == "all")
    {
        quality.erase(split);
        allClasses = true;
    }

    uint32 const maxQuality = ChatHelper::parseItemQuality(quality);
    if (maxQuality != MAX_ITEM_QUALITY)
    {
        SellQualityItemsVisitor visitor(this, maxQuality, allClasses);
        IterateItems(&visitor);
        botAI->ConsolidateItems();  // re-stack what the partial sells fragmented
        return true;
    }

    if (text != "")
    {
        std::vector<Item*> items = parseItems(text, ITERATE_ITEMS_IN_BAGS);
        for (Item* item : items)
            Sell(item, true);

        return true;
    }

    botAI->TellError("Usage: s gray/*/vendor/<quality> [all]/[item link]");
    return false;
}

void SellAction::Sell(FindItemVisitor* visitor)
{
    ForgetKeeps();
    IterateItems(visitor);
    std::vector<Item*> items = visitor->GetResult();
    for (Item* item : items)
    {
        Sell(item);
    }
}

uint32 SellAction::GetQuestItemRequirement(uint32 itemId)
{
    uint32 maxRequirement = 0;

    for (auto const& questPair : botAI->GetCurrentQuestsRequiringItemId(itemId))
    {
        Quest const* quest = questPair.first;
        if (!quest)
            continue;

        for (uint8 i = 0; i < QUEST_ITEM_OBJECTIVES_COUNT; i++)
        {
            if (quest->RequiredItemId[i] == itemId)
                maxRequirement = std::max(maxRequirement, quest->RequiredItemCount[i]);
        }
    }

    return maxRequirement;
}

WorldTravel::SaleKeeps SellAction::KeepsOf(Item const* item, bool forGuildBank, uint32 gone)
{
    ItemAnswer::ItemKey const key = KeyOf(item);
    auto [found, first] = asked.try_emplace(key);
    WorldTravel::SaleKeeps& keeps = found->second;
    if (!first)
        return keeps;

    if (botAI->KeepsPossessions())
    {
        if (!reader)
            reader = std::make_unique<ItemAnswer::LiveReader>(botAI);
        ItemAnswer::Reading const reading = reader->Read(key);
        ItemAnswer::Input in = reading.AsInput();
        in.held.bags -= std::min(gone, in.held.bags);
        ItemAnswer::Answer const answer =
            ItemAnswer::Decide(in, forGuildBank ? ItemAnswer::MaskOf(ItemAnswer::Claim::GuildBank) : 0);
        keeps.Answered = ItemAnswer::KeptInBags(answer, in.held.bags);
        keeps.AnsweredWhy = WordOf(ItemAnswer::KeptFor(answer, keeps.Answered));
        return keeps;
    }

    ItemTemplate const* proto = item->GetTemplate();
    keeps.Quest = GetQuestItemRequirement(proto->ItemId);

    if (proto->Class == ITEM_CLASS_TRADE_GOODS || proto->Class == ITEM_CLASS_MISC || proto->Class == ITEM_CLASS_REAGENT)
    {
        // Needed class reagents (spells in the bot's book consume them): keep exactly 2 full
        // stacks, so the sell stop point is consistent regardless of bag stack order.
        bool lowBagSpace = context->GetValue<uint8>("bag space")->Get() > 50;
        if (ItemUsageValue(botAI).IsItemNeededForUsefullSpell(proto, lowBagSpace))
            keeps.Reagent = 2u * proto->GetMaxStackSize();
    }
    if (!forGuildBank)
        keeps.Marked = GuildBankStore::Marked(bot->GetGUID().GetCounter(), proto->ItemId);
    keeps.Ordered = Guilds::HeldForOrders(bot->GetGUID().GetCounter(), proto->ItemId);

    return keeps;
}

ItemAnswer::ItemKey SellAction::KeyOf(Item const* item) const
{
    return {item->GetEntry(), botAI->KeepsPossessions() ? item->GetItemRandomPropertyId() : 0};
}

uint32 SellAction::CarriedCount(ItemAnswer::ItemKey const& key)
{
    CarriedItemsVisitor carried;
    IterateItems(&carried, ITERATE_ITEMS_IN_BAGS);
    uint32 count = 0;
    for (Item const* item : carried.items)
        if (KeyOf(item) == key)
            count += item->GetCount();
    return count;
}

void SellAction::ForgetKeeps()
{
    reader.reset();
    asked.clear();
}

VendorSale SellAction::ReadSale()
{
    BankMail::ReadCarriedKeeps(botAI);  // as the sale does before it reads the usages
    ForgetKeeps();
    CarriedItemsVisitor carried;
    IterateItems(&carried);  // the sale's own order: which stack stays partly sold depends on it

    VendorSale sale;
    std::map<ItemAnswer::ItemKey, WorldTravel::SaleWalk> walks;
    for (Item* item : carried.items)
    {
        ItemTemplate const* proto = item->GetTemplate();
        if (!MarkedForSale(context->GetValue<ItemUsage>("item usage", proto->ItemId)->Get(), proto))
            continue;

        auto [walk, first] = walks.try_emplace(KeyOf(item));
        if (first)
            walk->second = {KeepsOf(item), CarriedCount(walk->first)};

        WorldTravel::SaleAnswer const answer = walk->second.Take(item->GetCount());
        sale.units += answer.Sell;
        if (answer.Why == WorldTravel::SaleKeep::None)
        {
            if (WorldTravel::InGeneralSlot(bot, item) &&
                WorldTravel::CountsAsSellable(proto->Quality == ITEM_QUALITY_POOR, true))
                ++sale.slots;
            continue;
        }

        auto kept = std::find_if(sale.kept.begin(), sale.kept.end(),
                                 [proto](VendorSale::Kept const& other) { return other.entry == proto->ItemId; });
        if (kept == sale.kept.end())
            kept = sale.kept.insert(kept, {proto->ItemId, 0, answer.Why});
        kept->count += item->GetCount() - answer.Sell;
    }
    return sale;
}

std::vector<std::pair<Item*, uint32>> SellAction::ReadVendorUnits(std::function<bool(Item const*)> const& listed)
{
    ForgetKeeps();
    CarriedItemsVisitor carried;
    IterateItems(&carried);

    std::map<ItemAnswer::ItemKey, uint32> gone;  // the listed units
    for (Item* item : carried.items)
        if (listed(item))
            gone[KeyOf(item)] += item->GetCount();

    std::vector<std::pair<Item*, uint32>> units;
    std::map<ItemAnswer::ItemKey, WorldTravel::SaleWalk> walks;
    for (Item* item : carried.items)
    {
        ItemTemplate const* proto = item->GetTemplate();
        uint32 sell = 0;
        if (!listed(item) && MarkedForSale(context->GetValue<ItemUsage>("item usage", proto->ItemId)->Get(), proto))
        {
            auto [walk, first] = walks.try_emplace(KeyOf(item));
            if (first)
            {
                uint32 const listedUnits = gone[walk->first];
                walk->second = {KeepsOf(item, true, listedUnits), CarriedCount(walk->first) - listedUnits};
            }
            sell = walk->second.Take(item->GetCount()).Sell;
        }
        units.emplace_back(item, sell);
    }
    return units;
}

void SellAction::Sell(Item* item, bool force)
{
    if (!item)
        return;

    std::ostringstream out;
    uint32 itemId = item->GetEntry();
    ItemTemplate const* proto = item->GetTemplate();

    // A forced sale (a chat order) skips the keeps
    WorldTravel::SaleKeeps const keeps = force ? WorldTravel::SaleKeeps{} : KeepsOf(item);

    uint32 const countToSell = WorldTravel::SaleOf(keeps, item->GetCount(), CarriedCount(KeyOf(item))).Sell;
    if (!countToSell)
        return;

    GuidVector const vendors =
        sellAt ? GuidVector{sellAt} : botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest npcs")->Get();

    for (ObjectGuid const vendorguid : vendors)
    {
        Creature* pCreature = bot->GetNPCIfCanInteractWith(vendorguid, UNIT_NPC_FLAG_VENDOR);
        if (!pCreature)
            continue;

        ObjectGuid itemguid = item->GetGUID();

        uint32 botMoney = bot->GetMoney();

        WorldPacket p(CMSG_SELL_ITEM);
        p << vendorguid << itemguid << countToSell;

        WorldPackets::Item::SellItem nicePacket(std::move(p));
        nicePacket.Read();
        bot->GetSession()->HandleSellItemOpcode(nicePacket);
        if (bot->GetMoney() > botMoney)
        {
            Planner::NoteErrandGot(botAI, Planner::Goals::ErrandPurpose::BagsFull);
            PlaceFeed::NoteSale(bot, itemId, countToSell, bot->GetMoney() - botMoney);  // economy EC36b
        }

        if (botAI->HasCheat(BotCheatMask::gold))
        {
            // The cheat discards the sale proceeds: the amount is the change the restore makes (<= 0)
            EventLog::Honesty(bot, EventLog::HonestyKind::Gold, "cheat_gold", 0,
                              int64(botMoney) - int64(bot->GetMoney()));
            bot->SetMoney(botMoney);
        }

        out << "Selling " << chat->FormatItem(proto);
        if (keeps.Most() > 0)
            out << " (keeping " << keeps.Most() << ")";
        botAI->TellMaster(out);

        bot->PlayDistanceSound(120);
        break;
    }
}
