/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "EquipAction.h"

#include <algorithm>
#include <array>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "EquipPassRules.h"
#include "EquipPushRecord.h"
#include "Event.h"
#include "ItemCountValue.h"
#include "ItemPackets.h"
#include "ItemUsageValue.h"
#include "ItemVisitors.h"
#include "LoadoutSwap.h"
#include "Playerbots.h"
#include "RandomItemMgr.h"
#include "RandomPlayerbotMgr.h"
#include "StatsWeightCalculator.h"
#include "StrengthRules.h"
#include "WorldLog.h"

namespace
{
// A weapon or armour piece in an equipment slot (the world log's gear equip row)
struct WornItem
{
    ObjectGuid guid;
    uint32 entry = 0;
    int32 randomPropertyId = 0;
    bool broken = false;
    PieceEnchants on;  // what is on it (item-use WI22a): the row scores it as it was worn
};
using WornItems = std::array<WornItem, EQUIPMENT_SLOT_END>;
constexpr uint8 NO_ROW_SLOT = EQUIPMENT_SLOT_END;

WornItems ReadWorn(Player* bot)
{
    WornItems worn;
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        Item* item = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
        ItemTemplate const* proto = item ? item->GetTemplate() : nullptr;
        if (!proto || (proto->Class != ITEM_CLASS_WEAPON && proto->Class != ITEM_CLASS_ARMOR))
            continue;

        bool const broken =
            item->GetUInt32Value(ITEM_FIELD_DURABILITY) == 0 && item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY) > 0;
        worn[slot] = {item->GetGUID(), proto->ItemId, item->GetItemRandomPropertyId(), broken, PieceEnchants::Of(item)};
    }
    return worn;
}

bool IsWorn(WornItems const& worn, ObjectGuid guid)
{
    return std::any_of(worn.begin(), worn.end(),
                       [guid](WornItem const& item) { return item.entry && item.guid == guid; });
}

std::string_view EquipReason(Player* bot, WornItem const& worn)
{
    if (!worn.entry)
        return "empty_slot";

    if (worn.broken)
        return "broken";

    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(worn.entry);
    if (proto && proto->Class == ITEM_CLASS_WEAPON && !sRandomItemMgr.CanEquipWeapon(proto, bot->getClass()))
        return "kind";

    // A lighter piece a holy paladin below 40 wore for want of mail gives way as an upgrade (EF.3)
    if (proto && proto->Class == ITEM_CLASS_ARMOR &&
        !sRandomItemMgr.CanEquipArmorKind(
            proto, bot->getClass(), bot->GetLevel(),
            Strength::LighterArmorFits(bot->getClass(), ItemUsageValue::IsHolyPaladin(bot), bot->GetLevel(),
                                       proto->SubClass, false)))
        return "kind";

    return "upgrade";
}

// One gear equip row per weapon or armour piece the pass newly wears: its score, the score of what its slot held
// before the pass and the entries of up to two items that left the equipment with it (one that left a hand with no
// row of its own goes to the other hand's row: a two-hander over two weapons, a main hand moved to the off hand)
void LogEquips(Player* bot, WornItems const& before)
{
    WornItems const after = ReadWorn(bot);
    std::array<bool, EQUIPMENT_SLOT_END> row{};
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
        row[slot] = after[slot].entry && !IsWorn(before, after[slot].guid);

    std::array<std::array<uint32, 2>, EQUIPMENT_SLOT_END> off{};
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (!before[slot].entry || IsWorn(after, before[slot].guid))
            continue;

        uint8 rowSlot = row[slot] ? slot : NO_ROW_SLOT;
        if (rowSlot == NO_ROW_SLOT && slot == EQUIPMENT_SLOT_MAINHAND && row[EQUIPMENT_SLOT_OFFHAND])
            rowSlot = EQUIPMENT_SLOT_OFFHAND;
        if (rowSlot == NO_ROW_SLOT && slot == EQUIPMENT_SLOT_OFFHAND && row[EQUIPMENT_SLOT_MAINHAND])
            rowSlot = EQUIPMENT_SLOT_MAINHAND;
        if (rowSlot == NO_ROW_SLOT)
            continue;

        std::array<uint32, 2>& left = off[rowSlot];
        if (!left[0])
            left[0] = before[slot].entry;
        else if (!left[1])
            left[1] = before[slot].entry;
    }

    StatsWeightCalculator calculator(bot);
    calculator.SetUpForEquipCompare();
    for (uint8 slot = EQUIPMENT_SLOT_START; slot < EQUIPMENT_SLOT_END; ++slot)
    {
        if (!row[slot])
            continue;

        WornItem const& worn = before[slot];
        float const score = calculator.CalculatePiece(after[slot].entry, after[slot].randomPropertyId, after[slot].on);
        float const wornScore =
            worn.entry ? calculator.CalculatePiece(worn.entry, worn.randomPropertyId, worn.on) : 0.0f;
        // The part of the worn score that its enchant and gems made (0 for a bare piece): equip_lost_upgrade reads it
        float const adorned = worn.entry && worn.on.Any()
                                  ? wornScore - calculator.CalculateItem(worn.entry, worn.randomPropertyId)
                                  : 0.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Gear, "equip", EquipReason(bot, worn), score,
                           {{"worn", wornScore},
                            {"off", static_cast<float>(off[slot][0])},
                            {"off2", static_cast<float>(off[slot][1])},
                            {"adorned", adorned}},
                           after[slot].entry);
    }
}
}  // namespace

