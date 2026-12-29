/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "BuyAction.h"

#include <algorithm>

#include "BudgetValues.h"
#include "BuyPriceRules.h"
#include "DBCStores.h"
#include "Event.h"
#include "EventLog.h"
#include "ItemCountValue.h"
#include "ItemUsageValue.h"
#include "ItemVisitors.h"
#include "Playerbots.h"
#include "StatsWeightCalculator.h"

bool BuyAction::Execute(Event event)
{
    bool buyUseful = false;
    ItemIds itemIds;
    std::string const link = event.getParam();

    if (link == "vendor")
        buyUseful = true;
    else
    {
        itemIds = chat->parseItems(link);
    }

    GuidVector vendors = botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest npcs")->Get();

    bool vendored = false;
    bool result = false;
    for (GuidVector::iterator i = vendors.begin(); i != vendors.end(); ++i)
    {
        ObjectGuid vendorguid = *i;
        Creature* pCreature = bot->GetNPCIfCanInteractWith(vendorguid, UNIT_NPC_FLAG_VENDOR);
        if (!pCreature)
            continue;

        vendored = true;

        if (buyUseful)
        {
            // Items are evaluated from high-level to low level.
            // For each item the bot checks again if an item is usefull.
            // Bot will buy until no usefull items are left.

            VendorItemData const* tItems = pCreature->GetVendorItems();
            if (!tItems)
                continue;

            VendorItemList m_items_sorted = tItems->m_items;

            m_items_sorted.erase(std::remove_if(m_items_sorted.begin(), m_items_sorted.end(),
                                                [](VendorItem* i)
                                                {
                                                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(i->item);
                                                    return !proto;
                                                }),
                                 m_items_sorted.end());

            if (m_items_sorted.empty())
                continue;

            StatsWeightCalculator calculator(bot);
            calculator.SetItemSetBonus(false);
            calculator.SetOverflowPenalty(false);

            // Score each item once; the comparator must be a strict weak ordering, and the old
            // "if either score is 0, compare item level" branch was not.
            std::unordered_map<uint32, std::pair<float, uint32>> itemScores;
            for (VendorItem const* vendorItem : m_items_sorted)
            {
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(vendorItem->item);
                itemScores[vendorItem->item] = {calculator.CalculateItem(vendorItem->item),
                                                proto ? proto->ItemLevel : 0};
            }

            std::sort(m_items_sorted.begin(), m_items_sorted.end(),
                [&itemScores](VendorItem* i, VendorItem* j)
                {
                    auto const& score1 = itemScores.at(i->item);
                    auto const& score2 = itemScores.at(j->item);
                    if (score1.first != score2.first)
                        return score1.first > score2.first;
                    return score1.second > score2.second;
                });

            std::unordered_map<uint32, float> bestPurchasedItemScore;  // Track best item score per InventoryType

            for (auto& tItem : m_items_sorted)
            {
                uint32 maxPurchases = 1;  // Default to buying once
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(tItem->item);
                if (!proto)
                    continue;

                if (proto->Class == ITEM_CLASS_CONSUMABLE || proto->Class == ITEM_CLASS_PROJECTILE)
                {
                    maxPurchases = 10;  // Allow up to 10 purchases if it's a consumable or projectile
                }

                for (uint32 i = 0; i < maxPurchases; i++)
                {
                    // Stock and currency costs change between purchases; recheck each time.
                    if (!CanAfford(tItem, proto, pCreature))
                        break;

                    ItemUsage usage = AI_VALUE2(ItemUsage, "item usage", tItem->item);

                    uint32 invType = proto->InventoryType;

                    // Reuse the score computed for the sort.
                    float newScore = itemScores.at(proto->ItemId).first;

                    // Skip if we already bought a better item for this slot
                    if (bestPurchasedItemScore.find(invType) != bestPurchasedItemScore.end() &&
                        bestPurchasedItemScore[invType] > newScore)
                    {
                        break;  // Skip lower-scoring items
                    }

                    // Check the bot's currently equipped item for this slot
                    uint8 dstSlot = botAI->FindEquipSlot(proto, NULL_SLOT, true);
                    Item* oldItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, dstSlot);

                    // The worn piece as it is (item-use WI.17): its enchant and gems count
                    float const oldScore = oldItem ? calculator.CalculatePiece(oldItem) : 0.0f;

                    // Skip if the bot already has a better or equal item equipped
                    if (oldScore > newScore)
                        break;

                    uint32 const price = GoldCharged(tItem, proto, pCreature);

                    NeedMoneyFor needMoneyFor = NeedMoneyFor::none;
                    switch (usage)
                    {
                        case ITEM_USAGE_REPLACE:
                        case ITEM_USAGE_EQUIP:
                        case ITEM_USAGE_BAD_EQUIP:
                        case ITEM_USAGE_BROKEN_EQUIP:
                            needMoneyFor = NeedMoneyFor::gear;
                            break;
                        case ITEM_USAGE_AMMO:
                            needMoneyFor = NeedMoneyFor::ammo;
                            break;
                        case ITEM_USAGE_QUEST:
                            needMoneyFor = NeedMoneyFor::anything;
                            break;
                        case ITEM_USAGE_USE:
                            needMoneyFor = NeedMoneyFor::consumables;
                            break;
                        case ITEM_USAGE_SKILL:
                            needMoneyFor = NeedMoneyFor::tradeskill;
                            break;
                        default:
                            break;
                    }

                    if (needMoneyFor == NeedMoneyFor::none)
                        break;

                    if (AI_VALUE2(uint32, "free money for", uint32(needMoneyFor)) < price)
                        break;

                    if (!BuyItem(tItems, vendorguid, proto, tItem))
                        break;

                    // Store the best item score per InventoryType
                    bestPurchasedItemScore[invType] = newScore;

                    if (needMoneyFor == NeedMoneyFor::gear)
                    {
                        botAI->DoSpecificAction("equip upgrades packet action");
                    }
                }
            }
        }
        else
        {
            if (itemIds.empty())
                return false;

            for (ItemIds::iterator i = itemIds.begin(); i != itemIds.end(); i++)
            {
                uint32 itemId = *i;
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemId);
                if (!proto)
                    continue;

                VendorItem const* const chosen = ChooseOffer(pCreature, proto);
                result |= BuyItem(pCreature->GetVendorItems(), vendorguid, proto, chosen);

                if (!result)
                {
                    // A refusal for its cost is a plain false: "Nobody sells" only where the vendor lacks the item
                    VendorItemData const* const sold = pCreature->GetVendorItems();
                    if (chosen || (sold && std::any_of(sold->m_items.begin(), sold->m_items.end(),
                                                       [itemId](VendorItem const* i) { return i->item == itemId; })))
                        continue;

                    std::ostringstream out;
                    out << "Nobody sells " << ChatHelper::FormatItem(proto) << " nearby";
                    botAI->TellMaster(out.str());
                    continue;
                }

                ItemUsage usage = AI_VALUE2(ItemUsage, "item usage", itemId);
                if (usage == ITEM_USAGE_REPLACE || usage == ITEM_USAGE_EQUIP ||
                    usage == ITEM_USAGE_BAD_EQUIP || usage == ITEM_USAGE_BROKEN_EQUIP)
                {
                    botAI->DoSpecificAction("equip upgrades packet action");
                    break;
                }
            }
        }
    }

    return vendored;
}

