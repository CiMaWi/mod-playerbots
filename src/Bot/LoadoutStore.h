/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTSTORE_H
#define _PLAYERBOT_LOADOUTSTORE_H

#include <memory>
#include <string>
#include <vector>

#include "Define.h"

class Item;
class Player;

// Loadouts WLO4, WLO5b: a random bot's store of equipped items it took off (playerbots_loadout_store; rules and the
// sets in Factory/LoadoutStoreRules.h). A stored item keeps its item_instance row and has no character_inventory row,
// as a mailed item; while the bot is online the store holds it as an Item that is in no container, no world and no
// update queue. A row of set 3 only marks a worn PvP item. The only mover of stored items (R1). World thread only,
// except WearsPvpSet, and StoredSlots and StoredItem, which the bot's own map thread may read too: the world thread,
// the only writer, waits while maps update (MapMgr::Update). It changes nothing on the item.
namespace LoadoutStore
{
// One swap's writes (WLO5b, the two databases' crash window): a primitive given a batch adds its writes to it, and
// Commit sends them in LoadoutStoreRules::BatchWrites' order: every store row, then one characters transaction with
// the take-offs and one inventory save for the put-ons, then every row delete. Without a batch a primitive sends its
// own at once
struct Batch
{
    explicit Batch(Player* bot);
    ~Batch();  // sends what Commit has not
    Batch(Batch const&) = delete;
    Batch& operator=(Batch const&) = delete;
    void Commit();

    struct Writes;
    Player* bot;
    std::unique_ptr<Writes> writes;
};

// Startup: every store row, one query; registers the store's forget
void Load();

// The bot's login (the world thread's login block): its stored items from the characters DB, one query when it has
// rows; a row the load rule drops is deleted and logged
void LoadFor(Player* bot);

// The bot's logout: its Items are freed, its rows stay
void OnLogout(Player* bot);

// A bot's delete (BotStores' forget): its Items and rows in memory
void Forget(uint32 guid);

// The worn item of an equipment slot into a set 0-2 under key; a set-3 marker of that item goes with it: "" when
// stored, else the refusal
std::string Store(Player* bot, uint8 slot, uint8 set, uint8 key, Batch* batch = nullptr);

// The item stored under the set's key onto the empty slot dest: "" when restored, else the refusal
std::string Restore(Player* bot, uint8 set, uint8 key, uint8 dest, Batch* batch = nullptr);

// A set-3 row for the worn item of the slot (a PvP item put on), or its delete: "" when done, else the refusal
std::string Mark(Player* bot, uint8 slot, Batch* batch = nullptr);
std::string Unmark(Player* bot, uint8 slot, Batch* batch = nullptr);

// Test-only (fixture pvpset): a new item of the bot (Item::CreateItem, in no container) into a set 0-2 under key: its
// store row, then its item_instance row. "" when added (the store owns the Item), else the refusal (the caller's)
std::string Add(Player* bot, uint8 set, uint8 key, Item* item, Batch* batch = nullptr);

// The item stored under the set's key (sets 0-2) saved after a change of its enchants or gems, which put it into its
// owner's update queue: taken from it, its item_instance row written. False when none is stored there
bool SaveItem(Player* bot, uint8 set, uint8 key, Batch* batch = nullptr);

// Loadouts WLO7, test-only (the ladder's grant on a test server, fixture pvpset): the item stored under a set-1 key
// destroyed: its item row's delete, then its store row's (LoadoutGrantRules::DiscardWrites). "" when discarded, else
// the refusal (LoadoutGrantRules::DiscardStepOf: never while the PvP set is worn, never another set)
std::string Discard(Player* bot, uint8 set, uint8 key, Batch* batch = nullptr);

// Loadouts WLO6b: the item of that guid in the bot's backpack or bags into set 0 or 1 under key (the equipment slot it
// goes on), as Store takes a worn one: "" when stored, else the refusal (LoadoutStoreRules::BagMoveStepOf)
std::string TakeFromBags(Player* bot, uint32 itemGuid, uint8 set, uint8 key, Batch* batch = nullptr);

// Loadouts WLO6b: the item stored under the set's key (set 0 or 1) into a free bag slot, as Restore puts one on: ""
// when moved, else the refusal. A key's item replaced is this and then TakeFromBags, in two batches
// (LoadoutStoreRules::OneBatchReplaces)
std::string PutInBags(Player* bot, uint8 set, uint8 key, Batch* batch = nullptr);

// Loadouts WLO6b: the Loadout event of an item that entered the PvP set (set 1): src `pvp stored`, id 0 a purchase,
// 1 a test path (fixture pvpset, the take verb), amount the item entry. Every caller that adds to set 1 writes one
enum class PvpStoredBy : uint8
{
    Purchase = 0,
    Fixture = 1,
};
void NotePvpStored(Player* bot, uint32 entry, PvpStoredBy by);

// The set's keys of an online bot, ascending (sets 0-2: the rows whose item is loaded)
std::vector<uint8> StoredSlots(Player* bot, uint8 set);

// The Item a row of sets 0-2 holds for an online bot, nullptr when there is none (the swap's plan reads it)
Item* StoredItem(Player* bot, uint8 set, uint8 key);

// The item guid a row names (any set; set 3: the worn PvP item), 0 when the bot has no such row
uint32 RowItem(Player* bot, uint8 set, uint8 key);

// The rows a bot has in memory (online or not)
uint32 StoredCount(uint32 guid);

// Any thread (the gear upkeep's gates on map threads): the bot has a row of set 2 or 3, so it wears its PvP set; kept
// from the rows at startup, at each login's drops and at every primitive, online or not
bool WearsPvpSet(uint32 guid);

// One text per item, the worn ones and the stored ones, of every equipment slot or key or of one (slot < 0: all):
// `slot=<n> guid=<item> entry=<n> ench=<perm>,<temp> gems=<1>,<2>,<3>,<bonus>,<prismatic> suffix=<n> dur=<n>
// where=worn|stored[ set=<n>]` (a stored item's set; a worn item's set 3 when it is marked; slot is a stored item's
// key)
std::vector<std::string> ItemLines(Player* bot, int32 slot);
}  // namespace LoadoutStore

#endif
