/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "LoadoutStore.h"

#include <algorithm>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#include "Bag.h"
#include "BotStores.h"
#include "DatabaseEnv.h"
#include "EventLog.h"
#include "Item.h"
#include "LoadoutGrantRules.h"
#include "LoadoutStoreRules.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotsDatabase.h"
#include "RandomPlayerbotMgr.h"
#include "RecordRules.h"
#include "StringFormat.h"
#include "ThreadCheck.h"

namespace LoadoutStore
{
struct Batch::Writes
{
    PlayerbotsDatabaseTransaction rows = PlayerbotsDatabase.BeginTransaction();
    CharacterDatabaseTransaction chars = CharacterDatabase.BeginTransaction();
    PlayerbotsDatabaseTransaction deletes = PlayerbotsDatabase.BeginTransaction();
    uint32 rowCount = 0;
    uint32 charCount = 0;
    uint32 deleteCount = 0;
    bool putOn = false;  // a put-on waits for the inventory save
};

namespace
{
using LoadoutStoreRules::Write;

struct Entry
{
    uint8 set;
    uint8 key;
    uint32 itemGuid;
    Item* item;  // sets 0-2: owned while the bot is online, nullptr while it is offline; set 3: always nullptr
};

using Entries = std::vector<Entry>;

std::unordered_map<uint32, Entries>& Rows()
{
    static std::unordered_map<uint32, Entries> rows;
    return rows;
}

// The bots with a row of set 2 or 3 (WearsPvpSet): written by the world thread, read by any
std::shared_mutex& PvpLock()
{
    static std::shared_mutex lock;
    return lock;
}

std::unordered_set<uint32>& PvpWorn()
{
    static std::unordered_set<uint32> worn;
    return worn;
}

// After every change of a bot's rows
void NoteRows(uint32 guid)
{
    std::vector<uint8> sets;
    auto const it = Rows().find(guid);
    if (it != Rows().end())
        for (Entry const& entry : it->second)
            sets.push_back(entry.set);

    bool const wears = LoadoutStoreRules::WearsPvpSet(sets);
    std::unique_lock lock(PvpLock());
    if (wears)
        PvpWorn().insert(guid);
    else
        PvpWorn().erase(guid);
}

void Free(Entries& entries)
{
    for (Entry& entry : entries)
    {
        delete entry.item;  // never in a world or an update queue: the core's delete of an item out of storage
        entry.item = nullptr;
    }
}

Entry* Find(uint32 guid, uint8 set, uint8 key)
{
    auto const it = Rows().find(guid);
    if (it == Rows().end())
        return nullptr;

    for (Entry& entry : it->second)
        if (entry.set == set && entry.key == key)
            return &entry;

    return nullptr;
}

void Erase(uint32 guid, uint8 set, uint8 key)
{
    auto const it = Rows().find(guid);
    if (it == Rows().end())
        return;

    Entries& entries = it->second;
    entries.erase(std::remove_if(entries.begin(), entries.end(),
                                 [set, key](Entry const& e) { return e.set == set && e.key == key; }),
                  entries.end());
    if (entries.empty())
        Rows().erase(it);
}

PlayerbotsDatabasePreparedStatement* DeleteStatement(uint32 guid, uint8 set, uint8 key)
{
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_DEL_LOADOUT_STORE);
    stmt->SetData(0, guid);
    stmt->SetData(1, set);
    stmt->SetData(2, key);
    return stmt;
}

void AppendRow(Batch& batch, uint32 guid, uint8 set, uint8 key, uint32 itemGuid)
{
    PlayerbotsDatabasePreparedStatement* stmt = PlayerbotsDatabase.GetPreparedStatement(PLAYERBOTS_REP_LOADOUT_STORE);
    stmt->SetData(0, guid);
    stmt->SetData(1, set);
    stmt->SetData(2, key);
    stmt->SetData(3, itemGuid);
    batch.writes->rows->Append(stmt);
    ++batch.writes->rowCount;
}

void AppendDelete(Batch& batch, uint32 guid, uint8 set, uint8 key)
{
    batch.writes->deletes->Append(DeleteStatement(guid, set, key));
    ++batch.writes->deleteCount;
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

std::string StoreBody(Batch& batch, Player* bot, uint8 slot, uint8 set, uint8 key)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Item* const item = slot < LoadoutStoreRules::SLOTS ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot) : nullptr;
    LoadoutStoreRules::StoreInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.set = set;
    in.slot = slot;
    in.key = key;
    in.worn = item != nullptr;
    in.stored = Find(guid, set, key) != nullptr;
    in.canUnequip = item && bot->CanUnequipItem(Pos(slot), false) == EQUIP_ERR_OK;
    LoadoutStoreRules::StoreStep const step = LoadoutStoreRules::StoreStepOf(in);
    if (step != LoadoutStoreRules::StoreStep::Store)
        return LoadoutStoreRules::StoreStepName(step);