bool EquipAction::Execute(Event event)
{
    std::string const text = event.getParam();
    ItemIds ids = chat->parseItems(text);
    EquipItems(ids);
    return true;
}

void EquipAction::EquipItems(ItemIds ids)
{
    for (ItemIds::iterator i = ids.begin(); i != ids.end(); i++)
    {
        FindItemByIdVisitor visitor(*i);
        EquipItem(&visitor);
    }
}

void EquipAction::EquipItems(std::vector<ObjectGuid> const& guids)
{
    bool const logged = !guids.empty() && WorldLog::Active();
    WornItems before;
    if (logged)
        before = ReadWorn(bot);

    _passCandidates = &guids;
    for (ObjectGuid const& guid : guids)
        if (Item* item = bot->GetItemByGuid(guid))
            EquipItem(item);
    _passCandidates = nullptr;

    if (logged)
        LogEquips(bot, before);
}

// Anything fills an empty slot. An equip asked for (chat command, outfit, script) replaces on any higher score. In
// the bot's own pass anything that scores above 0 replaces a broken item, as the upgrade rule counts it, and a worn
// item this pass equipped yields to any better candidate: the pass judged every candidate against the slots as it
// found them and equips them from the lowest score up, so the best of them stays worn.
bool EquipAction::Replaces(float score, Item const* worn, float wornScore) const
{
    if (!worn)
        return true;

    if (!_passCandidates)
        return score > wornScore;

    if (worn->GetUInt32Value(ITEM_FIELD_DURABILITY) == 0 && worn->GetUInt32Value(ITEM_FIELD_MAXDURABILITY) > 0)
        return score > 0.0f;

    if (std::find(_passCandidates->begin(), _passCandidates->end(), worn->GetGUID()) != _passCandidates->end())
        return score > wornScore;

    return ItemUsageValue::BeatsWornScore(score, wornScore);
}

// Return bagslot with smalest bag.
uint8 EquipAction::GetSmallestBagSlot()
{
    int8 curBag = 0;
    uint32 curSlots = 0;
    for (uint8 bag = INVENTORY_SLOT_BAG_START; bag < INVENTORY_SLOT_BAG_END; ++bag)
    {
        Bag const* const pBag = (Bag*)bot->GetItemByPos(INVENTORY_SLOT_BAG_0, bag);
        if (pBag)
        {
            if (curBag > 0 && curSlots < pBag->GetBagSize())
                continue;

            curBag = bag;
            curSlots = pBag->GetBagSize();
        }
        else
            return bag;
    }

    return curBag;
}

void EquipAction::EquipItem(FindItemVisitor* visitor)
{
    IterateItems(visitor);
    std::vector<Item*> items = visitor->GetResult();
    if (!items.empty())
        EquipItem(*items.begin());
}

