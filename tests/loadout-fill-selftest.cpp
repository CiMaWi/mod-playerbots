/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the lowest level at which the factory fills each slot (src/Bot/Factory/LoadoutRules.h,
// FilledFromLevel, loadouts WLO13): the values transcribed from the core's EquipmentSlots, the shoulders soft
// below 20 and hard from 20, the body and the tabard never filled, and levels 1-4 unchanged.
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>

#include "LoadoutRules.h"

using namespace LoadoutRules;

namespace
{
int passed = 0;
int failed = 0;

void Check(bool condition, std::string const& name)
{
    if (condition)
    {
        ++passed;
        return;
    }
    ++failed;
    std::cout << "FAIL: " << name << "\n";
}

// The core's EquipmentSlots numbers (Player.h)
constexpr uint8_t HEAD = 0;
constexpr uint8_t NECK = 1;
constexpr uint8_t SHOULDERS = 2;
constexpr uint8_t BODY = 3;
constexpr uint8_t CHEST = 4;
constexpr uint8_t WAIST = 5;
constexpr uint8_t LEGS = 6;
constexpr uint8_t FEET = 7;
constexpr uint8_t WRISTS = 8;
constexpr uint8_t HANDS = 9;
constexpr uint8_t FINGER1 = 10;
constexpr uint8_t FINGER2 = 11;
constexpr uint8_t TRINKET1 = 12;
constexpr uint8_t TRINKET2 = 13;
constexpr uint8_t BACK = 14;
constexpr uint8_t MAINHAND = 15;
constexpr uint8_t OFFHAND = 16;
constexpr uint8_t RANGED = 17;
constexpr uint8_t TABARD = 18;
constexpr uint8_t SLOT_COUNT = 19;

// The lowest level each slot is filled from (the values the factory used before WLO13, shoulders from 20)
constexpr uint32_t ExpectedFrom[SLOT_COUNT] = {
    30, 30, 20, 0, 1, 5, 1, 1, 5, 5, 20, 20, 50, 50, 5, 1, 1, 1, 0,
};

bool Filled(uint8_t slot, uint32_t level) { return level >= FilledFromLevel(slot); }

void TableRule()
{
    for (uint8_t slot = 0; slot < SLOT_COUNT; ++slot)
        Check(FilledFromLevel(slot) == ExpectedFrom[slot], "table: slot " + std::to_string(slot) + " is its value");
    Check(FilledFromLevel(BODY) == 0 && FilledFromLevel(TABARD) == 0, "table: body and tabard are never filled");
}

void LevelRule()
{
    // the slots at the levels the factory's rules change at (the boundaries and the levels either side)
    constexpr uint32_t Levels[] = {1, 4, 5, 19, 20, 29, 30, 49, 50, 80};
    for (uint32_t level : Levels)
    {
        for (uint8_t slot = 0; slot < SLOT_COUNT; ++slot)
        {
            if (slot == BODY || slot == TABARD)
                continue;
            Check(Filled(slot, level) == (level >= ExpectedFrom[slot]),
                  "level " + std::to_string(level) + ": slot " + std::to_string(slot) + " as its value");
        }
    }
    Check(Filled(HEAD, 30) && Filled(NECK, 30) && !Filled(HEAD, 29) && !Filled(NECK, 29), "neck and head: from 30");
    Check(Filled(FINGER1, 20) && Filled(FINGER2, 20) && !Filled(FINGER1, 19), "rings: from 20");
    Check(Filled(TRINKET1, 50) && Filled(TRINKET2, 50) && !Filled(TRINKET1, 49), "trinkets: from 50");
    Check(Filled(SHOULDERS, 80) && Filled(SHOULDERS, 20) && !Filled(SHOULDERS, 19),
          "shoulders: soft at 19, hard at 20");
    for (uint8_t slot : {WAIST, WRISTS, HANDS, BACK})
        Check(Filled(slot, 5) && !Filled(slot, 4), "waist, wrists, hands, back: from 5");
}

void LowLevelRule()
{
    // levels 1-4 are unchanged: the slots the starting gear and the level-1 factory fill
    for (uint8_t slot : {CHEST, LEGS, FEET, MAINHAND, OFFHAND, RANGED})
        Check(Filled(slot, 1), "level 1: slot " + std::to_string(slot) + " is filled");
}
}  // namespace

int main()
{
    TableRule();
    LevelRule();
    LowLevelRule();
    std::cout << "loadout-fill: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