    uint32 const itemGuid = item->GetGUID().GetCounter();
    for (Write const write : LoadoutStoreRules::StoreWrites())
    {
        if (write == Write::StoreRow)
        {
            AppendRow(batch, guid, set, key, itemGuid);
            continue;
        }

        // As a mailed item (MailHandler): out of storage, world and update queue with its mods and set bonus off and
        // its owner kept; its inventory row deleted and its item row saved. Never ITEM_REMOVED: SaveToDB would delete
        // the item row and the Item
        bot->MoveItemFromInventory(INVENTORY_SLOT_BAG_0, slot, true);
        item->DeleteFromInventoryDB(batch.writes->chars);
        if (item->GetState() == ITEM_UNCHANGED)
            item->FSetState(ITEM_CHANGED);
        item->SaveToDB(batch.writes->chars);
        ++batch.writes->charCount;
    }

    // A worn PvP item taken off loses its marker (the way back)
    Entry const* const mark = Find(guid, LoadoutStoreRules::PVP_WORN_SET, slot);
    if (mark && mark->itemGuid == itemGuid)
    {
        AppendDelete(batch, guid, LoadoutStoreRules::PVP_WORN_SET, slot);
        Erase(guid, LoadoutStoreRules::PVP_WORN_SET, slot);
    }

    Rows()[guid].push_back({set, key, itemGuid, item});
    NoteRows(guid);
    return "";
}

std::string RestoreBody(Batch& batch, Player* bot, uint8 set, uint8 key, uint8 dest)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Entry* const entry = Find(guid, set, key);
    Item* const item = entry ? entry->item : nullptr;
    bool const destOk = dest < LoadoutStoreRules::SLOTS;
    uint16 pos = 0;
    LoadoutStoreRules::RestoreInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.set = set;
    in.key = key;
    in.slot = dest;
    in.stored = item != nullptr;
    in.worn = destOk && bot->GetItemByPos(INVENTORY_SLOT_BAG_0, dest);
    in.canEquip = item && destOk && bot->CanEquipItem(dest, pos, item, false) == EQUIP_ERR_OK && pos == Pos(dest);
    LoadoutStoreRules::RestoreStep const step = LoadoutStoreRules::RestoreStepOf(in);
    if (step != LoadoutStoreRules::RestoreStep::Restore)
        return LoadoutStoreRules::RestoreStepName(step);

    for (Write const write : LoadoutStoreRules::RestoreWrites())
    {
        if (write == Write::DeleteStoreRow)
        {
            AppendDelete(batch, guid, set, key);
            continue;
        }

        // The empty slot's branch of EquipItem sets the item ITEM_CHANGED; ITEM_NEW makes the batch's inventory save
        // insert the inventory row the store deleted (and replace the item row)
        {
            EventLog::SourceScope const back(RecordRules::GEAR_BACK_SOURCE);
            bot->EquipItem(pos, item, true);
        }
        item->SetState(ITEM_NEW, bot);
        bot->ItemAddedQuestCheck(item->GetEntry(), item->GetCount());
        batch.writes->putOn = true;
    }

    // The bot owns the Item now
    Erase(guid, set, key);
    NoteRows(guid);
    return "";
}

