/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GEARLEVELRULES_H
#define _PLAYERBOT_GEARLEVELRULES_H

#include <array>
#include <cstdint>

// AU23: the item level awareness reads from what the bot wears. Blizzard's average (PlayerbotAI::GetEquipGearScore,
// which other readers keep as the bot's listed score) with one change: a broken item adds 0, as the engine removes its
// stats (Player::_ApplyItemMods), and stays in the divisor, as a missing item does. Pure, header-only, no engine
// include, so tests/gear-level-selftest.cpp checks the same arithmetic the server runs
namespace GearLevelRules
{
// The engine's equipment slots (EquipmentSlots), copied so the rule has no core include
constexpr uint8_t SLOT_BODY = 3;
constexpr uint8_t SLOT_MAINHAND = 15;
constexpr uint8_t SLOT_OFFHAND = 16;
constexpr uint8_t SLOT_RANGED = 17;
constexpr uint8_t SLOT_TABARD = 18;
constexpr uint8_t SLOT_END = 19;
// Two of the engine's class ids (Classes)
constexpr uint8_t HUNTER = 3;
constexpr uint8_t DRUID = 11;

struct Slot
{
    bool present = false;
    uint32_t itemLevel = 0;
    bool broken = false;   // Item::IsBroken: max durability above 0 and durability 0
    bool twoHand = false;  // INVTYPE_2HWEAPON (read for the main hand only)
};

struct Worn
{
    std::array<Slot, SLOT_END> slots{};
    bool titanGrip = false;
};

inline uint32_t AverageItemLevel(Worn const& worn)
{
    Slot const& main = worn.slots[SLOT_MAINHAND];
    bool ignoreOffhand = false;  // the divisor is 16
    if (main.present)
        ignoreOffhand = main.twoHand && !worn.titanGrip;
    else if (!worn.slots[SLOT_OFFHAND].present)
        ignoreOffhand = true;

    uint32_t sum = 0;
    for (uint8_t i = 0; i < SLOT_END; ++i)
    {
        if (i == SLOT_BODY || i == SLOT_TABARD || (ignoreOffhand && i == SLOT_OFFHAND))
            continue;
        Slot const& slot = worn.slots[i];
        if (slot.present && !slot.broken)
            sum += slot.itemLevel;
    }
    return sum / (ignoreOffhand ? 16u : 17u);
}

// AU23b (AU.25): what broken gear takes from the learned worth. Tuning values, from a measurement over the worn items
// of 1,051 bots at levels 18-22 and 58-62 (worth squared is damage times health): with every durable item broken a role
// that fights with its weapon keeps 0.38-0.60 of its worth, a caster 0.87-0.93 before its lost mana
constexpr double GEAR_SHARE_LOSS = 0.2;      // lost with the whole item level broken
constexpr double BROKEN_WEAPON_KEEPS = 0.6;  // kept besides, with the weapon the role fights with broken
constexpr double GEAR_FACTOR_FLOOR = (1.0 - GEAR_SHARE_LOSS) * BROKEN_WEAPON_KEEPS;  // everything broken

// The slot of the weapon the bot's damage comes from, SLOT_END for none. `close`: a tank's or melee role. A druid's
// forms ignore the weapon's damage
constexpr uint8_t WeaponSlotOf(bool close, uint8_t playerClass)
{
    if (playerClass == HUNTER)
        return SLOT_RANGED;
    return close && playerClass != DRUID ? SLOT_MAINHAND : SLOT_END;
}

inline bool AnyBroken(Worn const& worn)
{
    for (Slot const& slot : worn.slots)
        if (slot.present && slot.broken)
            return true;
    return false;
}

// The share of its learned worth the bot fights with: exactly 1 with nothing broken, never below GEAR_FACTOR_FLOOR
inline double GearFactor(Worn const& worn, uint8_t weaponSlot)
{
    uint32_t total = 0;
    uint32_t broken = 0;
    for (uint8_t i = 0; i < SLOT_END; ++i)
    {
        Slot const& slot = worn.slots[i];
        if (i == SLOT_BODY || i == SLOT_TABARD || !slot.present)
            continue;
        total += slot.itemLevel;
        if (slot.broken)
            broken += slot.itemLevel;
    }
    double factor = 1.0;
    if (broken)
        factor -= GEAR_SHARE_LOSS * broken / total;
    if (weaponSlot < SLOT_END && worn.slots[weaponSlot].present && worn.slots[weaponSlot].broken)
        factor *= BROKEN_WEAPON_KEEPS;
    return factor;
}

// AX15 (AX.7): what resurrection sickness leaves of the bot's worth, in every judgement
constexpr double SICK_WORTH = 0.25;

// The bot's condition factor on its learned worth: its gear's factor, times SICK_WORTH while it is sick. The product
// may lie below GEAR_FACTOR_FLOOR, which bounds the gear's part alone
inline double ConditionFactor(Worn const& worn, uint8_t weaponSlot, bool sick)
{
    return GearFactor(worn, weaponSlot) * (sick ? SICK_WORTH : 1.0);
}
}  // namespace GearLevelRules

#endif
