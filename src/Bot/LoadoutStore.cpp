/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LoadoutStore.h"

#include <algorithm>
#include <unordered_map>

#include "Bag.h"
#include "BotStores.h"
#include "DatabaseEnv.h"
#include "Item.h"
#include "LoadoutStoreRules.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotsDatabase.h"
#include "RandomPlayerbotMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"

namespace LoadoutStore
{
namespace
{
using LoadoutStoreRules::Write;

constexpr uint8 STORE_SET = 0;  // the one set Store fills (WLO5 numbers the sets)

struct Entry
{
    uint8 set;
    uint8 slot;
    uint32 itemGuid;
    Item* item;  // owned while the bot is online, nullptr while it is offline
};

using Entries = std::vector<Entry>;

std::unordered_map<uint32, Entries>& Rows()
{
    static std::unordered_map<uint32, Entries> rows;
    return rows;
}

void Free(Entries& entries)
{
    for (Entry& entry : entries)
    {
        delete entry.item;  // never in a world or an update queue: the core's delete of an item out of storage
        entry.item = nullptr;
    }
}

Entry* Find(uint32 guid, uint8 set, uint8 slot)
{
    auto const it = Rows().find(guid);
    if (it == Rows().end())
        return nullptr;

    for (Entry& entry : it->second)
        if (entry.set == set && entry.slot == slot)
            return &entry;

    return nullptr;
}

void DeleteRow(uint32 guid, uint8 set, uint8 slot)
{
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_LOADOUT_STORE);
    stmt->SetData(0, guid);
    stmt->SetData(1, set);
    stmt->SetData(2, slot);
    PlayerbotsDatabase.Execute(stmt);
}

uint16 Pos(uint8 slot) { return uint16((INVENTORY_SLOT_BAG_0 << 8) | slot); }

std::string ItemText(Item const* item, uint8 slot, char const* where)
{
    return Acore::StringFormat(
        "slot={} guid={} entry={} ench={},{} gems={},{},{},{},{} suffix={} dur={} where={}", slot,
        item->GetGUID().GetCounter(), item->GetEntry(), item->GetEnchantmentId(PERM_ENCHANTMENT_SLOT),
        item->GetEnchantmentId(TEMP_ENCHANTMENT_SLOT), item->GetEnchantmentId(SOCK_ENCHANTMENT_SLOT),
        item->GetEnchantmentId(SOCK_ENCHANTMENT_SLOT_2), item->GetEnchantmentId(SOCK_ENCHANTMENT_SLOT_3),
        item->GetEnchantmentId(BONUS_ENCHANTMENT_SLOT), item->GetEnchantmentId(PRISMATIC_ENCHANTMENT_SLOT),
        item->GetItemRandomPropertyId(), item->GetUInt32Value(ITEM_FIELD_DURABILITY), where);
}

std::string StoreBody(Player* bot, uint8 slot)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Item* const item = slot < LoadoutStoreRules::SLOTS ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot) : nullptr;
    LoadoutStoreRules::StoreInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.slot = slot;
    in.worn = item != nullptr;
    in.stored = Find(guid, STORE_SET, slot) != nullptr;
    in.canUnequip = item && bot->CanUnequipItem(Pos(slot), false) == EQUIP_ERR_OK;
    LoadoutStoreRules::StoreStep const step = LoadoutStoreRules::StoreStepOf(in);
    if (step != LoadoutStoreRules::StoreStep::Store)
        return LoadoutStoreRules::StoreStepName(step);

    uint32 const itemGuid = item->GetGUID().GetCounter();
    for (Write const write : LoadoutStoreRules::StoreWrites())
    {
        if (write == Write::StoreRow)
        {
            PlayerbotsDatabasePreparedStatement* stmt =
                PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_LOADOUT_STORE);
            stmt->SetData(0, guid);
            stmt->SetData(1, STORE_SET);
            stmt->SetData(2, slot);
            stmt->SetData(3, itemGuid);
            PlayerbotsDatabase.Execute(stmt);
            continue;
        }

        // As a mailed item (MailHandler): out of storage, world and update queue with its mods and set bonus off and
        // its owner kept; its inventory row deleted and its item row saved. Never ITEM_REMOVED: SaveToDB would delete
        // the item row and the Item
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        bot->MoveItemFromInventory(INVENTORY_SLOT_BAG_0, slot, true);
        item->DeleteFromInventoryDB(trans);
        if (item->GetState() == ITEM_UNCHANGED)
            item->FSetState(ITEM_CHANGED);
        item->SaveToDB(trans);
        CharacterDatabase.CommitTransaction(trans);
    }

    Rows()[guid].push_back({STORE_SET, slot, itemGuid, item});
    return "";
}

