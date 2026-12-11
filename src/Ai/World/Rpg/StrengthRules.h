/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STRENGTHRULES_H
#define _PLAYERBOT_STRENGTHRULES_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

// How far a bot lags behind its level (strength plan, PLAN 3.2, SG.3, SG.4): per part (gear, training, riding), in
// levels, and each part's level (fine, behind, far behind). Pure and std only, no state: the lag is read on the map
// thread and the choice made on the planner's thread. tests/strength-selftest.cpp checks this code
namespace Strength
{
// The level cap (not MAX_LEVEL: the core's DBCEnums.h defines that name as a macro)
constexpr std::uint32_t CAP_LEVEL = 80;

struct ReferencePoint
{
    std::uint32_t level;
    std::uint32_t itemLevel;
};

// The reference, the item level of a green item made for a level: the median of green armour and weapons by required
// level in the world database (SG1, 2026-12-12). Level + 5 up to 60, then 3 and 4 per level with a jump at each
// expansion's first level; straight lines between these points. Strictly rising, so its inverse is one level
constexpr std::array<ReferencePoint, 6> REFERENCE = {
    {{1, 6}, {60, 65}, {61, 93}, {70, 120}, {71, 146}, {CAP_LEVEL, 182}}};

// The equipment slots as the core numbers them (EQUIPMENT_SLOT_*)
constexpr std::uint8_t EQUIPMENT_SLOTS = 19;
constexpr std::uint8_t SLOT_HEAD = 0;
constexpr std::uint8_t SLOT_NECK = 1;
constexpr std::uint8_t SLOT_SHOULDERS = 2;
constexpr std::uint8_t SLOT_SHIRT = 3;
constexpr std::uint8_t SLOT_CHEST = 4;
constexpr std::uint8_t SLOT_WAIST = 5;
constexpr std::uint8_t SLOT_LEGS = 6;
constexpr std::uint8_t SLOT_FEET = 7;
constexpr std::uint8_t SLOT_WRISTS = 8;
constexpr std::uint8_t SLOT_HANDS = 9;
constexpr std::uint8_t SLOT_FINGER_1 = 10;
constexpr std::uint8_t SLOT_FINGER_2 = 11;
constexpr std::uint8_t SLOT_TRINKET_1 = 12;
constexpr std::uint8_t SLOT_TRINKET_2 = 13;
constexpr std::uint8_t SLOT_BACK = 14;
constexpr std::uint8_t SLOT_MAIN_HAND = 15;
constexpr std::uint8_t SLOT_OFF_HAND = 16;
constexpr std::uint8_t SLOT_RANGED = 17;
constexpr std::uint8_t SLOT_TABARD = 18;

// The classes as the core numbers them (CLASS_*)
constexpr std::uint32_t CLASS_WARRIOR = 1;
constexpr std::uint32_t CLASS_PALADIN = 2;
constexpr std::uint32_t CLASS_HUNTER = 3;
constexpr std::uint32_t CLASS_ROGUE = 4;
constexpr std::uint32_t CLASS_PRIEST = 5;
constexpr std::uint32_t CLASS_DEATH_KNIGHT = 6;
constexpr std::uint32_t CLASS_SHAMAN = 7;
constexpr std::uint32_t CLASS_MAGE = 8;
constexpr std::uint32_t CLASS_WARLOCK = 9;
constexpr std::uint32_t CLASS_DRUID = 11;

constexpr std::uint32_t FIRST_LEVEL = 1;
constexpr std::uint32_t NEVER = std::numeric_limits<std::uint32_t>::max();
// The main weapon counts three times in the gear lag
constexpr std::uint32_t MAIN_WEAPON_WEIGHT = 3;
constexpr std::uint32_t SLOT_WEIGHT = 1;

// The level from which a slot counts: where quest rewards for it are common (the tenth reward, the later of the two
// sides; SG1). The slots a character fills from its first levels count from level 1: w3's bots of level 10 to 14 wear
// them 79 to 100 % of the time, far below their level (strength coordinator, before SG2). Shirt and tabard never
constexpr std::array<std::uint32_t, EQUIPMENT_SLOTS> COUNTS_FROM = {
    55,           // head (cloth wearers: HEAD_CLOTH_FROM)
    50,           // neck
    40,           // shoulders
    NEVER,        // shirt
    FIRST_LEVEL,  // chest
    FIRST_LEVEL,  // waist
    FIRST_LEVEL,  // legs
    FIRST_LEVEL,  // feet
    FIRST_LEVEL,  // wrists
    FIRST_LEVEL,  // hands
    30,           // finger
    30,           // finger
    50,           // trinket
    50,           // trinket
    12,           // back
    FIRST_LEVEL,  // main hand
    10,           // off hand
    15,           // ranged (a relic never counts)
    NEVER,        // tabard
};
constexpr std::uint32_t HEAD_CLOTH_FROM = 60;

// SG.4: gear is behind above the first lag and far behind above the second, from the band's level on; below the first
// band it is never behind. Tuning values: a step that finds them wrong changes them here and says so
struct GearBand
{
    std::uint32_t from;
    float behind;
    float farBehind;
};
constexpr std::array<GearBand, 3> GEAR_BANDS = {{{10, 6.0f, 10.0f}, {20, 5.0f, 8.0f}, {40, 4.0f, 7.0f}}};
// SG.4: training is behind with one ability waiting and far behind by needs and errands' rule (NQ7's TRAIN_PRESSING:
// 4 waiting, or one waiting for 2 levels; one constant once both plans have landed)
constexpr std::uint32_t TRAIN_BEHIND_WAITING = 1;
constexpr std::uint32_t TRAIN_FAR_WAITING = 4;
constexpr std::uint32_t TRAIN_FAR_LEVELS = 2;
// SG.4: riding is behind from the rank's level and far behind 3 levels later
constexpr std::uint32_t RIDE_FAR_LEVELS = 3;

// The reference for a level; below level 1 level 1's, above the cap the cap's
inline std::uint32_t ReferenceItemLevel(std::uint32_t level)
{
    level = std::clamp(level, REFERENCE.front().level, REFERENCE.back().level);
    for (std::size_t point = 1; point < REFERENCE.size(); ++point)
    {
        ReferencePoint const& high = REFERENCE[point];
        if (level > high.level)
            continue;

        ReferencePoint const& low = REFERENCE[point - 1];
        return low.itemLevel + (level - low.level) * (high.itemLevel - low.itemLevel) / (high.level - low.level);
    }

    return REFERENCE.back().itemLevel;
}

// An item's level: the level whose reference is the item's item level, interpolated between two levels (inside the
// jumps too: such a piece was current a level ago), never below level 1 or above the cap
inline float LevelOfItem(std::uint32_t itemLevel)
{
    if (itemLevel <= REFERENCE.front().itemLevel)
        return static_cast<float>(REFERENCE.front().level);

    for (std::size_t point = 1; point < REFERENCE.size(); ++point)
    {
        ReferencePoint const& high = REFERENCE[point];
        if (itemLevel > high.itemLevel)
            continue;

        ReferencePoint const& low = REFERENCE[point - 1];
        return static_cast<float>(low.level) + static_cast<float>(itemLevel - low.itemLevel) *
                                                   static_cast<float>(high.level - low.level) /
                                                   static_cast<float>(high.itemLevel - low.itemLevel);
    }

    return static_cast<float>(REFERENCE.back().level);
}

inline bool WearsCloth(std::uint32_t playerClass)
{
    return playerClass == CLASS_PRIEST || playerClass == CLASS_MAGE || playerClass == CLASS_WARLOCK;
}

inline bool CarriesRelic(std::uint32_t playerClass)
{
    return playerClass == CLASS_PALADIN || playerClass == CLASS_SHAMAN || playerClass == CLASS_DRUID ||
           playerClass == CLASS_DEATH_KNIGHT;
}

// The weapon that counts three times: a hunter's is its ranged weapon
inline std::uint8_t MainWeaponSlot(std::uint32_t playerClass)
{
    return playerClass == CLASS_HUNTER ? SLOT_RANGED : SLOT_MAIN_HAND;
}

// The level from which a slot counts for a class; the main weapon counts from level 1 like the main hand
inline std::uint32_t CountsFrom(std::uint8_t slot, std::uint32_t playerClass)
{
    if (slot >= EQUIPMENT_SLOTS)
        return NEVER;
    if (slot == MainWeaponSlot(playerClass))
        return FIRST_LEVEL;
    if (slot == SLOT_RANGED && CarriesRelic(playerClass))
        return NEVER;
    if (slot == SLOT_HEAD && WearsCloth(playerClass))
        return HEAD_CLOTH_FROM;

    return COUNTS_FROM[slot];
}

struct Slot
{
    bool worn{false};
    std::uint32_t itemLevel{0};
};

struct Gear
{
    std::uint32_t level{0};
    std::uint32_t playerClass{0};      // the core's CLASS_*
    bool mainHandFillsOffHand{false};  // a two-hander without titan grip: the off hand takes the main hand's lag
    std::array<Slot, EQUIPMENT_SLOTS> slots{};
};

struct SlotLag
{
    bool counts{false};
    float lag{0.0f};          // levels; 0 for a slot that does not count
    std::uint32_t weight{0};  // in the mean: the main weapon three times, a slot that does not count 0
};

struct GearLagResult
{
    float lag{0.0f};  // the weighted mean over the slots that count; 0 when none counts
    std::uint32_t slotsCounted{0};
    std::uint32_t weightSum{0};
    std::array<SlotLag, EQUIPMENT_SLOTS> slots{};
};

// A slot's lag: the bot's level less the piece's level, not below 0. A slot lags only from the level at which it starts
// to count: an empty slot lags from there, and an older piece no more than nothing. A piece better than the reference
// lags 0, so one good piece does not hide a bad one
inline float SlotLagOf(Slot const& slot, std::uint32_t level, std::uint32_t countsFrom)
{
    float const start = static_cast<float>(countsFrom);
    float const own = slot.worn ? std::max(start, LevelOfItem(slot.itemLevel)) : start;
    return std::max(0.0f, static_cast<float>(level) - own);
}

// Gear lag: the mean slot lag over the slots that count, the main weapon three times. A slot that does not count yet
// is left out even when something is worn there
inline GearLagResult GearLag(Gear const& gear)
{
    GearLagResult result;
    std::uint8_t const mainWeapon = MainWeaponSlot(gear.playerClass);
    double sum = 0.0;
    for (std::uint8_t slot = 0; slot < EQUIPMENT_SLOTS; ++slot)
    {
        std::uint32_t const countsFrom = CountsFrom(slot, gear.playerClass);
        if (gear.level < countsFrom)
            continue;

        SlotLag& entry = result.slots[slot];
        entry.counts = true;
        entry.weight = slot == mainWeapon ? MAIN_WEAPON_WEIGHT : SLOT_WEIGHT;
        // The main hand counts from level 1, so it is filled in before the off hand
        if (slot == SLOT_OFF_HAND && gear.mainHandFillsOffHand)
            entry.lag = result.slots[SLOT_MAIN_HAND].lag;
        else
            entry.lag = SlotLagOf(gear.slots[slot], gear.level, countsFrom);

        ++result.slotsCounted;
        result.weightSum += entry.weight;
        sum += static_cast<double>(entry.lag) * static_cast<double>(entry.weight);
    }

    if (result.weightSum)
        result.lag = static_cast<float>(sum / static_cast<double>(result.weightSum));

    return result;
}

enum class Part : std::uint8_t
{
    Gear,
    Training,
    Riding
};

// A part's level
enum class PartLevel : std::uint8_t
{
    Fine,
    Behind,
    FarBehind
};

struct Parts
{
    std::uint32_t level{0};
    float gearLag{0.0f};             // GearLag's mean
    std::uint32_t trainWaiting{0};   // abilities waiting at the class trainer
    std::uint32_t trainLag{0};       // levels since the oldest of them became available (the needs list's levelsBehind)
    std::uint32_t rideRankLevel{0};  // the level of the bot's next riding rank; 0 once rank and mount are bought
};

// Riding lag: the bot's level less its next rank's level, 0 before that level and once rank and mount are bought
inline std::uint32_t RidingLag(Parts const& parts)
{
    if (!parts.rideRankLevel || parts.level < parts.rideRankLevel)
        return 0;

    return parts.level - parts.rideRankLevel;
}

// A part's level. Training and riding need more than the lag: one ability that opened at this level lags 0 and is
// behind, and a riding lag of 0 means both "just opened" and "nothing open"
inline PartLevel LevelOf(Part part, Parts const& parts)
{
    switch (part)
    {
        case Part::Gear:
        {
            GearBand const* band = nullptr;
            for (GearBand const& candidate : GEAR_BANDS)
                if (parts.level >= candidate.from)
                    band = &candidate;

            if (!band || parts.gearLag <= band->behind)
                return PartLevel::Fine;

            return parts.gearLag > band->farBehind ? PartLevel::FarBehind : PartLevel::Behind;
        }
        case Part::Training:
            if (parts.trainWaiting < TRAIN_BEHIND_WAITING)
                return PartLevel::Fine;

            return parts.trainWaiting >= TRAIN_FAR_WAITING || parts.trainLag >= TRAIN_FAR_LEVELS ? PartLevel::FarBehind
                                                                                                 : PartLevel::Behind;
        case Part::Riding:
            if (!parts.rideRankLevel || parts.level < parts.rideRankLevel)
                return PartLevel::Fine;

            return RidingLag(parts) >= RIDE_FAR_LEVELS ? PartLevel::FarBehind : PartLevel::Behind;
    }

    return PartLevel::Fine;
}
}  // namespace Strength

#endif