void EquipAction::EquipItem(Item* item)
{
    uint8 bagIndex = item->GetBagSlot();
    uint8 slot = item->GetSlot();
    ItemTemplate const* itemProto = item->GetTemplate();
    uint32 itemId = itemProto->ItemId;
    uint8 invType = itemProto->InventoryType;

    // Handle ammunition separately
    if (invType == INVTYPE_AMMO)
    {
        bot->SetAmmo(itemId);
        std::ostringstream out;
        out << "equipping " << chat->FormatItem(itemProto);
        botAI->TellMaster(out);
        return;
    }

    // Handle bags first
    bool equippedBag = false;
    if (itemProto->Class == ITEM_CLASS_CONTAINER)
    {
        // Attempt to equip as a bag
        uint8 newBagSlot = GetSmallestBagSlot();

        if (newBagSlot > 0)
        {
            uint16 src = ((bagIndex << 8) | slot);
            uint16 dst = ((INVENTORY_SLOT_BAG_0 << 8) | newBagSlot);
            bot->SwapItem(src, dst);
            equippedBag = true;
        }
    }

    // If we didn't equip as a bag, try to equip as gear
    if (!equippedBag)
    {
        // Ranged weapons aren't handled by the rest of the weapon equip logic
        // Handle them early here to avoid issues.
        if (invType == INVTYPE_RANGED || invType == INVTYPE_THROWN || invType == INVTYPE_RANGEDRIGHT)
        {
            WorldPacket packet(CMSG_AUTOEQUIP_ITEM_SLOT, 2);
            ObjectGuid itemguid = item->GetGUID();
            packet << itemguid << uint8(EQUIPMENT_SLOT_RANGED);

            WorldPackets::Item::AutoEquipItemSlot nicePacket(std::move(packet));
            nicePacket.Read();
            bot->GetSession()->HandleAutoEquipItemSlotOpcode(nicePacket);

            std::ostringstream out;
            out << "Equipping " << chat->FormatItem(itemProto) << " in ranged slot";
            botAI->TellMaster(out);
            return;
        }

        uint8 dstSlot = botAI->FindEquipSlot(itemProto, NULL_SLOT, true);
        if (itemProto->Class == ITEM_CLASS_QUIVER)
            if (Bag* quiver = ItemUsageValue::GetEquippedQuiver(bot))
                dstSlot = quiver->GetSlot();  // only one quiver can be equipped

        // Check if the item is a weapon and whether the bot can dual wield or use Titan Grip
        bool isWeapon = (itemProto->Class == ITEM_CLASS_WEAPON);
        bool canTitanGrip = bot->CanTitanGrip();
        bool canDualWield = bot->CanDualWield();

        bool isTwoHander = (invType == INVTYPE_2HWEAPON);
        bool isValidTGWeapon = false;
        if (canTitanGrip && isTwoHander)
        {
            // Titan Grip-valid 2H weapon subclasses: Axe2, Mace2, Sword2
            isValidTGWeapon = (itemProto->SubClass == ITEM_SUBCLASS_WEAPON_AXE2 ||
                               itemProto->SubClass == ITEM_SUBCLASS_WEAPON_MACE2 ||
                               itemProto->SubClass == ITEM_SUBCLASS_WEAPON_SWORD2);
        }

        // Check if the main hand currently has a 2H weapon equipped
        Item* currentMHItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
        bool have2HWeaponEquipped = (currentMHItem && currentMHItem->GetTemplate()->InventoryType == INVTYPE_2HWEAPON);

        // bool canDualWieldOrTG = (canDualWield || (canTitanGrip && isTwoHander));
        bool canDualWieldOrTG = (canDualWield || isTwoHander);

        // If this is a weapon and we can dual wield or Titan Grip, check if we can improve main/off-hand setup
        if (isWeapon && canDualWieldOrTG)
        {
            // Fetch current main hand and offhand items
            Item* mainHandItem = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_MAINHAND);
            Item* offHandItem  = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, EQUIPMENT_SLOT_OFFHAND);

            // Set up the stats calculator once and reuse results for performance
            StatsWeightCalculator calculator(bot);
            calculator.SetUpForEquipCompare();

            // Calculate item scores once and store them, each piece as it is (item-use WI.17); an empty hand takes
            // any weapon (Replaces)
            float newItemScore = calculator.CalculatePiece(item);
            float mainHandScore =
                mainHandItem ? calculator.CalculatePiece(mainHandItem) : std::numeric_limits<float>::lowest();
            float offHandScore =
                offHandItem ? calculator.CalculatePiece(offHandItem) : std::numeric_limits<float>::lowest();

            // Determine where this weapon can go
            bool canGoMain = (invType == INVTYPE_WEAPON ||
                              invType == INVTYPE_WEAPONMAINHAND ||
                              isTwoHander);

            bool canTGOff = false;
            if (canTitanGrip && isTwoHander && isValidTGWeapon)
                canTGOff = true;

            bool canGoOff = (invType == INVTYPE_WEAPON ||
                             invType == INVTYPE_WEAPONOFFHAND ||
                             canTGOff);

            // Check if the main hand item can go to offhand if needed
            bool mainHandCanGoOff = false;
            if (mainHandItem)
            {
                ItemTemplate const* mhProto = mainHandItem->GetTemplate();
                bool mhIsValidTG = false;
                if (canTitanGrip && mhProto->InventoryType == INVTYPE_2HWEAPON)
                {
                    mhIsValidTG = (mhProto->SubClass == ITEM_SUBCLASS_WEAPON_AXE2 ||
                                   mhProto->SubClass == ITEM_SUBCLASS_WEAPON_MACE2 ||
                                   mhProto->SubClass == ITEM_SUBCLASS_WEAPON_SWORD2);
                }

                mainHandCanGoOff = (mhProto->InventoryType == INVTYPE_WEAPON ||
                                    mhProto->InventoryType == INVTYPE_WEAPONOFFHAND ||
                                    (mhProto->InventoryType == INVTYPE_2HWEAPON && mhIsValidTG));
            }

            // Priority 1: Replace main hand if the new weapon is an upgrade over it
            // and if conditions allow (e.g. no conflicting 2H logic)
            bool betterThanMH = Replaces(newItemScore, mainHandItem, mainHandScore);
            // If a one-handed weapon is better, we can still use it instead of a two-handed weapon
            bool mhConditionOK = (invType != INVTYPE_2HWEAPON ||
                      (isTwoHander && !canTitanGrip) ||
                      (canTitanGrip && isValidTGWeapon));

            if (canGoMain && betterThanMH && mhConditionOK)
            {
                // Equip new weapon in main hand
                {
                    WorldPacket eqPacket(CMSG_AUTOEQUIP_ITEM_SLOT, 2);
                    ObjectGuid newItemGuid = item->GetGUID();
                    eqPacket << newItemGuid << uint8(EQUIPMENT_SLOT_MAINHAND);
                    WorldPackets::Item::AutoEquipItemSlot nicePacket(std::move(eqPacket));
                    nicePacket.Read();
                    bot->GetSession()->HandleAutoEquipItemSlotOpcode(nicePacket);
                }

                // Try moving old main hand weapon to offhand if beneficial
                if (mainHandItem && mainHandCanGoOff && Replaces(mainHandScore, offHandItem, offHandScore))
                {
                    ItemTemplate const* oldMHProto = mainHandItem->GetTemplate();

                    WorldPacket offhandPacket(CMSG_AUTOEQUIP_ITEM_SLOT, 2);
                    ObjectGuid oldMHGuid = mainHandItem->GetGUID();
                    offhandPacket << oldMHGuid << uint8(EQUIPMENT_SLOT_OFFHAND);
                    WorldPackets::Item::AutoEquipItemSlot nicePacket(std::move(offhandPacket));
                    nicePacket.Read();
                    bot->GetSession()->HandleAutoEquipItemSlotOpcode(nicePacket);

                    std::ostringstream moveMsg;
                    moveMsg << "Main hand upgrade found. Moving " << chat->FormatItem(oldMHProto) << " to offhand";
                    botAI->TellMaster(moveMsg);
                }

                std::ostringstream out;
                out << "Equipping " << chat->FormatItem(itemProto) << " in main hand";
                botAI->TellMaster(out);
                return;
            }

            // Priority 2: If not better than main hand, check if better than offhand
            else if (canGoOff && Replaces(newItemScore, offHandItem, offHandScore))
            {
                // Equip in offhand
                WorldPacket eqPacket(CMSG_AUTOEQUIP_ITEM_SLOT, 2);
                ObjectGuid newItemGuid = item->GetGUID();
                eqPacket << newItemGuid << uint8(EQUIPMENT_SLOT_OFFHAND);
                WorldPackets::Item::AutoEquipItemSlot nicePacket(std::move(eqPacket));
                nicePacket.Read();
                bot->GetSession()->HandleAutoEquipItemSlotOpcode(nicePacket);

                std::ostringstream out;
                out << "Equipping " << chat->FormatItem(itemProto) << " in offhand";
                botAI->TellMaster(out);
                return;
            }
            else
            {
                // No improvement, do nothing
                return;
            }
        }

        // If not a special dual-wield/TG scenario or no improvement found, fall back to original logic
        if (dstSlot == EQUIPMENT_SLOT_FINGER1 ||
            dstSlot == EQUIPMENT_SLOT_TRINKET1 ||
            (dstSlot == EQUIPMENT_SLOT_MAINHAND && canDualWield &&
                ((invType != INVTYPE_2HWEAPON && !have2HWeaponEquipped) || (canTitanGrip && isValidTGWeapon))))
        {
            // Handle ring/trinket dual-slot logic
            Item* const equippedItems[2] = {
                bot->GetItemByPos(INVENTORY_SLOT_BAG_0, dstSlot),
                bot->GetItemByPos(INVENTORY_SLOT_BAG_0, dstSlot + 1)
            };

            if (equippedItems[0])
            {
                if (equippedItems[1])
                {
                    // Both slots are full - pick the worst item to replace, but only if new item is better
                    StatsWeightCalculator calc(bot);
                    calc.SetUpForEquipCompare();

                    // Each piece as it is: random property, enchant and gems (item-use WI.17)
                    float newItemScore = calc.CalculatePiece(item);
                    float firstItemScore = calc.CalculatePiece(equippedItems[0]);
                    float secondItemScore = calc.CalculatePiece(equippedItems[1]);

                    // Determine which slot (if any) should be replaced
                    bool betterThanFirst = Replaces(newItemScore, equippedItems[0], firstItemScore);
                    bool betterThanSecond = Replaces(newItemScore, equippedItems[1], secondItemScore);

                    // Early return if new item is not better than either equipped item
                    if (!betterThanFirst && !betterThanSecond)
                        return;

                    if (betterThanFirst && betterThanSecond)
                    {
                        // New item is better than both - replace the worse of the two equipped items
                        if (firstItemScore > secondItemScore)
                            dstSlot++; // Replace second slot (worse)
                        // else: keep dstSlot as-is (replace first slot)
                    }
                    else if (betterThanSecond)
                        dstSlot++; // Only better than second slot - replace it
                }
                else
                {
                    // Second slot empty, use it
                    dstSlot++;
                }
            }
        }

        // Equip the item in the chosen slot
        {
            WorldPacket packet(CMSG_AUTOEQUIP_ITEM_SLOT, 2);
            ObjectGuid itemguid = item->GetGUID();
            packet << itemguid << dstSlot;
            WorldPackets::Item::AutoEquipItemSlot nicePacket(std::move(packet));
            nicePacket.Read();
            bot->GetSession()->HandleAutoEquipItemSlotOpcode(nicePacket);
        }
    }

    std::ostringstream out;
    out << "Equipping " << chat->FormatItem(itemProto);
    botAI->TellMaster(out);
}

