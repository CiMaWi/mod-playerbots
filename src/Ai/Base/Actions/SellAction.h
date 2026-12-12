/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SELLACTION_H
#define PLAYERBOTS_SELLACTION_H

#include <vector>

#include "InventoryAction.h"
#include "ItemWorthRules.h"

class FindItemVisitor;
class Item;
class PlayerbotAI;

// A vendor visit's sale as it would go now, nothing sold
struct VendorSale
{
    struct Kept
    {
        uint32 entry;
        uint32 count;  // units that stay
        WorldTravel::SaleKeep why;
    };
    uint32 slots{0};         // general bag slots the sale frees of stock (no greys: CountsAsSellable)
    std::vector<Kept> kept;  // per item marked for sale whose units stay
};

class SellAction : public InventoryAction
{
public:
    SellAction(PlayerbotAI* botAI, std::string const name = "sell") : InventoryAction(botAI, name) {}

    bool Execute(Event event) override;
    void Sell(FindItemVisitor* visitor);
    void Sell(Item* item, bool force = false);
    VendorSale ReadSale();

private:
    // What the bot keeps of the item (SaleKeeps without Worn, which is a stack's own)
    WorldTravel::SaleKeeps KeepsOf(ItemTemplate const* proto);
    uint32 GetQuestItemRequirement(uint32 itemId);
    uint32 CarriedCount(uint32 itemId);

    // The vendor a visit stands at (an event carrying its guid): the sale goes to it, not to the first vendor of the
    // line-of-sight-filtered "nearest npcs" (professions WR30: a tall bot at Thurman Mullby had no sight of him)
    ObjectGuid sellAt;
};

#endif