std::string MarkBody(Batch& batch, Player* bot, uint8 slot)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Item* const item = slot < LoadoutStoreRules::SLOTS ? bot->GetItemByPos(INVENTORY_SLOT_BAG_0, slot) : nullptr;
    LoadoutStoreRules::StoreInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.mark = true;
    in.set = LoadoutStoreRules::PVP_WORN_SET;
    in.slot = slot;
    in.key = slot;
    in.worn = item != nullptr;
    in.stored = Find(guid, LoadoutStoreRules::PVP_WORN_SET, slot) != nullptr;
    LoadoutStoreRules::StoreStep const step = LoadoutStoreRules::StoreStepOf(in);
    if (step != LoadoutStoreRules::StoreStep::Store)
        return LoadoutStoreRules::StoreStepName(step);

    uint32 const itemGuid = item->GetGUID().GetCounter();
    AppendRow(batch, guid, LoadoutStoreRules::PVP_WORN_SET, slot, itemGuid);
    Rows()[guid].push_back({LoadoutStoreRules::PVP_WORN_SET, slot, itemGuid, nullptr});
    NoteRows(guid);
    return "";
}

std::string UnmarkBody(Batch& batch, Player* bot, uint8 slot)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    if (!Find(guid, LoadoutStoreRules::PVP_WORN_SET, slot))
        return LoadoutStoreRules::RestoreStepName(LoadoutStoreRules::RestoreStep::NoRow);

    AppendDelete(batch, guid, LoadoutStoreRules::PVP_WORN_SET, slot);
    Erase(guid, LoadoutStoreRules::PVP_WORN_SET, slot);
    NoteRows(guid);
    return "";
}

std::string AddBody(Batch& batch, Player* bot, uint8 set, uint8 key, Item* item)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    LoadoutStoreRules::StoreInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.set = set;
    in.slot = key;
    in.key = key;
    in.worn = item && item->GetOwnerGUID() == bot->GetGUID();
    in.stored = Find(guid, set, key) != nullptr;
    LoadoutStoreRules::StoreStep const step = LoadoutStoreRules::StoreStepOf(in);
    if (step != LoadoutStoreRules::StoreStep::Store)
        return LoadoutStoreRules::StoreStepName(step);

    // The store row first (StoreWrites' order), then the new item row; a random property queued the Item for its
    // owner's save, which must not write an inventory row for it
    uint32 const itemGuid = item->GetGUID().GetCounter();
    AppendRow(batch, guid, set, key, itemGuid);
    item->RemoveFromUpdateQueueOf(bot);
    item->SaveToDB(batch.writes->chars);
    ++batch.writes->charCount;
    Rows()[guid].push_back({set, key, itemGuid, item});
    NoteRows(guid);
    return "";
}

std::string TakeBody(Batch& batch, Player* bot, uint32 itemGuid, uint8 set, uint8 key)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Item* const item = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
    bool const inBags = item && Player::IsInventoryPos(item->GetBagSlot(), item->GetSlot()) && !item->IsNotEmptyBag();
    LoadoutStoreRules::BagMoveInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.take = true;
    in.set = set;
    in.key = key;
    in.wearsPvp = WearsPvpSet(guid);
    in.inBags = inBags;
    in.fits = inBags && key < LoadoutStoreRules::SLOTS && bot->FindEquipSlot(item->GetTemplate(), key, true) == key;
    in.stored = Find(guid, set, key) != nullptr;
    LoadoutStoreRules::BagMoveStep const step = LoadoutStoreRules::BagMoveStepOf(in);
    if (step != LoadoutStoreRules::BagMoveStep::Move)
        return LoadoutStoreRules::BagMoveStepName(step);

    for (Write const write : LoadoutStoreRules::TakeWrites())
    {
        if (write == Write::StoreRow)
        {
            AppendRow(batch, guid, set, key, itemGuid);
            continue;
        }

        // As StoreBody's take-off; a bought item still ITEM_NEW keeps that state, so SaveToDB writes its first row
        bot->MoveItemFromInventory(item->GetBagSlot(), item->GetSlot(), true);
        item->DeleteFromInventoryDB(batch.writes->chars);
        if (item->GetState() == ITEM_UNCHANGED)
            item->FSetState(ITEM_CHANGED);
        item->SaveToDB(batch.writes->chars);
        ++batch.writes->charCount;
    }

    Rows()[guid].push_back({set, key, itemGuid, item});
    NoteRows(guid);
    return "";
}

