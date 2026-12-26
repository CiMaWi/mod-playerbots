/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RoomCandidates.h"

#include <algorithm>
#include <map>

#include "BankRulesInput.h"
#include "GuildRules.h"
#include "InventorySlots.h"
#include "ItemAnswerLive.h"
#include "ItemDemand.h"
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

// A slot's copper as a price: below what counts as priceless
uint32 PriceOf(ItemAnswer::SlotWorth const& slot)
{
    return static_cast<uint32>(std::min<uint64>(slot.copper, WorldTravel::WORTH_PRICELESS - 1));
}

std::vector<std::uint32_t> CountsOf(std::vector<Item*> const& stacks)
{
    std::vector<std::uint32_t> counts;
    counts.reserve(stacks.size());
    for (Item const* item : stacks)
        counts.push_back(item->GetCount());
    return counts;
}

// A bot without possessions: the kept stock and what stays by its kind are protected, the rest is priced by its usage
void WeighByUsage(PlayerbotAI* botAI, WorldTravel::RoomCandidates& carried)
{
    Player* bot = botAI->GetBot();
    Market::View const market = Planner::MarketView();
    // The kept stock (planner PN49): a stack the kept units not yet met reach into stays whole
    ItemUse::KeptStacks keptStock(botAI);
    carried.stacks.reserve(carried.items.size());
    for (Item* item : carried.items)
    {
        WorldTravel::SpaceCandidate candidate;
        ItemTemplate const* proto = item->GetTemplate();
        bool const inKeptStock = keptStock.Take(item);
        candidate.Protected = inKeptStock || !WorldTravel::InGeneralSlot(bot, item) ||
                              WorldTravel::StaysInBags(WorldTravel::RoomFactsOf(bot, *proto));
        if (!candidate.Protected)
            candidate.Worth = LootRoom::WorthOf(botAI, market, proto, item->GetCount(), item->IsSoulBound());
        carried.stacks.push_back(candidate);
    }
}

// A persistent bot: what the item answer says of each stack. An answer is about all stacks of an entry with one random
// property, so it is read once for them; an entry in no general slot needs none
void WeighByAnswer(PlayerbotAI* botAI, ItemAnswer::LiveReader& reader, WorldTravel::RoomCandidates& carried)
{
    Player* bot = botAI->GetBot();
    std::map<Item const*, ItemAnswer::SlotWorth> worths;
    carried.stacks.reserve(carried.items.size());
    for (Item* item : carried.items)
    {
        WorldTravel::SpaceCandidate candidate{.Protected = true};
        if (WorldTravel::InGeneralSlot(bot, item))
        {
            auto found = worths.find(item);
            if (found == worths.end())
            {
                ItemAnswer::Reading const reading = reader.Read({item->GetEntry(), item->GetItemRandomPropertyId()});
                std::vector<ItemAnswer::SlotWorth> const slots =
                    ItemAnswer::WorthOfSlots(ItemAnswer::Decide(reading.AsInput()), CountsOf(reading.stacks));
                for (std::size_t i = 0; i < slots.size(); ++i)
                    worths.emplace(reading.stacks[i], slots[i]);
                found = worths.find(item);
            }
            // A stack the reader does not know came after it was built: it stays
            if (found != worths.end() && !found->second.untouchable)
            {
                candidate.Protected = false;
                candidate.Worth = PriceOf(found->second);
            }
        }
        carried.stacks.push_back(candidate);
    }
}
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

WorldTravel::RoomCandidates WorldTravel::CarriedCandidates(PlayerbotAI* botAI, ItemAnswer::LiveReader* reader)
{
    Player* bot = botAI->GetBot();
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

    // For the item usage alone: full bags are where what it remembers is oldest. No worth below reads it
    BankMail::ReadCarriedKeeps(botAI);
    if (!botAI->KeepsPossessions())
        WeighByUsage(botAI, carried);
    else if (reader)
        WeighByAnswer(botAI, *reader, carried);
    else
    {
        ItemAnswer::LiveReader own(botAI);
        WeighByAnswer(botAI, own, carried);
    }
    return carried;
}

std::optional<uint32> WorldTravel::WorthOfLoot(ItemAnswer::LiveReader& reader, uint32 itemId, uint32 count)
{
    ItemAnswer::Reading const reading = reader.Read({itemId, 0}, count);
    ItemAnswer::SlotWorth const loot = ItemAnswer::WorthOfLoot(ItemAnswer::Decide(reading.AsInput()),
                                                               CountsOf(reading.stacks), reading.held.mail, count);
    return loot.untouchable ? std::nullopt : std::optional<uint32>(PriceOf(loot));
}

uint32 WorldTravel::WorthOfUnits(ItemAnswer::LiveReader& reader, uint32 itemId, int32 property, uint32 count,
                                 bool mailed)
{
    // Read with the units it would then hold: no listing is offered for a thing it holds none of. A mailed unit is held
    // already, unless the mail's counts miss it (a suffixed item)
    ItemAnswer::Reading reading = reader.Read({itemId, property}, mailed ? 0 : count);
    if (mailed && reading.held.mail < count)
        reading = reader.Read({itemId, property}, count - reading.held.mail);
    ItemAnswer::Input in = reading.AsInput();
    if (mailed)
        in.held.mail -= std::min(in.held.mail, count);
    in.extra = count;
    return PriceOf(ItemAnswer::WorthOfLoot(ItemAnswer::Decide(in), CountsOf(reading.stacks), in.held.mail, count));
}
