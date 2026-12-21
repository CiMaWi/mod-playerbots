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
constexpr uint8_t SLOT_TABARD = 18;
constexpr uint8_t SLOT_END = 19;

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
}  // namespace GearLevelRules

#endif