std::string PutBody(Batch& batch, Player* bot, uint8 set, uint8 key)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Entry* const entry = Find(guid, set, key);
    Item* const item = entry ? entry->item : nullptr;
    ItemPosCountVec dest;
    // One empty bag slot, never a stack the item would merge into (the merge deletes the Item)
    bool const room = item && bot->CanStoreItem(NULL_BAG, NULL_SLOT, dest, item, false) == EQUIP_ERR_OK &&
                      dest.size() == 1 && !bot->GetItemByPos(dest.front().pos);
    LoadoutStoreRules::BagMoveInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.take = false;
    in.set = set;
    in.key = key;
    in.wearsPvp = WearsPvpSet(guid);
    in.stored = item != nullptr;
    in.bagRoom = room;
    LoadoutStoreRules::BagMoveStep const step = LoadoutStoreRules::BagMoveStepOf(in);
    if (step != LoadoutStoreRules::BagMoveStep::Move)
        return LoadoutStoreRules::BagMoveStepName(step);

    for (Write const write : LoadoutStoreRules::PutWrites())
    {
        if (write == Write::DeleteStoreRow)
        {
            AppendDelete(batch, guid, set, key);
            continue;
        }

        // As a mail's item taken (MailHandler): ITEM_NEW, so the batch's inventory save inserts its inventory row
        bot->MoveItemToInventory(dest, item, true, false);
        batch.writes->putOn = true;
    }

    // The bot owns the Item now
    Erase(guid, set, key);
    NoteRows(guid);
    return "";
}

std::string DiscardBody(Batch& batch, Player* bot, uint8 set, uint8 key)
{
    uint32 const guid = bot->GetGUID().GetCounter();
    Entry* const entry = Find(guid, set, key);
    LoadoutGrantRules::DiscardInput in;
    in.random = sRandomPlayerbotMgr.IsRandomBot(bot);
    in.inWorld = bot->IsInWorld();
    in.set = set;
    in.stored = entry && entry->item;
    in.wearsPvp = WearsPvpSet(guid);
    LoadoutGrantRules::DiscardStep const step = LoadoutGrantRules::DiscardStepOf(in);
    if (step != LoadoutGrantRules::DiscardStep::Discard)
        return LoadoutGrantRules::DiscardStepName(step);

    for (Write const write : LoadoutGrantRules::DiscardWrites())
    {
        if (write == Write::DeleteStoreRow)
        {
            AppendDelete(batch, guid, set, key);
            continue;
        }

        // The item row (it has no inventory row while stored)
        Item::DeleteFromDB(batch.writes->chars, entry->itemGuid);
        ++batch.writes->charCount;
    }

    delete entry->item;  // in no container, world or update queue (as Free)
    entry->item = nullptr;
    Erase(guid, set, key);
    NoteRows(guid);
    return "";
}

// One primitive: into the caller's batch, or into its own sent at once
template <typename Body>
std::string Run(Player* bot, Batch* batch, Body const& body)
{
    PerfMonitorOperation* const pmo = sPerfMonitor.start(PERF_MON_TOTAL, "Loadout store");
    std::string refusal;
    if (batch)
        refusal = body(*batch);
    else
    {
        Batch own(bot);
        refusal = body(own);
        own.Commit();
    }

    if (pmo)
        pmo->finish();

    return refusal;
}
}  // namespace

Batch::Batch(Player* bot) : bot(bot), writes(std::make_unique<Writes>()) {}

Batch::~Batch() { Commit(); }