std::vector<ObjectGuid> EquipAction::SelectInventoryItemsToEquip()
{
    CollectItemsVisitor visitor;
    IterateItems(&visitor, ITERATE_ITEMS_IN_BAGS);

    // Every candidate is judged against the worn items as they are before this pass, so two may claim one slot:
    // equipped from the lowest score up, the best of them ends worn
    StatsWeightCalculator calculator(bot);
    calculator.SetUpForEquipCompare();
    std::vector<EquipPass::BagCopy> copies;
    copies.reserve(visitor.items.size());
    for (Item* item : visitor.items)
    {
        if (!item)
            continue;

        ItemTemplate const* itemTemplate = item->GetTemplate();
        // TODO Expand to Glyphs and Gems, that can be placed in equipment
        bool const equippable = itemTemplate && itemTemplate->InventoryType != INVTYPE_NON_EQUIP;
        copies.push_back({item->GetGUID().GetRawValue(), equippable ? itemTemplate->ItemId : 0,
                          equippable ? item->GetItemRandomPropertyId() : 0, item->GetUInt32Value(ITEM_FIELD_DURABILITY),
                          item->GetUInt32Value(ITEM_FIELD_MAXDURABILITY), equippable});
    }

    // A broken copy is left out (EquipPassRules.h): the usage value judges an entry by its most durable copy
    std::vector<uint64_t> const selected = EquipPass::Select(
        copies,
        [this](uint32_t itemId, int32_t randomProperty)
        {
            std::string itemUsageParam = std::to_string(itemId);
            if (randomProperty != 0)
                itemUsageParam += "," + std::to_string(randomProperty);

            ItemUsage usage = AI_VALUE2(ItemUsage, "item upgrade", itemUsageParam);
            return usage == ITEM_USAGE_EQUIP || usage == ITEM_USAGE_REPLACE || usage == ITEM_USAGE_BAD_EQUIP;
        },
        [this, &calculator](EquipPass::BagCopy const& copy)
        { return calculator.CalculatePiece(bot->GetItemByGuid(ObjectGuid(copy.guid))); });

    std::vector<ObjectGuid> items;
    items.reserve(selected.size());
    for (uint64_t guid : selected)
        items.emplace_back(guid);
    return items;
}

