/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTSTORERULES_H
#define _PLAYERBOT_LOADOUTSTORERULES_H

#include <array>
#include <cstdint>

// The loadout store's rules (loadouts WLO4, R4, game-free): which store rows a login keeps, when Store and Restore
// refuse, and the order of their writes in two databases. LoadoutStore.cpp and tests/loadout-store-selftest.cpp run
// the same code.
namespace LoadoutStoreRules
{
constexpr uint8_t SLOTS = 19;  // the equipment slots 0-18 (bags 19-22 are not stored)

// A store row at the bot's login: kept only when its item row exists, belongs to the bot and is in no inventory
enum class Load : uint8_t
{
    Keep,
    NoItemRow,    // item_instance has no row of that guid (deleted while stored)
    OtherOwner,   // the item belongs to someone else now
    InInventory,  // a character_inventory row names it, or the bot's loaded inventory holds it: a stop between the
                  // two databases' writes, or a login whose inventory load ran before a store's take-off committed
    NoTemplate,   // its entry has no item template, or the core refused to load it
};

struct LoadInput
{
    bool itemRow = false;
    uint32_t owner = 0;
    uint32_t bot = 0;
    bool inInventory = false;
    bool held = false;   // the bot's inventory in memory holds it (the core loaded its inventory row at this login)
    bool loaded = true;  // the template exists and Item::LoadFromDB took the row
};

inline Load LoadOf(LoadInput const& in)
{
    if (!in.itemRow)
        return Load::NoItemRow;
    if (in.owner != in.bot)
        return Load::OtherOwner;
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
    }
    return "?";
}

// Store(bot, slot): the worn item into the store
enum class StoreStep : uint8_t
{
    Store,
    NotRandom,
    NotInWorld,
    BadSlot,
    SlotEmpty,
    AlreadyStored,  // the set already holds an item of that slot
    CannotUnequip,  // the core refuses to take it off now (armour in combat)
};

struct StoreInput
{
    bool random = true;
    bool inWorld = true;
    uint8_t slot = 0;
    bool worn = true;
    bool stored = false;
    bool canUnequip = true;
};

inline StoreStep StoreStepOf(StoreInput const& in)
{
    if (!in.random)
        return StoreStep::NotRandom;
    if (!in.inWorld)
        return StoreStep::NotInWorld;
    if (in.slot >= SLOTS)
        return StoreStep::BadSlot;
    if (!in.worn)
        return StoreStep::SlotEmpty;
    if (in.stored)
        return StoreStep::AlreadyStored;
    return in.canUnequip ? StoreStep::Store : StoreStep::CannotUnequip;
}

// Restore(bot, set, slot): the stored item onto its slot; never moves a worn item
enum class RestoreStep : uint8_t
{
    Restore,
    NotRandom,
    NotInWorld,
    BadSlot,
    NoRow,
    SlotOccupied,
    CannotEquip,  // CanEquipItem says no (armour in combat, a level or skill the bot lost)
};

struct RestoreInput
{
    bool random = true;
    bool inWorld = true;
    uint8_t slot = 0;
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
    if (in.slot >= SLOTS)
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
}  // namespace LoadoutStoreRules

#endif
