/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_BUYACTION_H
#define PLAYERBOTS_BUYACTION_H

#include "InventoryAction.h"

class FindItemVisitor;
class ObjectGuid;
class Item;
class Player;
class PlayerbotAI;

struct ItemTemplate;
struct VendorItem;
struct VendorItemData;
class Creature;

class BuyAction : public InventoryAction
{
public:
    BuyAction(PlayerbotAI* botAI) : InventoryAction(botAI, "buy") {}

    bool Execute(Event event) override;

private:
    // What one visit's gear purchases leave for its next vendor (BuyAction.cpp)
    struct GearVisit;

    // A bot that keeps its possessions buys from its spare gold, per equipment slot, the vendor's upgrade worth most
    // above its price, and wears it (gear WG5)
    void BuyGearByWorth(Creature* vendor, ObjectGuid vendorguid, VendorItemData const* tItems, GearVisit& visit);
    // WI22b, WI22d: the same for the vendor's items that enchant a worn piece (an arcanum, an inscription) and gems:
    // gold only, the bot's level and standing met, one a visit; the buff tick puts it on
    void BuyUpgradesByWorth(Creature* vendor, ObjectGuid vendorguid, VendorItemData const* tItems, GearVisit& visit);
    // Buys one of the item at the slot of the offer the action chose, not the first slot with the item id (WCT4)
    bool BuyItem(VendorItemData const* tItems, ObjectGuid vendorguid, ItemTemplate const* proto,
                 VendorItem const* chosen);
    // The gold the offer charges: nothing for a token-only offer (BuyPriceRules.h)
    uint32 GoldCharged(VendorItem const* tItem, ItemTemplate const* proto, Creature* vendor) const;
    // The first offer of the item the bot can pay (tokens and gold), or null; a named command has no offer yet
    VendorItem const* ChooseOffer(Creature* vendor, ItemTemplate const* proto) const;
    // True if the vendor has stock and the bot can pay the extended cost; gold is checked by the core. The automatic
    // shop of a bot that keeps its possessions (keeperShop) leaves honor and arena points to its PvP purchase
    bool CanAfford(VendorItem const* tItem, ItemTemplate const* proto, Creature* vendor, bool keeperShop) const;
    bool TradeItem(FindItemVisitor* visitor, int8 slot);
    bool TradeItem(Item const* item, int8 slot);
};

#endif