namespace
{
// SMSG_ITEM_PUSH_RESULT: guid, received, created, sendChat (uint32 each), bag slot (uint8), slot, item id (uint32 each)
constexpr std::size_t ITEM_PUSH_RESULT_BYTES = sizeof(uint64) + 3 * sizeof(uint32) + sizeof(uint8) + 2 * sizeof(uint32);
}  // namespace

void NoteItemPush(PlayerbotAI* botAI, WorldPacket const& packet)
{
    Player* const bot = botAI ? botAI->GetBot() : nullptr;
    if (!bot || packet.size() < ITEM_PUSH_RESULT_BYTES)
        return;

    WorldPacket p(packet);
    p.rpos(0);
    ObjectGuid playerGuid;
    uint32 received = 0;
    uint32 created = 0;
    uint32 sendChatMessage = 0;
    uint8 bagSlot = 0;
    uint32 itemSlot = 0;
    uint32 itemId = 0;
    p >> playerGuid >> received >> created >> sendChatMessage >> bagSlot >> itemSlot >> itemId;
    if (playerGuid != bot->GetGUID())
        return;

    ItemTemplate const* item = sObjectMgr->GetItemTemplate(itemId);
    botAI->GetAiObjectContext()
        ->GetValue<EquipPushRecord&>("equip pushed")
        ->Get()
        .Note(item && item->InventoryType != INVTYPE_NON_EQUIP);
}