std::string RestoreBody(Player* bot, uint8 set, uint8 slot)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Entry* const entry = Find(guid, set, slot);
    Item* const item = entry ? entry->item : nullptr;
    uint16 dest = 0;
    LoadoutStoreRules::RestoreInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.slot = slot;
    in.stored = item != nullptr;
    in.worn = slot < LoadoutStoreRules::SLOTS && bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot);
    in.canEquip = item && bot->CanEquipItem(slot, dest, item, false) == EQUIP_ERR_OK && dest == Pos(slot);
    LoadoutStoreRules::RestoreStep const step = LoadoutStoreRules::RestoreStepOf(in);
    if (step != LoadoutStoreRules::RestoreStep::Restore)
        return LoadoutStoreRules::RestoreStepName(step);

    for (Write const write : LoadoutStoreRules::RestoreWrites())
    {
        if (write == Write::DeleteStoreRow)
        {
            DeleteRow(guid, set, slot);
            continue;
        }

        // The empty slot's branch of EquipItem sets the item ITEM_CHANGED; ITEM_NEW makes the inventory save insert
        // the inventory row the store deleted (and replace the item row)
        bot->EquipItem(dest, item, true);
        item->SetState(ITEM_NEW, bot);
        bot->ItemAddedQuestCheck(item->GetEntry(), item->GetCount());
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        bot->SaveInventoryAndGoldToDB(trans);
        CharacterDatabase.CommitTransaction(trans);
    }

    // The bot owns the Item now
    Entries& entries = Rows()[guid];
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [set, slot](Entry const& e) { return e.set == set && e.slot == slot; }),
                  entries.end());
    if (entries.empty())
        Rows().erase(guid);

    return "";
}
}  // namespace

void Load()
{
    BotStores::RegisterForget("loadout store", Forget);

    uint32 count = 0;
    PlayerbotsDatabasePreparedStatement* stmt =
        PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_SEL_LOADOUT_STORE_ALL);
    if (PreparedQueryResult result = PlayerbotsDatabase.Query(stmt))
    {
        do
        {
            Field* fields = result->Fetch();
            Rows()[fields[0].Get<uint32>()].push_back(
                {fields[1].Get<uint8>(), fields[2].Get<uint8>(), fields[3].Get<uint32>(), nullptr});
            ++count;
        } while (result->NextRow());
    }

    if (count)
        LOG_INFO("server.loading", ">> {} stored items of {} bots in the loadout store", count, Rows().size());
}

