/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTSTORERULES_H
#define _PLAYERBOT_LOADOUTSTORERULES_H

#include <array>
#include <cstdint>

// The loadout store's rules (loadouts WLO4, WLO5b; R4, game-free): its sets, which store rows a login keeps, when
// Store, Restore and Mark refuse, and the order of their writes in two databases. LoadoutStore.cpp and
// tests/loadout-store-selftest.cpp run the same code.
namespace LoadoutStoreRules
{
constexpr uint8_t SLOTS = 19;  // the equipment slots 0-18 (bags 19-22 are not stored)

// The sets of a bot's rows (a row is (set, key)). Sets 0-2 hold a stored item; a set-3 row marks a worn item
constexpr uint8_t TEST_SET = 0;      // WLO4's test verbs (key = the slot it was worn on)
constexpr uint8_t PVP_SET = 1;       // the PvP items while the PvE set is worn (key = the item's slot in the PvP set)
constexpr uint8_t PVE_SET = 2;       // the PvE items taken off while the PvP set is worn (key = the slot they left)
constexpr uint8_t PVP_WORN_SET = 3;  // a PvP item that is worn (key = its slot; the item is in character_inventory)
constexpr uint8_t SETS = 4;

// The set's rows hold an item the store keeps out of the inventory (sets 0-2)
inline bool HoldsItems(uint8_t set) { return set < PVP_WORN_SET; }

// A row of this set means the bot wears its PvP set: from a swap's first take-off (a set-2 row) until the way back's
// last restore, and while a set-3 marker remains. Rows of sets 0 and 1 never count (a test verb's store, the PvP
// items kept while the PvE set is worn)
inline bool MarksPvpWorn(uint8_t set) { return set == PVE_SET || set == PVP_WORN_SET; }

// The bot's rows, one set per row: any row that marks the PvP set worn
template <typename Sets>
bool WearsPvpSet(Sets const& sets)
{
    for (uint8_t const set : sets)
        if (MarksPvpWorn(set))
            return true;

    return false;
}

// A store row at the bot's login: kept only when its item row exists, belongs to the bot and is in no inventory
enum class Load : uint8_t
{
    Keep,
    NoItemRow,    // item_instance has no row of that guid (deleted while stored)
    OtherOwner,   // the item belongs to someone else now
    InInventory,  // a character_inventory row names it, or the bot's loaded inventory holds it: a stop between the
                  // two databases' writes, or a login whose inventory load ran before a store's take-off committed
    NoTemplate,   // its entry has no item template, or the core refused to load it
    NotWorn,      // a set-3 marker whose item the bot does not wear on the marked slot
};

struct LoadInput
{
    uint8_t set = TEST_SET;
    bool itemRow = false;
    uint32_t owner = 0;
    uint32_t bot = 0;
    bool inInventory = false;
    bool held = false;       // the bot's inventory in memory holds it (the core loaded its inventory row at this login)
    bool loaded = true;      // the template exists and Item::LoadFromDB took the row
    bool wornAtKey = false;  // the bot's loaded inventory holds it on the row's key slot (set 3)
};

// Sets 0-2: the item must be out of every inventory (a stored item); set 3: the item must be worn on the marked slot
inline Load LoadOf(LoadInput const& in)
{
    if (!in.itemRow)
        return Load::NoItemRow;
    if (in.owner != in.bot)
        return Load::OtherOwner;
    if (!HoldsItems(in.set))
        return in.wornAtKey ? Load::Keep : Load::NotWorn;
    if (in.inInventory || in.held)
        return Load::InInventory;
    return in.loaded ? Load::Keep : Load::NoTemplate;
}

inline char const* LoadName(Load load)
{
    switch (load)
    {
        case Load::Keep:
            return "keep";
        case Load::NoItemRow:
            return "no item row";
        case Load::OtherOwner:
            return "other owner";
        case Load::InInventory:
            return "in inventory";
        case Load::NoTemplate:
            return "not loadable";
        case Load::NotWorn:
            return "not worn";
    }
    return "?";
}

// Store(bot, slot, set, key): the worn item of the slot into the set under key (a set 0-2). Mark(bot, slot): a set-3
// row for the worn item of the slot (key = slot; nothing is taken off). Add (fixture pvpset): a new item into a set
// 0-2, its refusals Store's with the item in hand
enum class StoreStep : uint8_t
{
    Store,
    NotRandom,
    NotInWorld,
    BadSet,   // a store into set 3, a mark into another set, or no such set
    BadSlot,  // a slot or key past 18, or a mark whose key is not its slot
    SlotEmpty,
    AlreadyStored,  // the set already has a row of that key
    CannotUnequip,  // the core refuses to take it off now (armour in combat)
};

struct StoreInput
{
    bool random = true;
    bool inWorld = true;
    bool mark = false;  // Mark: the row only names the worn item
    uint8_t set = TEST_SET;
    uint8_t slot = 0;
    uint8_t key = 0;
    bool worn = true;
    bool stored = false;  // the set has a row of the key
    bool canUnequip = true;
};

inline StoreStep StoreStepOf(StoreInput const& in)
{
    if (!in.random)
        return StoreStep::NotRandom;
    if (!in.inWorld)
        return StoreStep::NotInWorld;
    if (in.set >= SETS || HoldsItems(in.set) == in.mark)
        return StoreStep::BadSet;
    if (in.slot >= SLOTS || in.key >= SLOTS || (in.mark && in.key != in.slot))
        return StoreStep::BadSlot;
    if (!in.worn)
        return StoreStep::SlotEmpty;
    if (in.stored)
        return StoreStep::AlreadyStored;
    return in.mark || in.canUnequip ? StoreStep::Store : StoreStep::CannotUnequip;
}

// Restore(bot, set, key, dest): the item stored under the set's key onto the empty slot dest (a crossed ring or
// trinket pair puts key a's item on slot b); never moves a worn item
enum class RestoreStep : uint8_t
{
    Restore,
    NotRandom,
    NotInWorld,
    BadSet,  // set 3 holds no item, or no such set
    BadSlot,
    NoRow,
    SlotOccupied,
    CannotEquip,  // CanEquipItem says no (armour in combat, a level or skill the bot lost)
};

struct RestoreInput
{
    bool random = true;
    bool inWorld = true;
    uint8_t set = TEST_SET;
    uint8_t key = 0;
    uint8_t slot = 0;  // the destination
    bool stored = true;
    bool worn = false;
    bool canEquip = true;
};

inline RestoreStep RestoreStepOf(RestoreInput const& in)
{
    if (!in.random)
        return RestoreStep::NotRandom;
    if (!in.inWorld)
        return RestoreStep::NotInWorld;
    if (in.set >= SETS || !HoldsItems(in.set))
        return RestoreStep::BadSet;
    if (in.slot >= SLOTS || in.key >= SLOTS)
        return RestoreStep::BadSlot;
    if (!in.stored)
        return RestoreStep::NoRow;
    if (in.worn)
        return RestoreStep::SlotOccupied;
    return in.canEquip ? RestoreStep::Restore : RestoreStep::CannotEquip;
}

inline char const* StoreStepName(StoreStep step)
{
    switch (step)
    {
        case StoreStep::Store:
            return "store";
        case StoreStep::NotRandom:
            return "not a random bot";
        case StoreStep::NotInWorld:
            return "not in world";
        case StoreStep::BadSet:
            return "bad set";
        case StoreStep::BadSlot:
            return "bad slot";
        case StoreStep::SlotEmpty:
            return "slot empty";
        case StoreStep::AlreadyStored:
            return "already stored";
        case StoreStep::CannotUnequip:
            return "cannot unequip";
    }
    return "?";
}

inline char const* RestoreStepName(RestoreStep step)
{
    switch (step)
    {
        case RestoreStep::Restore:
            return "restore";
        case RestoreStep::NotRandom:
            return "not a random bot";
        case RestoreStep::NotInWorld:
            return "not in world";
        case RestoreStep::BadSet:
            return "bad set";
        case RestoreStep::BadSlot:
            return "bad slot";
        case RestoreStep::NoRow:
            return "not stored";
        case RestoreStep::SlotOccupied:
            return "slot occupied";
        case RestoreStep::CannotEquip:
            return "cannot equip";
    }
    return "?";
}

// TakeFromBags(bot, item, set, key) (loadouts WLO6b, a bought PvP item): an item in the bot's bags into set 0 or 1
// under key, the equipment slot it would take. PutInBags(bot, set, key): the item stored under the set's key into the
// bags (the item a purchase replaces). Set 2 is the swap's; set 1 only while the bot wears its PvE set
enum class BagMoveStep : uint8_t
{
    Move,
    NotRandom,
    NotInWorld,
    BadSet,         // set 2 (the swap's) or 3, or no such set
    BadSlot,        // a key past 18, or one the item does not go on
    PvpWorn,        // set 1 while the bot wears its PvP set (WearsPvpSet)
    NotInBags,      // take: the bot's backpack and bags hold no such item (worn, banked, gone)
    NoRow,          // put: the set has no item under the key
    AlreadyStored,  // take: the set has a row of the key (a replace puts that item in the bags first)
    BagsFull,       // put: no free bag slot
};
struct BagMoveInput
{
    bool random = true;
    bool inWorld = true;
    bool take = true;  // TakeFromBags, else PutInBags
    uint8_t set = PVP_SET;
    uint8_t key = 0;
    bool fits = true;  // take: the item goes on the key's slot
    bool wearsPvp = false;
    bool inBags = true;   // take
    bool stored = false;  // the set has a row of the key
    bool bagRoom = true;  // put
};
inline BagMoveStep BagMoveStepOf(BagMoveInput const& in)
{
    if (!in.random)
        return BagMoveStep::NotRandom;
    if (!in.inWorld)
        return BagMoveStep::NotInWorld;
    if (in.set != TEST_SET && in.set != PVP_SET)
        return BagMoveStep::BadSet;
    if (in.key >= SLOTS)
        return BagMoveStep::BadSlot;
    if (in.set == PVP_SET && in.wearsPvp)
        return BagMoveStep::PvpWorn;
    if (!in.take)
    {
        if (!in.stored)
            return BagMoveStep::NoRow;
        return in.bagRoom ? BagMoveStep::Move : BagMoveStep::BagsFull;
    }
    if (!in.inBags)
        return BagMoveStep::NotInBags;
    if (!in.fits)
        return BagMoveStep::BadSlot;
    return in.stored ? BagMoveStep::AlreadyStored : BagMoveStep::Move;
}
inline char const* BagMoveStepName(BagMoveStep step)
{
    switch (step)
    {
        case BagMoveStep::Move:
            return "move";
        case BagMoveStep::NotRandom:
            return "not a random bot";
        case BagMoveStep::NotInWorld:
            return "not in world";
        case BagMoveStep::BadSet:
            return "bad set";
        case BagMoveStep::BadSlot:
            return "bad slot";
        case BagMoveStep::PvpWorn:
            return "pvp set worn";
        case BagMoveStep::NotInBags:
            return "not in bags";
        case BagMoveStep::NoRow:
            return "not stored";
        case BagMoveStep::AlreadyStored:
            return "already stored";
        case BagMoveStep::BagsFull:
            return "bags full";
    }
    return "?";
}
// The writes of each primitive, in order. No transaction spans both databases, so a stop between two writes leaves a
// store row whose item is still (Store) or again (Restore) in character_inventory, which the load drops
// (Load::InInventory); never an item that no table names
enum class Write : uint8_t
{
    StoreRow,        // REPLACE the playerbots_loadout_store row (playerbots DB)
    TakeOff,         // characters: the inventory row deleted, the item row saved
    PutOn,           // characters: the inventory row and the item row written (the item ITEM_NEW)
    DeleteStoreRow,  // DELETE the playerbots_loadout_store row
};

inline std::array<Write, 2> StoreWrites() { return {Write::StoreRow, Write::TakeOff}; }

inline std::array<Write, 2> RestoreWrites() { return {Write::PutOn, Write::DeleteStoreRow}; }
// WLO6b: a take from the bags writes as a store (the row, then the inventory row deleted), a put into the bags as a
// restore (the inventory row written, then the row deleted)
inline std::array<Write, 2> TakeWrites() { return StoreWrites(); }
inline std::array<Write, 2> PutWrites() { return RestoreWrites(); }

// A batch (one swap's moves, WLO5b open item 2): every store row first (a mark's too), then one characters
// transaction with every take-off before every put-on (an item leaves a slot before another takes it), then every row
// delete (an unmark's too). Each primitive's own order holds inside it, so a stop between two writes leaves only what
// a single primitive's stop leaves
inline std::array<Write, 4> BatchWrites()
{
    return {Write::StoreRow, Write::TakeOff, Write::PutOn, Write::DeleteStoreRow};
}
// WLO6b: a row deleted in a batch follows every row written in it, so a key's item replaced (the old one put in the
// bags, the new one taken) is two batches: in one, the old row's delete would remove the new row. The playerbots
// pool's one worker keeps the two batches' row writes in order
inline bool OneBatchReplaces()
{
    std::array<Write, 4> const order = BatchWrites();
    int deleteAt = -1;
    int rowAt = -1;
    for (int i = 0; i < int(order.size()); ++i)
    {
        if (order[i] == Write::DeleteStoreRow)
            deleteAt = i;
        if (order[i] == Write::StoreRow)
            rowAt = i;
    }
    return deleteAt < rowAt;
}
}  // namespace LoadoutStoreRules

#endif
