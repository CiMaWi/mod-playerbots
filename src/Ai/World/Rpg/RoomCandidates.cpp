/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RoomCandidates.h"

#include "BankRulesInput.h"
#include "GuildRules.h"
#include "InventorySlots.h"
#include "ItemDemand.h"
#include "ItemUsageValue.h"
#include "LootAction.h"
#include "MarketRules.h"
#include "Playerbots.h"
#include "ProfessionRules.h"
#include "QuestItemUse.h"
#include "SkillPathLive.h"

namespace
{
// ItemLimitCategory.dbc's "Mana Gem": the mage's six conjured mana gems (and the unused 36799), nothing else. They
// carry no conjured flag
constexpr uint32 MANA_GEM_LIMIT_CATEGORY = 4;
constexpr uint32 ITEM_HEARTHSTONE_ENTRY = 6948;
}  // namespace

WorldTravel::RoomFacts WorldTravel::RoomFactsOf(Player* bot, ItemTemplate const& proto)
{
    WorldTravel::RoomFacts facts;
    facts.OwnedQuestItem = OwnsQuestItem(bot, proto);
    facts.QuestItem = IsQuestItem(proto);
    // As the sale keeps them (SellAction.cpp): a misc weapon or a pole of any kind too
    facts.Tool = ProfessionRules::IsProfessionTool(proto.ItemId, proto.TotemCategory != 0) ||
                 (proto.Class == ITEM_CLASS_WEAPON &&
                  (proto.SubClass == ITEM_SUBCLASS_WEAPON_MISC || proto.SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE));
    facts.Bag = proto.Class == ITEM_CLASS_CONTAINER || proto.Class == ITEM_CLASS_QUIVER;
    static_assert(WorldTravel::KEY_ITEM_CLASS == ITEM_CLASS_KEY);
    facts.Key = WorldTravel::KeptFromRoom(proto.Class);
    facts.Hearthstone = proto.ItemId == ITEM_HEARTHSTONE_ENTRY;
    facts.Charter = proto.ItemId == GuildRules::CHARTER_ITEM;
    facts.Conjured = proto.IsConjuredConsumable() || proto.ItemLimitCategory == MANA_GEM_LIMIT_CATEGORY;
    facts.Usable = bot->CanUseItem(&proto) == EQUIP_ERR_OK;
    facts.VendorPrice = proto.SellPrice != 0;
    return facts;
}

WorldTravel::RoomCandidates WorldTravel::CarriedCandidates(PlayerbotAI* botAI)
{
    Player* bot = botAI->GetBot();
    AiObjectContext* context = botAI->GetAiObjectContext();
    RoomCandidates carried;
    // The bags' items in InventoryAction::IterateItemsInBags' order
    auto const add = [&carried](Item* item)
    {
        if (item)
            carried.items.push_back(item);
    };
    for (uint32 i = INVENTORY_SLOT_ITEM_START; i < INVENTORY_SLOT_ITEM_END; ++i)
        add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i));
    for (uint32 i = KEYRING_SLOT_START; i < KEYRING_SLOT_END; ++i)
        add(bot->GetItemByPos(INVENTORY_SLOT_BAG_0, i));
    for (uint32 i = INVENTORY_SLOT_BAG_START; i < INVENTORY_SLOT_BAG_END; ++i)
        if (Bag* bag = bot->GetBagByPos(i))
            for (uint32 j = 0; j < bag->GetBagSize(); ++j)
                add(bag->GetItemByPos(j));

    // Gear kept for a later level counts at its later worth, from what the bags hold now
    BankMail::RefreshCarriedKeeps(botAI);
    Market::View const market = Planner::MarketView();
    // The kept stock (planner PN49): a stack the kept units not yet met reach into stays whole
    ItemUse::KeptStacks keptStock(botAI);
    carried.stacks.reserve(carried.items.size());
    for (Item* item : carried.items)
    {
        SpaceCandidate candidate;
        ItemTemplate const* proto = item->GetTemplate();
        bool const inKeptStock = keptStock.Take(item);
        candidate.Protected = inKeptStock || !InGeneralSlot(bot, item) || StaysInBags(RoomFactsOf(bot, *proto));
        if (!candidate.Protected)
        {
            ItemUsage const usage = AI_VALUE2(ItemUsage, "item usage", item->GetEntry());
            candidate.ForLater =
                usage == ITEM_USAGE_BANK && (proto->Class == ITEM_CLASS_WEAPON || proto->Class == ITEM_CLASS_ARMOR);
            candidate.Worth = LootRoom::WorthOf(botAI, market, proto, item->GetCount(), item->IsSoulBound());
        }
        carried.stacks.push_back(candidate);
    }

    return carried;
}
