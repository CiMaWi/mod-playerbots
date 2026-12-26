/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_SELLACTION_H
#define PLAYERBOTS_SELLACTION_H

#include <map>
#include <memory>
#include <functional>
#include <utility>
#include <vector>

#include "InventoryAction.h"
#include "ItemAnswerLive.h"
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
    uint32 units{0};         // units the sale sells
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
    // Every read and sale below keeps of an item what KeepsOf says
    // The units of each bag stack the vendor visit would sell once the auction visit has listed the stacks `listed`
    // names (their units are no longer carried); 0 for a stack not marked for sale. What came from the guild bank is
    // not kept here: GuildBankRules::JudgeBags asks as if nothing were marked
    std::vector<std::pair<Item*, uint32>> ReadVendorUnits(std::function<bool(Item const*)> const& listed);

private:
    // What the bot keeps of the stack's item in the bags: a persistent bot the item answer, another bot the quests',
    // the spells', the guild bank's and the guild orders' units. Asked once per walk, at the item's first stack.
    // forGuildBank: as if nothing were marked as the guild bank's; gone: carried units that leave before the sale
    WorldTravel::SaleKeeps KeepsOf(Item const* item, bool forGuildBank = false, uint32 gone = 0);
    uint32 GetQuestItemRequirement(uint32 itemId);
    // The item a keep is about: a persistent bot's by entry and random property, another bot's by entry
    ItemAnswer::ItemKey KeyOf(Item const* item) const;
    uint32 CarriedCount(ItemAnswer::ItemKey const& key);
    void ForgetKeeps();

    std::unique_ptr<ItemAnswer::LiveReader> reader;  // of the walk: built at a persistent bot's first item
    std::map<ItemAnswer::ItemKey, WorldTravel::SaleKeeps> asked;

    // The vendor a visit stands at (an event carrying its guid): the sale goes to it, not to the first vendor of the
    // line-of-sight-filtered "nearest npcs" (professions WR30: a tall bot at Thurman Mullby had no sight of him)
    ObjectGuid sellAt;
};

#endif
