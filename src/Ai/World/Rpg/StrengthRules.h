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
#include <optional>
#include <string_view>

#include "StrengthTypes.h"

// How far a bot lags behind its level (strength plan, PLAN 3.2, SG.3, SG.4): per part (gear, training, riding), in
// levels, and each part's level (fine, behind, far behind); and the choice at a checkpoint (PLAN 3.3, SG.5, SG.6,
// SG.9). Pure and std only, no state: the lag is read on the map thread and the choice made on the planner's thread.
// tests/strength-selftest.cpp checks this code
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

// The armour subclasses and off-hand inventory types as the engine numbers them
constexpr std::uint32_t ARMOR_CLOTH = 1;
constexpr std::uint32_t ARMOR_LEATHER = 2;
constexpr std::uint32_t ARMOR_MAIL = 3;
constexpr std::uint32_t ARMOR_PLATE = 4;
constexpr std::uint32_t ARMOR_SHIELD = 6;
constexpr std::uint32_t INVENTORY_SHIELD = 14;
constexpr std::uint32_t INVENTORY_OFF_HAND_WEAPON = 22;
constexpr std::uint32_t INVENTORY_HOLDABLE = 23;

// The one armour subclass the class wears at the level
inline std::uint32_t ArmorSubclassOf(std::uint32_t playerClass, std::uint32_t level)
{
    if (playerClass == CLASS_DEATH_KNIGHT)
        return ARMOR_PLATE;  // plate from their start at 55
    if (playerClass == CLASS_WARRIOR || playerClass == CLASS_PALADIN)
        return level >= 40 ? ARMOR_PLATE : ARMOR_MAIL;
    if (playerClass == CLASS_HUNTER || playerClass == CLASS_SHAMAN)
        return level >= 40 ? ARMOR_MAIL : ARMOR_LEATHER;
    if (playerClass == CLASS_DRUID || playerClass == CLASS_ROGUE)
        return ARMOR_LEATHER;
    return ARMOR_CLOTH;  // mage, warlock, priest
}

// The armour kind's one case (EF.3): a holy paladin whose class armour is still mail may wear leather or cloth in a
// slot where it wears no mail with a score above 0
inline bool LighterArmorFits(std::uint32_t playerClass, bool holy, std::uint32_t level, std::uint32_t subclass,
                             bool wornServingMail)
{
    return playerClass == CLASS_PALADIN && holy && ArmorSubclassOf(playerClass, level) == ARMOR_MAIL &&
           (subclass == ARMOR_CLOTH || subclass == ARMOR_LEATHER) && !wornServingMail;
}

// In that case mail with a score above 0 replaces the lighter piece, whatever the lighter one's score
inline bool MailReplacesLighter(std::uint32_t playerClass, bool holy, std::uint32_t level, std::uint32_t subclass,
                                float score, std::uint32_t wornSubclass)
{
    return subclass == ARMOR_MAIL && score > 0.0f && LighterArmorFits(playerClass, holy, level, wornSubclass, false);
}

inline bool ShieldClass(std::uint32_t playerClass)
{
    return playerClass == CLASS_WARRIOR || playerClass == CLASS_PALADIN || playerClass == CLASS_SHAMAN;
}

// Nothing goes to the off hand beside a two-hander, which fills it
inline bool OffHandTaken(Gear const& gear, std::uint32_t inventoryType)
{
    return gear.mainHandFillsOffHand && (inventoryType == INVENTORY_SHIELD || inventoryType == INVENTORY_HOLDABLE ||
                                         inventoryType == INVENTORY_OFF_HAND_WEAPON);
}

// The slot a reward item closes lag on: a weapon the main hand may take goes there itself, though equipping it could
// move the old main hand to the off hand
inline std::uint8_t RewardSlot(std::uint32_t slots, std::uint8_t slot)
{
    return slots & (1u << SLOT_MAIN_HAND) ? SLOT_MAIN_HAND : slot;
}