bool BuyAction::CanAfford(VendorItem const* tItem, ItemTemplate const* proto, Creature* vendor) const
{
    // Limited stock: skip if the vendor has fewer than one purchase remaining.
    if (tItem->maxcount != 0 && vendor->GetVendorItemCurrentCount(tItem) < proto->BuyCount)
        return false;

    // Non-gold costs (honor / arena points, token items, personal arena rating).
    if (tItem->ExtendedCost)
    {
        ItemExtendedCostEntry const* iece = sItemExtendedCostStore.LookupEntry(tItem->ExtendedCost);
        if (!iece)
            return false;

        if (bot->GetHonorPoints() < iece->reqhonorpoints)
            return false;
        if (bot->GetArenaPoints() < iece->reqarenapoints)
            return false;

        for (uint8 i = 0; i < MAX_ITEM_EXTENDED_COST_REQUIREMENTS; ++i)
            if (iece->reqitem[i] && !bot->HasItemCount(iece->reqitem[i], iece->reqitemcount[i]))
                return false;

        if (bot->GetMaxPersonalArenaRatingRequirement(iece->reqarenaslot) < iece->reqpersonalarenarating)
            return false;
    }

    return true;
}

uint32 BuyAction::GoldCharged(VendorItem const* tItem, ItemTemplate const* proto, Creature* vendor) const
{
    return BuyPriceRules::GoldCharged(proto->BuyPrice, bot->GetReputationPriceDiscount(vendor),
                                      tItem->ExtendedCost != 0, proto->HasFlag2(ITEM_FLAG2_DONT_IGNORE_BUY_PRICE));
}

VendorItem const* BuyAction::ChooseOffer(Creature* vendor, ItemTemplate const* proto) const
{
    VendorItemData const* const items = vendor->GetVendorItems();
    if (!items)
        return nullptr;

    for (VendorItem const* offer : items->m_items)
    {
        if (offer->item != proto->ItemId || !CanAfford(offer, proto, vendor))
            continue;

        if (botAI->HasCheat(BotCheatMask::gold) || bot->GetMoney() >= GoldCharged(offer, proto, vendor))
            return offer;
    }

    return nullptr;
}

bool BuyAction::BuyItem(VendorItemData const* tItems, ObjectGuid vendorguid, ItemTemplate const* proto,
                        VendorItem const* chosen)
{
    if (!tItems || !proto || !chosen)
        return false;

    uint32 itemId = proto->ItemId;
    uint32 oldCount = bot->GetItemCount(itemId, false);

    // The slot is the offer's index in the vendor's list, not the first slot with the item id
    auto const at = std::find(tItems->m_items.begin(), tItems->m_items.end(), chosen);
    if (at == tItems->m_items.end() || chosen->item != itemId)
        return false;

    uint32 const slot = uint32(at - tItems->m_items.begin());
    {
        uint32 botMoney = bot->GetMoney();
        if (botAI->HasCheat(BotCheatMask::gold))
        {
            bot->SetMoney(10000000);
            EventLog::Honesty(bot, EventLog::HonestyKind::Gold, "cheat_gold", 0, int64(10000000) - int64(botMoney));
        }

        bot->BuyItemFromVendorSlot(vendorguid, slot, itemId, 1, NULL_BAG, NULL_SLOT);

        if (botAI->HasCheat(BotCheatMask::gold))
            bot->SetMoney(botMoney);

        uint32 newCount = bot->GetItemCount(itemId, false);
        if (newCount > oldCount)
        {
            std::ostringstream out;
            out << "Buying " << ChatHelper::FormatItem(proto);
            botAI->TellMaster(out.str());
            return true;
        }

        return false;
    }
}