void Batch::Commit()
{
    Writes& w = *writes;
    if (!w.rowCount && !w.charCount && !w.deleteCount && !w.putOn)
        return;

    for (Write const write : LoadoutStoreRules::BatchWrites())
    {
        switch (write)
        {
            case Write::StoreRow:
                if (w.rowCount)
                    PlayerbotsDatabase.CommitTransaction(w.rows);
                break;
            case Write::TakeOff:
                break;  // appended at each take-off
            case Write::PutOn:
                if (w.putOn)
                {
                    bot->SaveInventoryAndGoldToDB(w.chars);
                    ++w.charCount;
                }
                if (w.charCount)
                    CharacterDatabase.CommitTransaction(w.chars);
                break;
            case Write::DeleteStoreRow:
                if (w.deleteCount)
                    PlayerbotsDatabase.CommitTransaction(w.deletes);
                break;
        }
    }

    writes = std::make_unique<Writes>();
}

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

    for (auto const& [guid, entries] : Rows())
        NoteRows(guid);

    if (count)
        LOG_INFO("server.loading", ">> {} store rows of {} bots in the loadout store ({} wear their PvP set)", count,
                 Rows().size(), PvpWorn().size());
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
            Item* const held = bot->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(itemGuid));
            bool claimed = false;  // one Item per guid: a second item-holding row of it is dropped
            // Every row of the item (a stop inside a swap can leave a set-1 row beside the set-3 marker of one item)
            for (size_t i = 0; i < entries.size(); ++i)
            {
                Entry& entry = entries[i];
                if (entry.itemGuid != itemGuid)
                    continue;

                LoadoutStoreRules::LoadInput in;
                in.set = entry.set;
                in.itemRow = true;
                in.owner = fields[13].Get<uint32>();
                in.bot = guid;
                in.inInventory = !fields[14].IsNull();
                in.held = held != nullptr || claimed;
                in.wornAtKey = held && held->GetBagSlot() == INVENTORY_SLOT_BAG_0 && held->GetSlot() == entry.key;
                Item* item = nullptr;
                if (LoadoutStoreRules::HoldsItems(entry.set) && in.owner == in.bot && !in.inInventory && !in.held)
                {
                    uint32 const itemEntry = fields[12].Get<uint32>();
                    ItemTemplate const* proto = sObjectMgr->GetItemTemplate(itemEntry);
                    item = proto ? NewItemOrBag(proto) : nullptr;
                    if (item && !item->LoadFromDB(itemGuid, bot->GetGUID(), fields, itemEntry))
                    {
                        delete item;
                        item = nullptr;
                    }
                    in.loaded = item != nullptr;
                }

                LoadoutStoreRules::Load const load = LoadoutStoreRules::LoadOf(in);
                loads[i] = load;
                // The bot wears or carries it (no second Item of that guid): its next save writes the inventory row
                // again, in case a store's take-off commits after this login's inventory load and deletes that row
                if (held && load == LoadoutStoreRules::Load::InInventory)
                    held->SetState(ITEM_CHANGED, bot);
                if (load != LoadoutStoreRules::Load::Keep || !item)
                    continue;

                item->FSetState(ITEM_UNCHANGED);  // a constructed Item is ITEM_NEW; this one has its row
                entry.item = item;
                claimed = true;
            }
        } while (result->NextRow());
    }

    for (size_t i = entries.size(); i-- > 0;)
    {
        if (loads[i] == LoadoutStoreRules::Load::Keep)
            continue;

        Entry const& entry = entries[i];
        LOG_WARN("playerbots", "Loadout store: {} (#{}) set {} key {} item {} dropped at login: {}", bot->GetName(),
                 guid, entry.set, entry.key, entry.itemGuid, LoadoutStoreRules::LoadName(loads[i]));
        PlayerbotsDatabase.Execute(DeleteStatement(guid, entry.set, entry.key));
        entries.erase(entries.begin() + i);
    }

    if (entries.empty())
        Rows().erase(it);

    NoteRows(guid);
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
    NoteRows(guid);
}

std::string Store(Player* bot, uint8 slot, uint8 set, uint8 key, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Store");
    return Run(bot, batch, [&](Batch& b) { return StoreBody(b, bot, slot, set, key); });
}

std::string Restore(Player* bot, uint8 set, uint8 key, uint8 dest, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Restore");
    return Run(bot, batch, [&](Batch& b) { return RestoreBody(b, bot, set, key, dest); });
}