// SG9 (SG.5, PLAN 3.5): the lag a reward item closes on its slot, in weighted levels: the slot's lag with what is worn
// less its lag with the item (item level `itemLevel`), times the slot's weight (the main weapon three times). 0 for a
// slot that does not count at the bot's level, an item no better than what is worn, and a slot at the reference (its
// lag is 0 already). The same SlotLagOf the gear lag is made of, so a quest's item and the bot's gear part agree
inline float ClosedLag(Gear const& gear, std::uint8_t slot, std::uint32_t itemLevel)
{
    std::uint32_t const countsFrom = CountsFrom(slot, gear.playerClass);
    if (slot >= EQUIPMENT_SLOTS || gear.level < countsFrom)
        return 0.0f;

    float const now = SlotLagOf(gear.slots[slot], gear.level, countsFrom);
    float const with = SlotLagOf(Slot{true, itemLevel}, gear.level, countsFrom);
    std::uint32_t const weight = slot == MainWeaponSlot(gear.playerClass) ? MAIN_WEAPON_WEIGHT : SLOT_WEIGHT;
    return std::max(0.0f, now - with) * static_cast<float>(weight);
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

// SG.9: a remedy holds when it ends within its part's bound: earning the missing sum, and for gear the way to the
// auction house. The gear bound is not applied to the dungeon (WE.6).
// First values: a step that finds them wrong changes them here and says so
constexpr float GEAR_BOUND_MINUTES = 30.0f;
constexpr float TRAIN_BOUND_MINUTES = 30.0f;
constexpr float RIDE_BOUND_MINUTES = 60.0f;
// SG.9: earning is given up after this many of its part's bounds (EarnRules.h EndOf)
constexpr double EARN_SHORT_BOUNDS = 1.5;
// PLAN 3.3: with several parts far behind, training first (the cheapest strength), then gear, then riding
constexpr std::array<Part, 3> CHOICE_ORDER = {Part::Training, Part::Gear, Part::Riding};
// SG.5: a remembered part is chosen again once its lag grew by this many levels
constexpr float NOT_AGAIN_LAG = 1.0f;

enum class Remedy : std::uint8_t
{
    None,
    Train,  // needs and errands' trainer trip
    Ride,   // needs and errands' riding visit
    Buy,    // the auction house's buy trip
    Earn,
    Dungeon  // assembly's dungeon request (WE.6); gear only
};

enum class Reason : std::uint8_t
{
    Holds,  // a remedy is chosen
    Fine,   // no part far behind
    NoRemedy,
    Bound,
    NotAgain
};

// Copper. Training and riding are paid from the money held (the needs' reserve keeps exactly that money for them),
// gear from what the reserve leaves
struct Money
{
    std::uint32_t held{0};
    std::uint32_t spendable{0};
    std::uint32_t trainCost{0};  // the abilities waiting; 0 when no price is known
    std::uint32_t rideCost{0};   // the next riding rank and its mount; 0 when no price is known
    std::uint32_t gearPrice{0};  // a typical upgrade for the slot that lags most; 0 when none is known
    float earnRate{0.0f};        // per minute
};

// What Choose gives: the part (none when no part is far behind) and its lag, the remedy or none with its reason, and
// the sum: the price paid, the sum to earn, or what lacks; for not_again what the remembered earning lacked
struct Choice
{
    std::optional<Part> part;
    float lag{0.0f};
    Remedy remedy{Remedy::None};
    Reason reason{Reason::Fine};
    std::uint32_t sum{0};
    std::uint32_t cost{0};  // the part's price
    float minutes{0.0f};    // the earning's minutes, or the way's for a buy
    float bound{0.0f};      // the part's bound in minutes
};

// One part's memory (SG.5): its lag when its strength activity ended, and the price an earning was for (0 after a
// visit or a buy, which no fuller purse makes worth repeating). Kept per part, by Part, in the bot's planner state
struct PartMemory
{
    bool kept{false};
    float lag{0.0f};
    std::uint32_t lacked{0};
};
using Memory = std::array<PartMemory, 3>;

inline float PartLag(Part part, Parts const& parts)
{
    switch (part)
    {
        case Part::Gear:
            return parts.gearLag;
        case Part::Training:
            return static_cast<float>(parts.trainLag);
        case Part::Riding:
            return static_cast<float>(RidingLag(parts));
    }

    return 0.0f;
}

inline float BoundMinutes(Part part)
{
    return part == Part::Riding ? RIDE_BOUND_MINUTES : part == Part::Gear ? GEAR_BOUND_MINUTES : TRAIN_BOUND_MINUTES;
}

inline std::uint32_t CostOf(Part part, Money const& money)
{
    return part == Part::Gear ? money.gearPrice : part == Part::Training ? money.trainCost : money.rideCost;
}

// The two purses of a bot holding `held` with the needs' reserve `reserve` (StrengthRead.h MoneyOf, the earning's
// progress): all it holds, and what the reserve leaves of it
inline Money Purses(std::uint64_t held, std::uint64_t reserve)
{
    auto const copper = [](std::uint64_t value)
    { return static_cast<std::uint32_t>(std::min<std::uint64_t>(value, std::numeric_limits<std::uint32_t>::max())); };
    Money money;
    money.held = copper(held);
    money.spendable = copper(held > reserve ? held - reserve : 0);
    return money;
}

inline std::uint32_t PurseFor(Part part, Money const& money)
{
    return part == Part::Gear ? money.spendable : money.held;
}

// A far-behind part's remedy, the first that holds: the visit or buy when the purse pays (a buy only with the way
// within the bound), else for gear an eligible dungeon (WE.6: needs no money and no bound, so also with the price
// unknown, the way far or the purse short), else earning the missing sum within the bound
inline Choice RemedyFor(Part part, Parts const& parts, Money const& money, float wayMinutes,
                        bool dungeonEligible = false)
{
    Choice choice;
    choice.part = part;
    choice.lag = PartLag(part, parts);
    choice.cost = CostOf(part, money);
    choice.bound = BoundMinutes(part);
    choice.reason = Reason::NoRemedy;
    std::uint32_t const purse = PurseFor(part, money);
    bool const buys = choice.cost && purse >= choice.cost && (part != Part::Gear || wayMinutes <= choice.bound);
    if (part == Part::Gear && dungeonEligible && !buys)
    {
        choice.remedy = Remedy::Dungeon;
        choice.reason = Reason::Holds;
        choice.bound = 0.0f;
        return choice;
    }

    if (!choice.cost)
        return choice;

    if (purse >= choice.cost)
    {
        choice.sum = choice.cost;
        if (part == Part::Gear)
        {
            choice.minutes = wayMinutes;
            if (wayMinutes > choice.bound)
            {
                choice.reason = Reason::Bound;
                return choice;
            }
        }

        choice.remedy = part == Part::Gear ? Remedy::Buy : part == Part::Training ? Remedy::Train : Remedy::Ride;
        choice.reason = Reason::Holds;
        return choice;
    }

    choice.sum = choice.cost - purse;
    if (money.earnRate <= 0.0f)
        return choice;

    choice.minutes = static_cast<float>(static_cast<double>(choice.sum) / money.earnRate);
    if (choice.minutes > choice.bound)
    {
        choice.reason = Reason::Bound;
        return choice;
    }

    choice.remedy = Remedy::Earn;
    choice.reason = Reason::Holds;
    return choice;
}

// The choice at a checkpoint (PLAN 3.3): the first far-behind part in CHOICE_ORDER whose remedy holds and that its
// memory does not hold back; else the first far-behind part with its reason; else fine. dungeonEligible: an eligible
// dungeon exists for the bot (WE.6), which gear's remedy then takes after the buy and before earning
inline Choice Choose(Parts const& parts, Money const& money, float gearWayMinutes, Memory const& memory,
                     bool dungeonEligible = false)
{
    Choice first;
    for (Part const part : CHOICE_ORDER)
    {
        if (LevelOf(part, parts) != PartLevel::FarBehind)
            continue;

        Choice choice;
        PartMemory const& kept = memory[static_cast<std::size_t>(part)];
        float const lag = PartLag(part, parts);
        bool const grown = lag >= kept.lag + NOT_AGAIN_LAG;
        bool const covered = kept.lacked && PurseFor(part, money) >= kept.lacked;
        if (kept.kept && !grown && !covered)
        {
            choice.part = part;
            choice.lag = lag;
            choice.reason = Reason::NotAgain;
            choice.sum = kept.lacked;
            choice.cost = CostOf(part, money);
            choice.bound = BoundMinutes(part);
        }
        else
            choice = RemedyFor(part, parts, money, gearWayMinutes, dungeonEligible);

        if (choice.remedy != Remedy::None)
            return choice;

        if (!first.part)
            first = choice;
    }

    return first;
}

// The memory after a strength activity ends, however it ends: its part, the part's lag read now, and the price an
// earning was for. A choice of nothing leaves the memory as it was
inline Memory Remember(Memory memory, Choice const& ended, Parts const& parts)
{
    if (!ended.part || ended.remedy == Remedy::None)
        return memory;

    PartMemory& kept = memory[static_cast<std::size_t>(*ended.part)];
    kept.kept = true;
    kept.lag = PartLag(*ended.part, parts);
    kept.lacked = ended.remedy == Remedy::Earn ? ended.cost : 0;
    return memory;
}

// A part that reads fine loses its memory, so an old failure does not hold back a new lag; the caller runs it before
// Choose at every checkpoint
inline Memory Forget(Memory memory, Parts const& parts)
{
    for (Part const part : CHOICE_ORDER)
        if (LevelOf(part, parts) == PartLevel::Fine)
            memory[static_cast<std::size_t>(part)] = PartMemory{};

    return memory;
}

// The decision row's words
inline std::string_view RemedyWord(Remedy remedy)
{
    switch (remedy)
    {
        case Remedy::None:
            return "none";
        case Remedy::Train:
            return "train";
        case Remedy::Ride:
            return "ride";
        case Remedy::Buy:
            return "buy";
        case Remedy::Earn:
            return "earn";
        case Remedy::Dungeon:
            return "dungeon";
    }

    return "none";
}

inline std::string_view PartWord(Part part)
{
    switch (part)
    {
        case Part::Gear:
            return "gear";
        case Part::Training:
            return "training";
        case Part::Riding:
            return "riding";
    }

    return "gear";
}

inline std::string_view LevelWord(PartLevel level)
{
    switch (level)
    {
        case PartLevel::Fine:
            return "fine";
        case PartLevel::Behind:
            return "behind";
        case PartLevel::FarBehind:
            return "far";
    }

    return "fine";
}

inline std::string_view ReasonWord(Reason reason)
{
    switch (reason)
    {
        case Reason::Holds:
            return "holds";
        case Reason::Fine:
            return "fine";
        case Reason::NoRemedy:
            return "no_remedy";
        case Reason::Bound:
            return "bound";
        case Reason::NotAgain:
            return "not_again";
    }

    return "";
}
}  // namespace Strength

#endif