bool EquipUpgradesPacketAction::Execute(Event event)
{
    if (!sPlayerbotAIConfig.AutoEquipUpgradeLoot && !sRandomPlayerbotMgr.IsRandomBot(bot))
        return false;

    // The record of wearable pushes (PlayerbotAI's hook) is read and cleared by every run: the scan below covers
    // what it announced, and a run that refuses (the PvP loadout is worn) must not leave it for a later one
    EquipPushRecord& record = botAI->GetAiObjectContext()->GetValue<EquipPushRecord&>("equip pushed")->Get();
    bool const pushed = record.Take();

    // The PvP loadout is worn: no upgrade replaces a worn item or equips a displaced PvE item
    if (Loadout::GearUpkeepHeld(bot))
        return false;
    std::string const source = event.GetSource();
    if (source == "trade status")
    {
        WorldPacket p(event.getPacket());
        p.rpos(0);
        uint32 status;
        p >> status;

        if (status != TRADE_STATUS_TRADE_ACCEPT)
            return false;
    }

    else if (source == "item push result")
    {
        // Every wearable push since the last check, not the tick's last packet
        if (!pushed)
            return false;
    }

    std::vector<ObjectGuid> const items = SelectInventoryItemsToEquip();
    EquipItems(items);
    return true;
}

bool EquipUpgradeAction::Execute(Event /*event*/)
{
    if (Loadout::GearUpkeepHeld(bot))
        return false;

    std::vector<ObjectGuid> const items = SelectInventoryItemsToEquip();
    EquipItems(items);
    return true;
}
