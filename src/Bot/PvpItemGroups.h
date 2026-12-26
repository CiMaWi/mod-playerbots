/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPITEMGROUPS_H
#define _PLAYERBOT_PVPITEMGROUPS_H

#include <algorithm>
#include <cctype>
#include <sstream>
#include <string>
#include <vector>

#include "Define.h"
#include "ItemTemplate.h"
#include "SharedDefines.h"

// What the PvP catalogue and the test servers' shop both read from an item: its slot group and armour type; and the
// words of their settings and commands
namespace PvpItemGroups
{
// The equipment slot groups of the inventory types
enum Group : uint8
{
    GROUP_NONE = 0,
    GROUP_HEAD,
    GROUP_NECK,
    GROUP_SHOULDERS,
    GROUP_CHEST,
    GROUP_WAIST,
    GROUP_LEGS,
    GROUP_FEET,
    GROUP_WRISTS,
    GROUP_HANDS,
    GROUP_FINGER,
    GROUP_TRINKET,
    GROUP_BACK,
    GROUP_ONE_HAND,
    GROUP_MAIN_HAND,
    GROUP_TWO_HAND,
    GROUP_OFF_HAND_WEAPON,
    GROUP_OFF_HAND_OTHER,  // shields and held in off hand
    GROUP_RANGED           // bows, guns, crossbows, wands, thrown, relics
};

inline uint8 GroupOf(uint32 inventoryType)
{
    switch (inventoryType)
    {
        case INVTYPE_HEAD:
            return GROUP_HEAD;
        case INVTYPE_NECK:
            return GROUP_NECK;
        case INVTYPE_SHOULDERS:
            return GROUP_SHOULDERS;
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:
            return GROUP_CHEST;
        case INVTYPE_WAIST:
            return GROUP_WAIST;
        case INVTYPE_LEGS:
            return GROUP_LEGS;
        case INVTYPE_FEET:
            return GROUP_FEET;
        case INVTYPE_WRISTS:
            return GROUP_WRISTS;
        case INVTYPE_HANDS:
            return GROUP_HANDS;
        case INVTYPE_FINGER:
            return GROUP_FINGER;
        case INVTYPE_TRINKET:
            return GROUP_TRINKET;
        case INVTYPE_CLOAK:
            return GROUP_BACK;
        case INVTYPE_WEAPON:
            return GROUP_ONE_HAND;
        case INVTYPE_WEAPONMAINHAND:
            return GROUP_MAIN_HAND;
        case INVTYPE_2HWEAPON:
            return GROUP_TWO_HAND;
        case INVTYPE_WEAPONOFFHAND:
            return GROUP_OFF_HAND_WEAPON;
        case INVTYPE_SHIELD:
        case INVTYPE_HOLDABLE:
            return GROUP_OFF_HAND_OTHER;
        case INVTYPE_RANGED:
        case INVTYPE_THROWN:
        case INVTYPE_RANGEDRIGHT:
        case INVTYPE_RELIC:
            return GROUP_RANGED;
        default:
            return GROUP_NONE;
    }
}

constexpr uint32 Mask(uint8 group) { return 1u << group; }

inline bool IsBodyArmour(uint32 inventoryType)
{
    switch (inventoryType)
    {
        case INVTYPE_HEAD:
        case INVTYPE_SHOULDERS:
        case INVTYPE_CHEST:
        case INVTYPE_ROBE:
        case INVTYPE_WAIST:
        case INVTYPE_LEGS:
        case INVTYPE_FEET:
        case INVTYPE_WRISTS:
        case INVTYPE_HANDS:
            return true;
        default:
            return false;
    }
}

// The armour type a class wears at the maximum level
inline uint32 BestArmourSubclass(uint8 cls)
{
    switch (cls)
    {
        case CLASS_WARRIOR:
        case CLASS_PALADIN:
        case CLASS_DEATH_KNIGHT:
            return ITEM_SUBCLASS_ARMOR_PLATE;
        case CLASS_HUNTER:
        case CLASS_SHAMAN:
            return ITEM_SUBCLASS_ARMOR_MAIL;
        case CLASS_ROGUE:
        case CLASS_DRUID:
            return ITEM_SUBCLASS_ARMOR_LEATHER;
        default:
            return ITEM_SUBCLASS_ARMOR_CLOTH;
    }
}

// The armour type a class wears at a level: plate and mail are learned at 40
inline uint32 ArmourSubclassAt(uint8 cls, uint32 level)
{
    uint32 const best = BestArmourSubclass(cls);
    return level < 40 && best >= ITEM_SUBCLASS_ARMOR_MAIL ? best - 1 : best;
}

// A body armour piece of the cloth, leather, mail or plate kind (cloaks and misc armour are for every class)
inline bool IsTypedArmour(ItemTemplate const* proto)
{
    return proto->Class == ITEM_CLASS_ARMOR && IsBodyArmour(proto->InventoryType) &&
           proto->SubClass >= ITEM_SUBCLASS_ARMOR_CLOTH && proto->SubClass <= ITEM_SUBCLASS_ARMOR_PLATE;
}

inline std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

inline std::string Trim(std::string const& text)
{
    size_t const first = text.find_first_not_of(" \t");
    if (first == std::string::npos)
        return "";

    size_t const last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

inline std::vector<std::string> Split(std::string const& text, char separator)
{
    std::vector<std::string> parts;
    std::string part;
    std::istringstream in(text);
    while (std::getline(in, part, separator))
    {
        part = Trim(part);
        if (!part.empty())
            parts.push_back(part);
    }

    return parts;
}
}  // namespace PvpItemGroups

#endif