void LoadFor(Player* bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::LoadFor");
    uint32 const guid = bot->GetGUID().GetCounter();
    auto const it = Rows().find(guid);
    if (it == Rows().end())
        return;

    PerfMonitorOperation* const pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Loadout store");
    Entries& entries = it->second;
    Free(entries);  // a login reads the items again

    std::string ids;
    for (Entry const& entry : entries)
        ids += (ids.empty() ? "" : ",") + std::to_string(entry.itemGuid);

    // The login exception (world thread, factory and login paths): fields 0-10 in Item::LoadFromDB's order
    std::vector<LoadoutStoreRules::Load> loads(entries.size(), LoadoutStoreRules::Load::NoItemRow);
    if (QueryResult result = CharacterDatabase.Query(
            "SELECT ii.creatorGuid, ii.giftCreatorGuid, ii.count, ii.duration, ii.charges, ii.flags, ii.enchantments, "
            "ii.randomPropertyId, ii.durability, ii.playedTime, ii.text, ii.guid, ii.itemEntry, ii.owner_guid, "
            "ci.item FROM item_instance ii LEFT JOIN character_inventory ci ON ci.item = ii.guid WHERE "
            "ii.guid IN ({})",
            ids))
    {
        do
        {
            Field* fields = result->Fetch();
            uint32 const itemGuid = fields[11].Get<uint32>();
            auto const found = std::find_if(entries.begin(), entries.end(),
                                            [itemGuid](Entry const& e) { return e.itemGuid == itemGuid; });
            if (found == entries.end())
                continue;

            LoadoutStoreRules::LoadInput in;
            in.itemRow = true;
            in.owner = fields[13].Get<uint32>();
            in.bot = guid;
            in.inInventory = !fields[14].IsNull();
            Item* const held = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
            in.held = held != nullptr;
            Item* item = nullptr;
            if (in.owner == in.bot && !in.inInventory && !in.held)
            {
                uint32 const entry = fields[12].Get<uint32>();
                ItemTemplate const* proto = sObjectMgr->GetItemTemplate(entry);
                item = proto ? NewItemOrBag(proto) : nullptr;
                if (item && !item->LoadFromDB(itemGuid, bot->GetGUID(), fields, entry))
                {
                    delete item;
                    item = nullptr;
                }
                in.loaded = item != nullptr;
            }

            LoadoutStoreRules::Load const load = LoadoutStoreRules::LoadOf(in);
            loads[found - entries.begin()] = load;
            // The bot wears or carries it (no second Item of that guid): its next save writes the inventory row again,
            // in case a store's take-off commits after this login's inventory load and deletes that row
            if (held && load == LoadoutStoreRules::Load::InInventory)
                held->SetState(ITEM_CHANGED, bot);
            if (load != LoadoutStoreRules::Load::Keep)
                continue;

            item->FSetState(ITEM_UNCHANGED);  // a constructed Item is ITEM_NEW; this one has its row
            found->item = item;
        } while (result->NextRow());
    }

    for (size_t i = entries.size(); i-- > 0;)
    {
        if (loads[i] == LoadoutStoreRules::Load::Keep)
            continue;

        Entry const& entry = entries[i];
        LOG_WARN("playerbots", "Loadout store: {} (#{}) set {} slot {} item {} dropped at login: {}", bot->GetName(),
                 guid, entry.set, entry.slot, entry.itemGuid, LoadoutStoreRules::LoadName(loads[i]));
        DeleteRow(guid, entry.set, entry.slot);
        entries.erase(entries.begin() + i);
    }

    if (entries.empty())
        Rows().erase(it);

    if (pmo)
        pmo->finish();
}

void OnLogout(Player* bot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::OnLogout");
    auto const it = Rows().find(bot->GetGUID().GetCounter());
    if (it != Rows().end())
        Free(it->second);
}

void Forget(uint32 guid)
{
    auto const it = Rows().find(guid);
    if (it == Rows().end())
        return;

    Free(it->second);
    Rows().erase(it);
}

std::string Store(Player* bot, uint8 slot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Store");
    PerfMonitorOperation* const pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Loadout store");
    std::string const refusal = StoreBody(bot, slot);
    if (pmo)
        pmo->finish();

    return refusal;
}

std::string Restore(Player* bot, uint8 set, uint8 slot)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Restore");
    PerfMonitorOperation* const pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Loadout store");
    std::string const refusal = RestoreBody(bot, set, slot);
    if (pmo)
        pmo->finish();

    return refusal;
}

std::vector<uint8> StoredSlots(Player* bot, uint8 set)
{
    std::vector<uint8> slots;
    auto const it = Rows().find(bot->GetGUID().GetCounter());
    if (it == Rows().end())
        return slots;

    for (Entry const& entry : it->second)
        if (entry.set == set && entry.item)
            slots.push_back(entry.slot);

    std::sort(slots.begin(), slots.end());
    return slots;
}

uint32 StoredCount(uint32 guid)
{
    auto const it = Rows().find(guid);
    return it == Rows().end() ? 0 : uint32(it->second.size());
}

std::vector<std::string> ItemLines(Player* bot, int32 slot)
{
    std::vector<std::string> lines;
    auto const it = Rows().find(bot->GetGUID().GetCounter());
    for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
    {
        if (slot >= 0 && s != slot)
            continue;

        if (Item const* worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, s))
            lines.push_back(ItemText(worn, s, "worn"));

        if (it != Rows().end())
            for (Entry const& entry : it->second)
                if (entry.slot == s && entry.item)
                    lines.push_back(ItemText(entry.item, s, "stored"));
    }

    return lines;
}
}  // namespace LoadoutStore