std::string Mark(Player* bot, uint8 slot, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Mark");
    return Run(bot, batch, [&](Batch& b) { return MarkBody(b, bot, slot); });
}

std::string Unmark(Player* bot, uint8 slot, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Unmark");
    return Run(bot, batch, [&](Batch& b) { return UnmarkBody(b, bot, slot); });
}

std::string Add(Player* bot, uint8 set, uint8 key, Item* item, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Add");
    return Run(bot, batch, [&](Batch& b) { return AddBody(b, bot, set, key, item); });
}

bool SaveItem(Player* bot, uint8 set, uint8 key, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::SaveItem");
    Item* const item = StoredItem(bot, set, key);
    if (!item)
        return false;

    Run(bot, batch,
        [&](Batch& b)
        {
            // as AddBody: the owner's save must not write an inventory row for it
            item->RemoveFromUpdateQueueOf(bot);
            item->SaveToDB(b.writes->chars);
            ++b.writes->charCount;
            return std::string();
        });
    return true;
}

std::string Discard(Player* bot, uint8 set, uint8 key, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::Discard");
    return Run(bot, batch, [&](Batch& b) { return DiscardBody(b, bot, set, key); });
}

std::string TakeFromBags(Player* bot, uint32 itemGuid, uint8 set, uint8 key, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::TakeFromBags");
    return Run(bot, batch, [&](Batch& b) { return TakeBody(b, bot, itemGuid, set, key); });
}

void NotePvpStored(Player* bot, uint32 entry, PvpStoredBy by)
{
    EventLog::Emit(bot, EventLog::EventType::Loadout, "pvp stored", uint32(by), entry);
}

std::string PutInBags(Player* bot, uint8 set, uint8 key, Batch* batch)
{
    PLAYERBOT_CHECK_WORLD_THREAD("LoadoutStore::PutInBags");
    return Run(bot, batch, [&](Batch& b) { return PutBody(b, bot, set, key); });
}

std::vector<uint8> StoredSlots(Player* bot, uint8 set)
{
    std::vector<uint8> slots;
    auto const it = Rows().find(bot->GetGUID().GetCounter());
    if (it == Rows().end())
        return slots;

    for (Entry const& entry : it->second)
        if (entry.set == set && (entry.item || !LoadoutStoreRules::HoldsItems(set)))
            slots.push_back(entry.key);

    std::sort(slots.begin(), slots.end());
    return slots;
}

Item* StoredItem(Player* bot, uint8 set, uint8 key)
{
    Entry const* const entry = Find(bot->GetGUID().GetCounter(), set, key);
    return entry ? entry->item : nullptr;
}

uint32 RowItem(Player* bot, uint8 set, uint8 key)
{
    Entry const* const entry = Find(bot->GetGUID().GetCounter(), set, key);
    return entry ? entry->itemGuid : 0;
}

uint32 StoredCount(uint32 guid)
{
    auto const it = Rows().find(guid);
    return it == Rows().end() ? 0 : uint32(it->second.size());
}

bool WearsPvpSet(uint32 guid)
{
    std::shared_lock lock(PvpLock());
    return PvpWorn().contains(guid);
}

std::vector<std::string> ItemLines(Player* bot, int32 slot)
{
    std::vector<std::string> lines;
    uint32 const guid = bot->GetGUID().GetCounter();
    auto const it = Rows().find(guid);
    for (uint8 s = 0; s < LoadoutStoreRules::SLOTS; ++s)
    {
        if (slot >= 0 && s != slot)
            continue;

        if (Item const* worn = bot->GetItemByPos(INVENTORY_SLOT_BAG_0, s))
        {
            Entry const* const mark = Find(guid, LoadoutStoreRules::PVP_WORN_SET, s);
            bool const marked = mark && mark->itemGuid == worn->GetGUID().GetCounter();
            lines.push_back(ItemText(worn, s, marked ? "worn set=3" : "worn"));
        }

        if (it != Rows().end())
            for (Entry const& entry : it->second)
                if (entry.key == s && entry.item)
                    lines.push_back(ItemText(entry.item, s, "stored") + " set=" + std::to_string(entry.set));
    }

    return lines;
}
}  // namespace LoadoutStore
