/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of how far a bot lags behind its level (strength plan SG2, src/Ai/World/Rpg/StrengthRules.h).
// Cases: the reference and its inverse at the table's corners and inside its jumps; a level-12 bot in what w3's bots
// of level 10 to 14 wear (SG1's third table) lags as the hand count says; an empty slot before and after its level;
// a two-hander; a piece far above the reference hides nothing; the class differences of the slot table; each part's
// level at each threshold of SG.4's table and one level either side. Invariants over random gear: a slot's lag and
// the mean within [0, level - 1]; a better piece, or one in an empty slot, never raises the lag and changes no other
// slot. The choice at a checkpoint (SG4, PLAN 3.3), one case per line: nothing far behind; training, gear and riding
// far behind with the price payable, with a small and a large missing sum, gear also with the way beyond the bound;
// no price or no earnings; two parts far behind; "not again" after each end, and again once the lag grew by a level or
// the purse covers; a part reading fine forgets. A holy paladin's lighter armour below 40 (EF.3): leather while no
// mail serves it, serving mail over better scored leather, nothing lighter from 40 or for another spec or class.
// Invariants over random inputs: only a far-behind part is named, no named remedy breaks its bound, and right after
// Remember the same inputs never name that part again unless its purse covers what it lacked. Usage: strength-selftest.
// Exit code 1 on a failed check.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "StrengthBuy.h"
#include "StrengthRules.h"

using Strength::Choice;
using Strength::Gear;
using Strength::GearLagResult;
using Strength::Memory;
using Strength::Money;
using Strength::Part;
using Strength::PartLevel;
using Strength::Parts;
using Strength::Reason;
using Strength::Remedy;

namespace
{
constexpr float EPSILON = 1.0e-4f;
constexpr std::uint32_t RANDOM_ROUNDS = 4000;
constexpr std::uint32_t RANDOM_ITEM_LEVEL_LIMIT = 251;  // item levels 0 to 250, past the reference's top
constexpr std::uint32_t RANDOM_RAISE_LIMIT = 41;        // a better piece is 1 to 40 item levels better
constexpr std::array<std::uint32_t, 10> CLASSES = {
    Strength::CLASS_WARRIOR, Strength::CLASS_PALADIN,      Strength::CLASS_HUNTER, Strength::CLASS_ROGUE,
    Strength::CLASS_PRIEST,  Strength::CLASS_DEATH_KNIGHT, Strength::CLASS_SHAMAN, Strength::CLASS_MAGE,
    Strength::CLASS_WARLOCK, Strength::CLASS_DRUID};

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

bool Near(float a, float b) { return std::fabs(a - b) < EPSILON; }

void Wear(Gear& gear, std::uint8_t slot, std::uint32_t itemLevel)
{
    gear.slots[slot].worn = true;
    gear.slots[slot].itemLevel = itemLevel;
}

Gear Naked(std::uint32_t level, std::uint32_t playerClass)
{
    Gear gear;
    gear.level = level;
    gear.playerClass = playerClass;
    return gear;
}

// Every slot that counts for the bot filled with a piece of its own level's reference
Gear AtReference(std::uint32_t level, std::uint32_t playerClass)
{
    Gear gear = Naked(level, playerClass);
    for (std::uint8_t slot = 0; slot < Strength::EQUIPMENT_SLOTS; ++slot)
        if (level >= Strength::CountsFrom(slot, playerClass))
            Wear(gear, slot, Strength::ReferenceItemLevel(level));

    return gear;
}

PartLevel GearLevel(std::uint32_t level, float lag)
{
    Parts parts;
    parts.level = level;
    parts.gearLag = lag;
    return Strength::LevelOf(Part::Gear, parts);
}

PartLevel TrainingLevel(std::uint32_t waiting, std::uint32_t lag)
{
    Parts parts;
    parts.level = 30;
    parts.trainWaiting = waiting;
    parts.trainLag = lag;
    return Strength::LevelOf(Part::Training, parts);
}

Parts Riding(std::uint32_t level, std::uint32_t rankLevel)
{
    Parts parts;
    parts.level = level;
    parts.rideRankLevel = rankLevel;
    return parts;
}

void CheckReference()
{
    Check(Strength::ReferenceItemLevel(1) == 6, "reference at level 1");
    Check(Strength::ReferenceItemLevel(12) == 17, "reference at level 12 (the plan's piece of item level 17)");
    Check(Strength::ReferenceItemLevel(60) == 65, "reference at level 60");
    Check(Strength::ReferenceItemLevel(61) == 93, "reference at level 61");
    Check(Strength::ReferenceItemLevel(70) == 120, "reference at level 70");
    Check(Strength::ReferenceItemLevel(71) == 146, "reference at level 71");
    Check(Strength::ReferenceItemLevel(80) == 182, "reference at level 80");
    Check(Strength::ReferenceItemLevel(0) == 6, "reference below level 1 is level 1's");
    Check(Strength::ReferenceItemLevel(81) == 182, "reference above the cap is the cap's");

    Check(Near(Strength::LevelOfItem(17), 12.0f), "item level 17 is of level 12");
    Check(Near(Strength::LevelOfItem(6), 1.0f), "item level 6 is of level 1");
    Check(Near(Strength::LevelOfItem(1), 1.0f), "item level 1 is of level 1, not below");
    Check(Near(Strength::LevelOfItem(0), 1.0f), "item level 0 is of level 1, not below");
    Check(Near(Strength::LevelOfItem(65), 60.0f), "item level 65 is of level 60");
    Check(Near(Strength::LevelOfItem(79), 60.5f), "item level 79 inside the first jump is interpolated");
    Check(Near(Strength::LevelOfItem(93), 61.0f), "item level 93 is of level 61");
    Check(Near(Strength::LevelOfItem(96), 62.0f), "item level 96 is of level 62");
    Check(Near(Strength::LevelOfItem(120), 70.0f), "item level 120 is of level 70");
    Check(Near(Strength::LevelOfItem(133), 70.5f), "item level 133 inside the second jump is interpolated");
    Check(Near(Strength::LevelOfItem(146), 71.0f), "item level 146 is of level 71");
    Check(Near(Strength::LevelOfItem(182), 80.0f), "item level 182 is of level 80");
    Check(Near(Strength::LevelOfItem(300), 80.0f), "item level 300 is of level 80, not above");

    bool rising = true;
    bool inverse = true;
    for (std::uint32_t level = 1; level <= Strength::CAP_LEVEL; ++level)
    {
        if (level > 1 && Strength::ReferenceItemLevel(level) <= Strength::ReferenceItemLevel(level - 1))
            rising = false;
        if (!Near(Strength::LevelOfItem(Strength::ReferenceItemLevel(level)), static_cast<float>(level)))
            inverse = false;
    }
    Check(rising, "the reference rises with every level");
    Check(inverse, "the level of each level's reference is that level");

    bool monotone = true;
    for (std::uint32_t itemLevel = 1; itemLevel < RANDOM_ITEM_LEVEL_LIMIT; ++itemLevel)
        if (Strength::LevelOfItem(itemLevel) < Strength::LevelOfItem(itemLevel - 1))
            monotone = false;
    Check(monotone, "an item's level never falls with its item level");
}

// SG1's third table, band 10 to 14 (195 bots, 58 of them level 12): the mean item level per slot, rounded. A warrior
void CheckLevelTwelve()
{
    Gear gear = Naked(12, Strength::CLASS_WARRIOR);
    Wear(gear, Strength::SLOT_HEAD, 5);       // 5 % wear one; counts from 55: left out
    Wear(gear, Strength::SLOT_CHEST, 9);      // level 4, lag 8
    Wear(gear, Strength::SLOT_WAIST, 8);      // level 3, lag 9
    Wear(gear, Strength::SLOT_LEGS, 8);       // level 3, lag 9
    Wear(gear, Strength::SLOT_FEET, 7);       // level 2, lag 10
    Wear(gear, Strength::SLOT_WRISTS, 10);    // level 5, lag 7
    Wear(gear, Strength::SLOT_HANDS, 8);      // level 3, lag 9
    Wear(gear, Strength::SLOT_FINGER_1, 15);  // 5 % wear one; counts from 30: left out
    Wear(gear, Strength::SLOT_BACK, 10);      // level 5; counts from 12: lag 0, as none
    Wear(gear, Strength::SLOT_MAIN_HAND, 8);  // level 3, lag 9, three times
    // Off hand empty (67 % of them), counts from 10: lag 2. Ranged counts from 15: left out
    GearLagResult const result = Strength::GearLag(gear);

    // (8 + 9 + 9 + 10 + 7 + 9 + 0 + 3 x 9 + 2) / (6 + 1 + 3 + 1) = 81 / 11
    Check(Near(result.lag, 81.0f / 11.0f), "level 12 in w3's gear lags 81 / 11 levels");
    Check(Near(result.slots[Strength::SLOT_BACK].lag, 0.0f), "level 12: the old cloak lags 0, its slot starts at 12");
    Check(result.slotsCounted == 9, "level 12 counts 9 slots");
    Check(result.weightSum == 11, "level 12 weighs 11 (the main hand three times)");
    Check(!result.slots[Strength::SLOT_HEAD].counts, "level 12: the head is left out though worn");
    Check(!result.slots[Strength::SLOT_FINGER_1].counts, "level 12: a ring is left out though worn");
    Check(!result.slots[Strength::SLOT_RANGED].counts, "level 12: the ranged slot is left out");
    Check(!result.slots[Strength::SLOT_SHIRT].counts && !result.slots[Strength::SLOT_TABARD].counts,
          "level 12: shirt and tabard never count");
    Check(Near(result.slots[Strength::SLOT_FEET].lag, 10.0f), "level 12: the feet lag 10");
    Check(Near(result.slots[Strength::SLOT_OFF_HAND].lag, 2.0f), "level 12: the empty off hand lags 2");
    Check(result.slots[Strength::SLOT_MAIN_HAND].weight == Strength::MAIN_WEAPON_WEIGHT,
          "level 12: the main hand weighs three");
    Check(result.slots[Strength::SLOT_CHEST].weight == 1, "level 12: the chest weighs one");
    Check(result.slots[Strength::SLOT_HEAD].weight == 0, "level 12: a slot left out weighs nothing");

    Parts parts;
    parts.level = gear.level;
    parts.gearLag = result.lag;
    Check(Strength::LevelOf(Part::Gear, parts) == PartLevel::Behind, "level 12 in w3's gear is behind");
}

void CheckEmptySlot()
{
    auto slotAt = [](std::uint32_t level, std::uint8_t slot)
    { return Strength::GearLag(Naked(level, Strength::CLASS_WARRIOR)).slots[slot]; };

    Check(!slotAt(11, Strength::SLOT_BACK).counts, "empty cloak at 11, before its level: left out");
    Check(slotAt(12, Strength::SLOT_BACK).counts && Near(slotAt(12, Strength::SLOT_BACK).lag, 0.0f),
          "empty cloak at 12, its level: lags 0");
    Check(Near(slotAt(15, Strength::SLOT_BACK).lag, 3.0f), "empty cloak at 15 lags 3");
    Check(!slotAt(9, Strength::SLOT_OFF_HAND).counts, "empty off hand at 9: left out");
    Check(Near(slotAt(10, Strength::SLOT_OFF_HAND).lag, 0.0f), "empty off hand at 10 lags 0");
    Check(!slotAt(29, Strength::SLOT_FINGER_2).counts, "empty ring at 29: left out");
    Check(Near(slotAt(31, Strength::SLOT_FINGER_2).lag, 1.0f), "empty ring at 31 lags 1");
    Check(slotAt(1, Strength::SLOT_CHEST).counts && Near(slotAt(1, Strength::SLOT_CHEST).lag, 0.0f),
          "empty chest at 1 counts and lags 0");
    Check(Near(slotAt(5, Strength::SLOT_CHEST).lag, 4.0f), "empty chest at 5 lags 4");

    GearLagResult const first = Strength::GearLag(Naked(1, Strength::CLASS_WARRIOR));
    Check(first.slotsCounted == 7 && Near(first.lag, 0.0f), "a naked level-1 bot counts 7 slots and lags 0");
    GearLagResult const none = Strength::GearLag(Naked(0, Strength::CLASS_WARRIOR));
    Check(none.slotsCounted == 0 && Near(none.lag, 0.0f), "no slot counted: lag 0");

    // A slot lags only from the level at which it starts to count: an older piece lags no more than nothing
    Gear old = Naked(14, Strength::CLASS_WARRIOR);
    Wear(old, Strength::SLOT_BACK, 10);
    Check(Near(Strength::GearLag(old).slots[Strength::SLOT_BACK].lag, 2.0f), "a level-5 cloak at 14 lags 2, as none");
    Wear(old, Strength::SLOT_BACK, 18);
    Check(Near(Strength::GearLag(old).slots[Strength::SLOT_BACK].lag, 1.0f), "a level-13 cloak at 14 lags 1");
}

// A level-20 warrior at the reference but for a main hand of level 15 (lag 5): 10 slots weigh 12
void CheckTwoHander()
{
    Gear gear = AtReference(20, Strength::CLASS_WARRIOR);
    Wear(gear, Strength::SLOT_MAIN_HAND, 20);
    gear.slots[Strength::SLOT_OFF_HAND].worn = false;

    gear.mainHandFillsOffHand = true;
    GearLagResult const twoHand = Strength::GearLag(gear);
    Check(Near(twoHand.slots[Strength::SLOT_OFF_HAND].lag, 5.0f), "a two-hander fills the off hand with its lag");
    Check(Near(twoHand.lag, 20.0f / 12.0f), "two-hander: (3 x 5 + 5) / 12");
    Check(twoHand.slotsCounted == 10 && twoHand.weightSum == 12, "level 20 counts 10 slots weighing 12");

    gear.mainHandFillsOffHand = false;
    GearLagResult const empty = Strength::GearLag(gear);
    Check(Near(empty.slots[Strength::SLOT_OFF_HAND].lag, 10.0f), "an empty off hand at 20 lags 10");
    Check(Near(empty.lag, 25.0f / 12.0f), "one-hander and nothing: (3 x 5 + 10) / 12");

    Wear(gear, Strength::SLOT_OFF_HAND, 22);  // titan grip: the off hand is its own (level 17, lag 3)
    Check(Near(Strength::GearLag(gear).slots[Strength::SLOT_OFF_HAND].lag, 3.0f), "titan grip: own off hand");

    Gear young = AtReference(9, Strength::CLASS_WARRIOR);
    young.mainHandFillsOffHand = true;
    Check(!Strength::GearLag(young).slots[Strength::SLOT_OFF_HAND].counts, "a two-hander at 9: off hand left out");
}

// What a quest's reward item may close lag with (FillUpgrades): the class's armour kind and shields, nothing to the off
// hand beside a two-hander, and a weapon the main hand may take on that slot
void CheckRewardFit()
{
    using Strength::ArmorSubclassOf;
    Check(ArmorSubclassOf(Strength::CLASS_MAGE, 80) == Strength::ARMOR_CLOTH &&
              ArmorSubclassOf(Strength::CLASS_PRIEST, 80) == Strength::ARMOR_CLOTH &&
              ArmorSubclassOf(Strength::CLASS_WARLOCK, 80) == Strength::ARMOR_CLOTH,
          "a cloth class wears no plate");
    Check(ArmorSubclassOf(Strength::CLASS_WARRIOR, 39) == Strength::ARMOR_MAIL &&
              ArmorSubclassOf(Strength::CLASS_WARRIOR, 40) == Strength::ARMOR_PLATE &&
              ArmorSubclassOf(Strength::CLASS_PALADIN, 40) == Strength::ARMOR_PLATE &&
              ArmorSubclassOf(Strength::CLASS_DEATH_KNIGHT, 55) == Strength::ARMOR_PLATE,
          "plate from 40, a death knight's from the start");
    Check(ArmorSubclassOf(Strength::CLASS_HUNTER, 39) == Strength::ARMOR_LEATHER &&
              ArmorSubclassOf(Strength::CLASS_SHAMAN, 40) == Strength::ARMOR_MAIL &&
              ArmorSubclassOf(Strength::CLASS_DRUID, 80) == Strength::ARMOR_LEATHER &&
              ArmorSubclassOf(Strength::CLASS_ROGUE, 80) == Strength::ARMOR_LEATHER,
          "mail from 40 for hunter and shaman, leather for druid and rogue");
    Check(Strength::ShieldClass(Strength::CLASS_WARRIOR) && Strength::ShieldClass(Strength::CLASS_PALADIN) &&
              Strength::ShieldClass(Strength::CLASS_SHAMAN) && !Strength::ShieldClass(Strength::CLASS_MAGE) &&
              !Strength::ShieldClass(Strength::CLASS_DEATH_KNIGHT),
          "shields for warrior, paladin and shaman alone");

    Gear gear = AtReference(20, Strength::CLASS_WARRIOR);
    gear.mainHandFillsOffHand = true;
    Check(Strength::OffHandTaken(gear, Strength::INVENTORY_SHIELD) &&
              Strength::OffHandTaken(gear, Strength::INVENTORY_HOLDABLE) &&
              Strength::OffHandTaken(gear, Strength::INVENTORY_OFF_HAND_WEAPON) && !Strength::OffHandTaken(gear, 17),
          "beside a two-hander a shield is nothing, another two-hander is not");
    gear.mainHandFillsOffHand = false;
    Check(!Strength::OffHandTaken(gear, Strength::INVENTORY_SHIELD), "a shield beside a one-hander counts");

    constexpr std::uint32_t BOTH_HANDS = (1u << Strength::SLOT_MAIN_HAND) | (1u << Strength::SLOT_OFF_HAND);
    Check(Strength::RewardSlot(BOTH_HANDS, Strength::SLOT_OFF_HAND) == Strength::SLOT_MAIN_HAND &&
              Strength::RewardSlot(1u << Strength::SLOT_OFF_HAND, Strength::SLOT_OFF_HAND) == Strength::SLOT_OFF_HAND,
          "a weapon the main hand may take closes lag there");
}

// A level-30 warrior at the reference but for feet of level 20 (lag 10): 12 slots weigh 14
void CheckFarAbove()
{
    Gear gear = AtReference(30, Strength::CLASS_WARRIOR);
    Wear(gear, Strength::SLOT_FEET, 25);
    GearLagResult const plain = Strength::GearLag(gear);
    Wear(gear, Strength::SLOT_CHEST, 200);
    GearLagResult const shiny = Strength::GearLag(gear);

    Check(plain.slotsCounted == 12 && plain.weightSum == 14, "level 30 counts 12 slots weighing 14");
    Check(Near(plain.lag, 10.0f / 14.0f), "level 30: the feet's lag over 14");
    Check(Near(shiny.lag, plain.lag), "a chest far above the reference hides nothing of the feet");
    Check(Near(shiny.slots[Strength::SLOT_CHEST].lag, 0.0f), "a piece above the reference lags 0");
}

void CheckClasses()
{
    Check(Strength::CountsFrom(Strength::SLOT_HEAD, Strength::CLASS_PRIEST) == 60, "a cloth wearer's head: 60");
    Check(Strength::CountsFrom(Strength::SLOT_HEAD, Strength::CLASS_ROGUE) == 55, "a rogue's head: 55");
    Check(Strength::CountsFrom(Strength::SLOT_HEAD, Strength::CLASS_WARRIOR) == 55, "a warrior's head: 55");
    Check(Strength::CountsFrom(Strength::SLOT_SHOULDERS, Strength::CLASS_MAGE) == 40, "shoulders: 40");
    Check(Strength::CountsFrom(Strength::SLOT_NECK, Strength::CLASS_DRUID) == 50, "neck: 50");
    Check(Strength::CountsFrom(Strength::SLOT_TRINKET_2, Strength::CLASS_SHAMAN) == 50, "trinkets: 50");
    Check(Strength::CountsFrom(Strength::SLOT_RANGED, Strength::CLASS_ROGUE) == 15, "a rogue's ranged: 15");
    Check(Strength::CountsFrom(Strength::SLOT_RANGED, Strength::CLASS_WARLOCK) == 15, "a wand: 15");

    bool relic = true;
    for (std::uint32_t const playerClass :
         {Strength::CLASS_PALADIN, Strength::CLASS_SHAMAN, Strength::CLASS_DRUID, Strength::CLASS_DEATH_KNIGHT})
        if (Strength::GearLag(Naked(Strength::CAP_LEVEL, playerClass)).slots[Strength::SLOT_RANGED].counts)
            relic = false;
    Check(relic, "a relic's slot never counts");

    Check(Strength::MainWeaponSlot(Strength::CLASS_WARRIOR) == Strength::SLOT_MAIN_HAND, "a warrior's main hand");
    Check(Strength::MainWeaponSlot(Strength::CLASS_HUNTER) == Strength::SLOT_RANGED, "a hunter's main weapon");
    GearLagResult const hunter = Strength::GearLag(Naked(5, Strength::CLASS_HUNTER));
    Check(hunter.slots[Strength::SLOT_RANGED].counts &&
              hunter.slots[Strength::SLOT_RANGED].weight == Strength::MAIN_WEAPON_WEIGHT,
          "a hunter's ranged counts from level 1, three times");
    Check(hunter.slots[Strength::SLOT_MAIN_HAND].counts && hunter.slots[Strength::SLOT_MAIN_HAND].weight == 1,
          "a hunter's main hand counts once");

    bool never = true;
    for (std::uint32_t const playerClass : CLASSES)
        if (Strength::CountsFrom(Strength::SLOT_SHIRT, playerClass) <= Strength::CAP_LEVEL ||
            Strength::CountsFrom(Strength::SLOT_TABARD, playerClass) <= Strength::CAP_LEVEL)
            never = false;
    Check(never, "shirt and tabard never count for any class");
}

void CheckGrades()
{
    Check(GearLevel(1, 0.0f) == PartLevel::Fine, "gear: level 1 is fine");
    Check(GearLevel(9, 30.0f) == PartLevel::Fine, "gear: level 9 is never behind");
    Check(GearLevel(10, 7.0f) == PartLevel::Behind, "gear: level 10 lag 7 is behind (band starts)");
    Check(GearLevel(10, 5.0f) == PartLevel::Fine, "gear 10-19: lag 5 fine");
    Check(GearLevel(10, 6.0f) == PartLevel::Fine, "gear 10-19: lag 6 fine");
    Check(GearLevel(10, 6.1f) == PartLevel::Behind, "gear 10-19: lag 6.1 behind");
    Check(GearLevel(15, 7.0f) == PartLevel::Behind, "gear 10-19: lag 7 behind");
    Check(GearLevel(15, 9.0f) == PartLevel::Behind, "gear 10-19: lag 9 behind");
    Check(GearLevel(19, 10.0f) == PartLevel::Behind, "gear 10-19: lag 10 behind");
    Check(GearLevel(19, 10.1f) == PartLevel::FarBehind, "gear 10-19: lag 10.1 far behind");
    Check(GearLevel(19, 11.0f) == PartLevel::FarBehind, "gear 10-19: lag 11 far behind");

    Check(GearLevel(19, 5.5f) == PartLevel::Fine, "gear: level 19 lag 5.5 fine");
    Check(GearLevel(20, 5.5f) == PartLevel::Behind, "gear: level 20 lag 5.5 behind (band starts)");
    Check(GearLevel(20, 4.0f) == PartLevel::Fine, "gear 20-39: lag 4 fine");
    Check(GearLevel(20, 5.0f) == PartLevel::Fine, "gear 20-39: lag 5 fine");
    Check(GearLevel(30, 6.0f) == PartLevel::Behind, "gear 20-39: lag 6 behind");
    Check(GearLevel(30, 7.0f) == PartLevel::Behind, "gear 20-39: lag 7 behind");
    Check(GearLevel(39, 8.0f) == PartLevel::Behind, "gear 20-39: lag 8 behind");
    Check(GearLevel(39, 9.0f) == PartLevel::FarBehind, "gear 20-39: lag 9 far behind");

    Check(GearLevel(39, 4.5f) == PartLevel::Fine, "gear: level 39 lag 4.5 fine");
    Check(GearLevel(40, 4.5f) == PartLevel::Behind, "gear: level 40 lag 4.5 behind (band starts)");
    Check(GearLevel(39, 7.5f) == PartLevel::Behind, "gear: level 39 lag 7.5 behind");
    Check(GearLevel(40, 7.5f) == PartLevel::FarBehind, "gear: level 40 lag 7.5 far behind");
    Check(GearLevel(40, 3.0f) == PartLevel::Fine, "gear 40+: lag 3 fine");
    Check(GearLevel(40, 4.0f) == PartLevel::Fine, "gear 40+: lag 4 fine");
    Check(GearLevel(60, 5.0f) == PartLevel::Behind, "gear 40+: lag 5 behind");
    Check(GearLevel(60, 6.0f) == PartLevel::Behind, "gear 40+: lag 6 behind");
    Check(GearLevel(80, 7.0f) == PartLevel::Behind, "gear 40+: lag 7 behind");
    Check(GearLevel(80, 8.0f) == PartLevel::FarBehind, "gear 40+: lag 8 far behind");

    Check(TrainingLevel(0, 0) == PartLevel::Fine, "training: nothing waits, fine");
    Check(TrainingLevel(0, 5) == PartLevel::Fine, "training: nothing waits, fine whatever the lag");
    Check(TrainingLevel(1, 0) == PartLevel::Behind, "training: one waits since this level, behind");
    Check(TrainingLevel(1, 1) == PartLevel::Behind, "training: one waits for 1 level, behind");
    Check(TrainingLevel(1, 2) == PartLevel::FarBehind, "training: one waits for 2 levels, far behind");
    Check(TrainingLevel(1, 3) == PartLevel::FarBehind, "training: one waits for 3 levels, far behind");
    Check(TrainingLevel(3, 1) == PartLevel::Behind, "training: 3 wait for 1 level, behind");
    Check(TrainingLevel(4, 0) == PartLevel::FarBehind, "training: 4 wait, far behind");
    Check(TrainingLevel(5, 0) == PartLevel::FarBehind, "training: 5 wait, far behind");

    struct RideCase
    {
        std::uint32_t level;
        std::uint32_t lag;
        PartLevel partLevel;
    };
    constexpr std::uint32_t RANK_LEVEL = 20;
    for (RideCase const& c : {RideCase{19, 0, PartLevel::Fine}, RideCase{20, 0, PartLevel::Behind},
                              RideCase{21, 1, PartLevel::Behind}, RideCase{22, 2, PartLevel::Behind},
                              RideCase{23, 3, PartLevel::FarBehind}, RideCase{24, 4, PartLevel::FarBehind}})
    {
        Parts const parts = Riding(c.level, RANK_LEVEL);
        std::string const name = "riding: rank of 20 at level " + std::to_string(c.level);
        Check(Strength::RidingLag(parts) == c.lag, name + ", lag");
        Check(Strength::LevelOf(Part::Riding, parts) == c.partLevel, name + ", part's level");
    }
    Check(Strength::RidingLag(Riding(80, 0)) == 0 && Strength::LevelOf(Part::Riding, Riding(80, 0)) == PartLevel::Fine,
          "riding: rank and mount bought, lag 0 and fine");
}

// A small linear congruential generator: the same gear on every run
std::uint32_t Next(std::uint32_t& seed)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

void CheckInvariants()
{
    std::uint32_t seed = 12345u;
    bool bounded = true;
    bool better = true;
    bool ownSlot = true;
    for (std::uint32_t round = 0; round < RANDOM_ROUNDS; ++round)
    {
        Gear gear = Naked(1 + Next(seed) % Strength::CAP_LEVEL, CLASSES[Next(seed) % CLASSES.size()]);
        gear.mainHandFillsOffHand = Next(seed) % 2 == 0;
        for (Strength::Slot& slot : gear.slots)
        {
            slot.worn = Next(seed) % 2 == 0;
            slot.itemLevel = Next(seed) % RANDOM_ITEM_LEVEL_LIMIT;
        }

        GearLagResult const before = Strength::GearLag(gear);
        float const top = static_cast<float>(gear.level - 1);
        if (before.lag < 0.0f || before.lag > top + EPSILON)
            bounded = false;
        for (Strength::SlotLag const& slot : before.slots)
            if (slot.lag < 0.0f || slot.lag > top + EPSILON)
                bounded = false;

        // A better piece, or any piece where there was none
        auto const raised = static_cast<std::uint8_t>(Next(seed) % Strength::EQUIPMENT_SLOTS);
        if (gear.slots[raised].worn)
            gear.slots[raised].itemLevel += 1 + Next(seed) % RANDOM_RAISE_LIMIT;
        else
            gear.slots[raised].worn = true;
        GearLagResult const after = Strength::GearLag(gear);
        if (after.lag > before.lag + EPSILON)
            better = false;
        for (std::uint8_t slot = 0; slot < Strength::EQUIPMENT_SLOTS; ++slot)
        {
            bool const filled =
                gear.mainHandFillsOffHand && raised == Strength::SLOT_MAIN_HAND && slot == Strength::SLOT_OFF_HAND;
            if (slot != raised && !filled && !Near(after.slots[slot].lag, before.slots[slot].lag))
                ownSlot = false;
        }
    }
    Check(bounded, "every lag within [0, level - 1]");
    Check(better, "a better piece, or one in an empty slot, never raises the gear lag");
    Check(ownSlot, "a better piece changes only its own slot (and a two-hander's off hand)");
}

// The choice's inputs: a level-30 bot with every part fine, and one part made far behind
constexpr std::uint32_t CHOICE_LEVEL = 30;
constexpr float GEAR_FAR_LAG = 9.0f;   // far behind from 20 on above 8
constexpr std::uint32_t RANK_AT = 27;  // riding lag 3 at level 30: far behind
constexpr std::uint32_t TRAIN_COST = 1500;
constexpr std::uint32_t RIDE_COST = 40000;
constexpr std::uint32_t GEAR_PRICE = 2000;
constexpr float EARN_RATE = 100.0f;  // copper per minute
constexpr float NEAR_WAY = 10.0f;
constexpr float FAR_WAY = 31.0f;

Parts FineParts()
{
    Parts parts;
    parts.level = CHOICE_LEVEL;
    return parts;
}

Parts FarTraining(Parts parts)
{
    parts.trainWaiting = Strength::TRAIN_FAR_WAITING;
    return parts;
}

Parts FarGear(Parts parts)
{
    parts.gearLag = GEAR_FAR_LAG;
    return parts;
}

Parts FarRiding(Parts parts)
{
    parts.rideRankLevel = RANK_AT;
    return parts;
}

Money Purse(std::uint32_t held, std::uint32_t spendable)
{
    Money money;
    money.held = held;
    money.spendable = spendable;
    money.trainCost = TRAIN_COST;
    money.rideCost = RIDE_COST;
    money.gearPrice = GEAR_PRICE;
    money.earnRate = EARN_RATE;
    return money;
}

bool Is(Choice const& choice, Part part, Remedy remedy, Reason reason, std::uint32_t sum)
{
    return choice.part && *choice.part == part && choice.remedy == remedy && choice.reason == reason &&
           choice.sum == sum;
}

void CheckChoiceFine()
{
    Memory const none{};
    Choice const fine = Strength::Choose(FineParts(), Purse(0, 0), NEAR_WAY, none);
    Check(!fine.part && fine.remedy == Remedy::None && fine.reason == Reason::Fine, "choice: nothing behind, nothing");

    Parts behind = FineParts();
    behind.gearLag = 6.0f;
    behind.trainWaiting = 1;
    behind.trainLag = 1;
    behind.rideRankLevel = CHOICE_LEVEL;
    Check(Strength::LevelOf(Part::Gear, behind) == PartLevel::Behind &&
              Strength::LevelOf(Part::Training, behind) == PartLevel::Behind &&
              Strength::LevelOf(Part::Riding, behind) == PartLevel::Behind,
          "choice: the 'only behind' fixture is behind in every part");
    Choice const onlyBehind = Strength::Choose(behind, Purse(100000, 100000), NEAR_WAY, none);
    Check(!onlyBehind.part && onlyBehind.remedy == Remedy::None && onlyBehind.reason == Reason::Fine,
          "choice: parts only behind send the bot nowhere, even with the purse full");
}

void CheckChoiceTraining()
{
    Memory const none{};
    Parts const parts = FarTraining(FineParts());
    Choice const payable = Strength::Choose(parts, Purse(TRAIN_COST, TRAIN_COST), NEAR_WAY, none);
    Check(Is(payable, Part::Training, Remedy::Train, Reason::Holds, TRAIN_COST), "training payable: the trainer");
    Check(Is(Strength::Choose(parts, Purse(TRAIN_COST, 0), NEAR_WAY, none), Part::Training, Remedy::Train,
             Reason::Holds, TRAIN_COST),
          "training: paid from the money held, not the spendable purse the reserve keeps it from");

    Choice const small = Strength::Choose(parts, Purse(1000, 1000), NEAR_WAY, none);
    Check(Is(small, Part::Training, Remedy::Earn, Reason::Holds, 500) && Near(small.minutes, 5.0f) &&
              Near(small.bound, Strength::TRAIN_BOUND_MINUTES) && small.cost == TRAIN_COST,
          "training short by a small sum: earn it (5 of 30 minutes)");
    Money edge = Purse(0, 0);
    edge.trainCost = 3000;
    Check(Is(Strength::Choose(parts, edge, NEAR_WAY, none), Part::Training, Remedy::Earn, Reason::Holds, 3000),
          "training: earning in exactly its bound holds");
    edge.trainCost = 3001;
    Choice const large = Strength::Choose(parts, edge, NEAR_WAY, none);
    Check(Is(large, Part::Training, Remedy::None, Reason::Bound, 3001), "training short by a large sum: quests on");
}

void CheckChoiceGear()
{
    Memory const none{};
    Parts const parts = FarGear(FineParts());
    Choice const buy = Strength::Choose(parts, Purse(GEAR_PRICE, GEAR_PRICE), NEAR_WAY, none);
    Check(Is(buy, Part::Gear, Remedy::Buy, Reason::Holds, GEAR_PRICE) && Near(buy.minutes, NEAR_WAY) &&
              Near(buy.bound, Strength::GEAR_BOUND_MINUTES),
          "gear: the purse covers the price, the buy trip");
    Check(Is(Strength::Choose(parts, Purse(GEAR_PRICE, GEAR_PRICE), Strength::GEAR_BOUND_MINUTES, none), Part::Gear,
             Remedy::Buy, Reason::Holds, GEAR_PRICE),
          "gear: a way of exactly the bound holds");
    Check(Is(Strength::Choose(parts, Purse(GEAR_PRICE, GEAR_PRICE), FAR_WAY, none), Part::Gear, Remedy::None,
             Reason::Bound, GEAR_PRICE),
          "gear: the way beyond the bound, nothing to earn: quests on");
    Check(Is(Strength::Choose(parts, Purse(GEAR_PRICE, 1500), NEAR_WAY, none), Part::Gear, Remedy::Earn, Reason::Holds,
             500),
          "gear: money held but kept for training and riding is not spent: earn the rest");
    Choice const small = Strength::Choose(parts, Purse(0, 1000), NEAR_WAY, none);
    Check(Is(small, Part::Gear, Remedy::Earn, Reason::Holds, 1000) && Near(small.minutes, 10.0f),
          "gear short by a small sum: earn it");
    Check(Is(Strength::Choose(parts, Purse(0, 1000), FAR_WAY, none), Part::Gear, Remedy::Earn, Reason::Holds, 1000),
          "gear short by a small sum and the way far: earn it (the plan bounds the earning, not the way)");
    Money large = Purse(0, 0);
    large.gearPrice = 3100;
    Check(Is(Strength::Choose(parts, large, NEAR_WAY, none), Part::Gear, Remedy::None, Reason::Bound, 3100),
          "gear short by a large sum: quests on");
}

// WE.6 (plan 3.6): gear far behind may name a dungeon: buy first, then the dungeon, then earn; the 30-minute bound is
// not applied to it, and the not-again memory holds it back like any remedy
void CheckChoiceDungeon()
{
    Memory const none{};
    constexpr bool DUNGEON = true;
    Parts const gear = FarGear(FineParts());
    Choice const asked = Strength::Choose(gear, Purse(0, 0), NEAR_WAY, none, DUNGEON);
    Check(Is(asked, Part::Gear, Remedy::Dungeon, Reason::Holds, 0) && Near(asked.minutes, 0.0f) &&
              Near(asked.bound, 0.0f) && asked.cost == GEAR_PRICE,
          "dungeon: gear far, nothing to buy, an eligible dungeon: it, with no bound");
    Check(Is(Strength::Choose(gear, Purse(GEAR_PRICE, GEAR_PRICE), NEAR_WAY, none, DUNGEON), Part::Gear, Remedy::Buy,
             Reason::Holds, GEAR_PRICE),
          "dungeon: the purse covers the price and the way is near: buy first");
    Check(Is(Strength::Choose(gear, Purse(GEAR_PRICE, GEAR_PRICE), FAR_WAY, none, DUNGEON), Part::Gear, Remedy::Dungeon,
             Reason::Holds, 0),
          "dungeon: the buy's way is beyond its bound: the dungeon");
    Check(Is(Strength::Choose(gear, Purse(0, 1000), NEAR_WAY, none, DUNGEON), Part::Gear, Remedy::Dungeon,
             Reason::Holds, 0) &&
              Is(Strength::Choose(gear, Purse(0, 1000), NEAR_WAY, none, false), Part::Gear, Remedy::Earn, Reason::Holds,
                 1000),
          "dungeon: before earning a short purse; without a dungeon, earn");
    Money noPrice = Purse(0, 0);
    noPrice.gearPrice = 0;
    Check(Is(Strength::Choose(gear, noPrice, NEAR_WAY, none, DUNGEON), Part::Gear, Remedy::Dungeon, Reason::Holds, 0) &&
              Is(Strength::Choose(gear, noPrice, NEAR_WAY, none, false), Part::Gear, Remedy::None, Reason::NoRemedy, 0),
          "dungeon: an unknown gear price still asks for it (no money needed); without, no remedy");
    Check(Is(Strength::Choose(gear, Purse(0, 0), NEAR_WAY, none), Part::Gear, Remedy::Earn, Reason::Holds, 2000),
          "dungeon: no dungeon input (the default) leaves the old choice");

    Parts behind = FineParts();
    behind.gearLag = 6.0f;
    Choice const onlyBehind = Strength::Choose(behind, Purse(0, 0), NEAR_WAY, none, DUNGEON);
    Check(!onlyBehind.part && onlyBehind.remedy == Remedy::None && onlyBehind.reason == Reason::Fine,
          "dungeon: gear only behind: nothing");

    Parts const training = FarTraining(FineParts());
    Check(Is(Strength::Choose(FarGear(training), Purse(TRAIN_COST, 0), NEAR_WAY, none, DUNGEON), Part::Training,
             Remedy::Train, Reason::Holds, TRAIN_COST),
          "dungeon: training far and payable comes first");
    Money trainStuck = Purse(0, 0);
    trainStuck.trainCost = 100000;
    Check(Is(Strength::Choose(FarGear(training), trainStuck, NEAR_WAY, none, DUNGEON), Part::Gear, Remedy::Dungeon,
             Reason::Holds, 0),
          "dungeon: training with no remedy that holds: the dungeon for gear");
    Check(Is(Strength::Choose(FarRiding(gear), Purse(0, 0), NEAR_WAY, none, DUNGEON), Part::Gear, Remedy::Dungeon,
             Reason::Holds, 0),
          "dungeon: gear and riding far: gear first");
    Check(Is(Strength::Choose(training, Purse(1000, 1000), NEAR_WAY, none, DUNGEON), Part::Training, Remedy::Earn,
             Reason::Holds, 500),
          "dungeon: training far only: the input changes nothing");

    Memory const remembered = Strength::Remember(none, asked, gear);
    Choice const held = Strength::Choose(gear, Purse(0, 0), NEAR_WAY, remembered, DUNGEON);
    Check(held.part && *held.part == Part::Gear && held.remedy == Remedy::None && held.reason == Reason::NotAgain,
          "dungeon: after a request the same inputs choose nothing, reason not_again");
    Parts grown = gear;
    grown.gearLag = GEAR_FAR_LAG + 1.0f;
    Check(Is(Strength::Choose(grown, Purse(0, 0), NEAR_WAY, remembered, DUNGEON), Part::Gear, Remedy::Dungeon,
             Reason::Holds, 0),
          "dungeon: chosen again once the gear lag grew by a level");
    Check(Is(Strength::Choose(gear, Purse(GEAR_PRICE, GEAR_PRICE), NEAR_WAY, remembered, DUNGEON), Part::Gear,
             Remedy::None, Reason::NotAgain, 0),
          "dungeon: a remembered request is not undone by a full purse (lag only)");
    Parts fine = gear;
    fine.gearLag = 2.0f;
    Check(!Strength::Forget(remembered, fine)[static_cast<std::size_t>(Part::Gear)].kept,
          "dungeon: gear reading fine clears the memory of the request");
}

void CheckChoiceRiding()
{
    Memory const none{};
    Parts const parts = FarRiding(FineParts());
    Check(Is(Strength::Choose(parts, Purse(RIDE_COST, 0), FAR_WAY, none), Part::Riding, Remedy::Ride, Reason::Holds,
             RIDE_COST),
          "riding payable from the money held: the visit, whatever the auction house's way");
    Choice const small = Strength::Choose(parts, Purse(RIDE_COST - 5000, 0), NEAR_WAY, none);
    Check(Is(small, Part::Riding, Remedy::Earn, Reason::Holds, 5000) && Near(small.minutes, 50.0f) &&
              Near(small.bound, Strength::RIDE_BOUND_MINUTES),
          "riding short by a small sum: earn it (50 of 60 minutes, beyond gear's 30)");
    Check(Is(Strength::Choose(parts, Purse(RIDE_COST - 6000, 0), NEAR_WAY, none), Part::Riding, Remedy::Earn,
             Reason::Holds, 6000),
          "riding: earning in exactly its bound holds");
    Check(Is(Strength::Choose(parts, Purse(RIDE_COST - 6001, 0), NEAR_WAY, none), Part::Riding, Remedy::None,
             Reason::Bound, 6001),
          "riding short by a large sum: quests on");
}

void CheckChoiceNoPrice()
{
    Memory const none{};
    Money noPrice = Purse(100000, 100000);
    noPrice.gearPrice = 0;
    Check(Is(Strength::Choose(FarGear(FineParts()), noPrice, NEAR_WAY, none), Part::Gear, Remedy::None,
             Reason::NoRemedy, 0),
          "gear without a known price: no remedy");
    noPrice.trainCost = 0;
    Check(Is(Strength::Choose(FarTraining(FineParts()), noPrice, NEAR_WAY, none), Part::Training, Remedy::None,
             Reason::NoRemedy, 0),
          "training without a known price: no remedy");
    Money noEarnings = Purse(0, 0);
    noEarnings.earnRate = 0.0f;
    Check(Is(Strength::Choose(FarTraining(FineParts()), noEarnings, NEAR_WAY, none), Part::Training, Remedy::None,
             Reason::NoRemedy, TRAIN_COST),
          "training short with no earnings: no remedy");
    noEarnings.held = TRAIN_COST;
    Check(Is(Strength::Choose(FarTraining(FineParts()), noEarnings, NEAR_WAY, none), Part::Training, Remedy::Train,
             Reason::Holds, TRAIN_COST),
          "training payable with no earnings: the trainer");
}

void CheckChoiceOrder()
{
    Memory const none{};
    Money const rich = Purse(100000, 100000);
    Parts const all = FarRiding(FarGear(FarTraining(FineParts())));
    Check(Is(Strength::Choose(all, rich, NEAR_WAY, none), Part::Training, Remedy::Train, Reason::Holds, TRAIN_COST),
          "all three far behind: training first");
    Parts const gearRiding = FarRiding(FarGear(FineParts()));
    Check(Is(Strength::Choose(gearRiding, rich, NEAR_WAY, none), Part::Gear, Remedy::Buy, Reason::Holds, GEAR_PRICE),
          "gear and riding far behind: gear before riding");
    Check(Is(Strength::Choose(gearRiding, rich, FAR_WAY, none), Part::Riding, Remedy::Ride, Reason::Holds, RIDE_COST),
          "gear's remedy beyond its bound: riding is chosen");
    Money gearOnly = Purse(0, GEAR_PRICE);
    gearOnly.trainCost = 100000;
    Check(Is(Strength::Choose(FarGear(FarTraining(FineParts())), gearOnly, NEAR_WAY, none), Part::Gear, Remedy::Buy,
             Reason::Holds, GEAR_PRICE),
          "training without a remedy that holds does not stop gear");
    Money poor = Purse(0, 0);
    poor.trainCost = 100000;
    poor.gearPrice = 100000;
    Check(Is(Strength::Choose(all, poor, NEAR_WAY, none), Part::Training, Remedy::None, Reason::Bound, 100000),
          "no part's remedy holds: the first far-behind part with its reason");
}

void CheckChoiceNotAgain()
{
    Memory const none{};
    struct EndCase
    {
        char const* name;
        Parts parts;
        Parts grown;
        Money money;
        Remedy remedy;
    };
    Parts const training = FarTraining(FineParts());
    Parts trainingGrown = training;
    trainingGrown.trainLag = 1;
    Parts const gear = FarGear(FineParts());
    Parts gearGrown = gear;
    gearGrown.gearLag = GEAR_FAR_LAG + 1.0f;
    Parts const riding = FarRiding(FineParts());
    Parts ridingGrown = riding;
    ridingGrown.level = CHOICE_LEVEL + 1;
    for (EndCase const& c : {EndCase{"trainer", training, trainingGrown, Purse(TRAIN_COST, 0), Remedy::Train},
                             EndCase{"riding visit", riding, ridingGrown, Purse(RIDE_COST, 0), Remedy::Ride},
                             EndCase{"buy trip", gear, gearGrown, Purse(GEAR_PRICE, GEAR_PRICE), Remedy::Buy},
                             EndCase{"training earning", training, trainingGrown, Purse(1000, 1000), Remedy::Earn},
                             EndCase{"gear earning", gear, gearGrown, Purse(1000, 1000), Remedy::Earn},
                             EndCase{"riding earning", riding, ridingGrown, Purse(RIDE_COST - 1000, 0), Remedy::Earn}})
    {
        std::string const name = std::string("not again after the ") + c.name;
        Choice const chosen = Strength::Choose(c.parts, c.money, NEAR_WAY, none);
        Check(chosen.remedy == c.remedy, name + ": the fixture chooses it");
        Memory const memory = Strength::Remember(none, chosen, c.parts);
        Choice const again = Strength::Choose(c.parts, c.money, NEAR_WAY, memory);
        Check(again.part && *again.part == *chosen.part && again.remedy == Remedy::None &&
                  again.reason == Reason::NotAgain,
              name + ": the same inputs choose nothing, reason not_again");
        Choice const grown = Strength::Choose(c.grown, c.money, NEAR_WAY, memory);
        Check(grown.part && *grown.part == *chosen.part && grown.remedy == c.remedy && grown.reason == Reason::Holds,
              name + ": chosen again once the lag grew by a level");
    }

    Choice const earn = Strength::Choose(gear, Purse(1000, 1000), NEAR_WAY, none);
    Memory const earned = Strength::Remember(none, earn, gear);
    Check(earned[static_cast<std::size_t>(Part::Gear)].lacked == GEAR_PRICE, "an earning's memory keeps the price");
    Check(Is(Strength::Choose(gear, Purse(1999, 1999), NEAR_WAY, earned), Part::Gear, Remedy::None, Reason::NotAgain,
             GEAR_PRICE),
          "after an earning, a purse still short is not again");
    Check(Is(Strength::Choose(gear, Purse(GEAR_PRICE, GEAR_PRICE), NEAR_WAY, earned), Part::Gear, Remedy::Buy,
             Reason::Holds, GEAR_PRICE),
          "after an earning, the purse covering the price buys at once");
    Check(Is(Strength::Choose(gear, Purse(GEAR_PRICE, 1000), NEAR_WAY, earned), Part::Gear, Remedy::None,
             Reason::NotAgain, GEAR_PRICE),
          "after a gear earning, money held but kept does not cover");
    Parts gearHalf = gear;
    gearHalf.gearLag = GEAR_FAR_LAG + 0.5f;
    Check(Strength::Choose(gearHalf, Purse(1000, 1000), NEAR_WAY, earned).reason == Reason::NotAgain,
          "a lag grown by less than a level is still not again");

    Choice const buy = Strength::Choose(gear, Purse(GEAR_PRICE, GEAR_PRICE), NEAR_WAY, none);
    Memory const bought = Strength::Remember(none, buy, gear);
    Check(Strength::Choose(gear, Purse(100000, 100000), NEAR_WAY, bought).reason == Reason::NotAgain,
          "after a buy trip, a fuller purse is not enough: only a grown lag");

    Parts const both = FarGear(training);
    Choice const train = Strength::Choose(both, Purse(TRAIN_COST, GEAR_PRICE), NEAR_WAY, none);
    Memory const trained = Strength::Remember(none, train, both);
    Check(Is(Strength::Choose(both, Purse(TRAIN_COST, GEAR_PRICE), NEAR_WAY, trained), Part::Gear, Remedy::Buy,
             Reason::Holds, GEAR_PRICE),
          "a part not again does not stop the next one");
    Memory const twice =
        Strength::Remember(trained, Strength::Choose(both, Purse(TRAIN_COST, GEAR_PRICE), NEAR_WAY, trained), both);
    Check(Is(Strength::Choose(both, Purse(TRAIN_COST, GEAR_PRICE), NEAR_WAY, twice), Part::Training, Remedy::None,
             Reason::NotAgain, 0),
          "the memory is per part: both remembered, nothing chosen, the first part named");

    Memory const after = Strength::Remember(none, Strength::Choose(FineParts(), Purse(0, 0), NEAR_WAY, none), gear);
    bool unchanged = true;
    for (Strength::PartMemory const& kept : after)
        if (kept.kept)
            unchanged = false;
    Check(unchanged, "a choice of nothing leaves no memory");
}

void CheckChoiceForget()
{
    Parts const gear = FarGear(FineParts());
    Memory const memory =
        Strength::Remember(Memory{}, Strength::Choose(gear, Purse(GEAR_PRICE, GEAR_PRICE), NEAR_WAY, Memory{}), gear);
    std::size_t const index = static_cast<std::size_t>(Part::Gear);
    Parts behind = gear;
    behind.gearLag = 6.0f;
    Check(Strength::Forget(memory, behind)[index].kept, "a part that reads behind keeps its memory");
    Parts fine = gear;
    fine.gearLag = 2.0f;
    Memory const forgotten = Strength::Forget(memory, fine);
    Check(!forgotten[index].kept, "a part that reads fine loses its memory");
    Check(Is(Strength::Choose(gear, Purse(GEAR_PRICE, GEAR_PRICE), NEAR_WAY, forgotten), Part::Gear, Remedy::Buy,
             Reason::Holds, GEAR_PRICE),
          "far behind again after a fine reading: chosen at once");
}

void CheckChoiceWords()
{
    Check(Strength::RemedyWord(Remedy::None) == "none" && Strength::RemedyWord(Remedy::Train) == "train" &&
              Strength::RemedyWord(Remedy::Ride) == "ride" && Strength::RemedyWord(Remedy::Buy) == "buy" &&
              Strength::RemedyWord(Remedy::Earn) == "earn" && Strength::RemedyWord(Remedy::Dungeon) == "dungeon",
          "remedy words");
    Check(Strength::ReasonWord(Reason::Holds) == "holds" && Strength::ReasonWord(Reason::Fine) == "fine" &&
              Strength::ReasonWord(Reason::NoRemedy) == "no_remedy" && Strength::ReasonWord(Reason::Bound) == "bound" &&
              Strength::ReasonWord(Reason::NotAgain) == "not_again",
          "reason words");
    Check(Strength::PartWord(Part::Gear) == "gear" && Strength::PartWord(Part::Training) == "training" &&
              Strength::PartWord(Part::Riding) == "riding",
          "part words");
    Check(Strength::LevelWord(Strength::PartLevel::Fine) == "fine" &&
              Strength::LevelWord(Strength::PartLevel::Behind) == "behind" &&
              Strength::LevelWord(Strength::PartLevel::FarBehind) == "far",
          "level words");
}

void CheckChoiceInvariants()
{
    std::uint32_t seed = 54321u;
    bool farOnly = true;
    bool bounded = true;
    bool notAgain = true;
    bool dungeonGearOnly = true;
    bool buyFirst = true;
    bool flagOffOld = true;
    bool dungeonNeedsFar = true;
    bool dungeonNotAgain = true;
    std::uint32_t dungeonChoices = 0;
    for (std::uint32_t round = 0; round < RANDOM_ROUNDS; ++round)
    {
        Parts parts;
        parts.level = 1 + Next(seed) % Strength::CAP_LEVEL;
        parts.gearLag = static_cast<float>(Next(seed) % 160) / 10.0f;
        parts.trainWaiting = Next(seed) % 6;
        parts.trainLag = Next(seed) % 4;
        parts.rideRankLevel = Next(seed) % 2 ? 20 + Next(seed) % 60 : 0;
        Money money;
        money.held = Next(seed) % 60000;
        money.spendable = money.held - Next(seed) % (money.held + 1);
        money.trainCost = Next(seed) % 4000;
        money.rideCost = Next(seed) % 60000;
        money.gearPrice = Next(seed) % 6000;
        money.earnRate = static_cast<float>(Next(seed) % 300);
        float const way = static_cast<float>(Next(seed) % 60);

        Memory const none{};
        Choice const choice = Strength::Choose(parts, money, way, none);
        if (choice.part && Strength::LevelOf(*choice.part, parts) != PartLevel::FarBehind)
            farOnly = false;
        if (!choice.part && choice.reason != Reason::Fine)
            farOnly = false;
        if (choice.remedy != Remedy::None && (choice.minutes > choice.bound || choice.reason != Reason::Holds))
            bounded = false;
        if (choice.remedy == Remedy::Buy && way > Strength::GEAR_BOUND_MINUTES)
            bounded = false;

        Choice const asked = Strength::Choose(parts, money, way, none, true);
        if (asked.remedy == Remedy::Dungeon)
        {
            ++dungeonChoices;
            if (!asked.part || *asked.part != Part::Gear)
                dungeonGearOnly = false;
            bool anyFar = false;
            for (Part const part : Strength::CHOICE_ORDER)
                anyFar = anyFar || Strength::LevelOf(part, parts) == PartLevel::FarBehind;
            if (!anyFar)
                dungeonNeedsFar = false;
            Memory const asking = Strength::Remember(none, asked, parts);
            Choice const repeat = Strength::Choose(parts, money, way, asking, true);
            if (repeat.part == asked.part && repeat.remedy != Remedy::None)
                dungeonNotAgain = false;
        }
        if (asked.part && *asked.part == Part::Gear && asked.remedy == Remedy::Earn)
            buyFirst = false;
        if (choice.remedy == Remedy::Buy && (asked.remedy != Remedy::Buy || asked.part != choice.part))
            buyFirst = false;
        if (choice.remedy == Remedy::Dungeon)
            flagOffOld = false;

        if (choice.remedy == Remedy::None)
            continue;

        Memory const memory = Strength::Remember(none, choice, parts);
        Choice const again = Strength::Choose(parts, money, way, memory);
        std::uint32_t const purse = *choice.part == Part::Gear ? money.spendable : money.held;
        std::uint32_t const lacked = memory[static_cast<std::size_t>(*choice.part)].lacked;
        if (again.remedy != Remedy::None && again.part == choice.part && !(lacked && purse >= lacked))
            notAgain = false;
    }
    Check(farOnly, "choice invariant: only a far-behind part is named, and no part means fine");
    Check(bounded, "choice invariant: no named remedy breaks its bound");
    Check(notAgain, "choice invariant: right after Remember the same inputs never name the part again");
    std::cout << "choice invariants with a dungeon: " << RANDOM_ROUNDS << " rounds, " << dungeonChoices
              << " dungeon choices\n";
    Check(dungeonChoices > 0, "choice invariant: the dungeon is chosen in some rounds");
    Check(dungeonGearOnly, "choice invariant: a dungeon is named only for gear");
    Check(buyFirst, "choice invariant: buy stays first, and gear never earns while a dungeon is eligible");
    Check(flagOffOld, "choice invariant: without a dungeon input the old choice (never a dungeon)");
    Check(dungeonNeedsFar, "choice invariant: a dungeon is never named while no part is far behind");
    Check(dungeonNotAgain, "choice invariant: right after Remember a dungeon request is not named again");
}
// The buy trip (SG7, PLAN 3.4): the typical price of a green piece of the bot's band, the lines' order, the
// one-purchase cap off only on the trip, the end's word, and Remember after either end holds the part back at the next
// checkpoint
void CheckBuyTrip()
{
    Check(Strength::MedianPrice({}) == 0, "buy: no price, no median");
    Check(Strength::MedianPrice({30, 10, 20}) == 20, "buy: the median of three is the middle");
    Check(Strength::MedianPrice({40, 10, 30, 20}) == 20, "buy: an even count takes the lower middle");

    std::map<std::uint32_t, AuctionIndex::ItemEntry> items;
    auto const add =
        [&items](std::uint32_t item, std::uint32_t cls, std::uint32_t quality, std::uint32_t level, std::uint32_t price)
    {
        AuctionIndex::ItemEntry& entry = items[item];
        entry.kind = AuctionIndex::KindOf(cls, quality, level, 0);
        entry.typical.unitPrice = price;
    };
    add(1, 4, 2, 21, 3000);   // green armour of the 20s
    add(2, 2, 2, 25, 5000);   // a green weapon of the 20s
    add(3, 4, 2, 27, 9000);   // green armour of the 20s
    add(4, 4, 3, 22, 50000);  // blue: another kind
    add(5, 4, 2, 31, 70000);  // green of the 30s: another band
    add(6, 7, 2, 22, 100);    // trade goods: no gear
    add(7, 4, 2, 23, 0);      // no typical price
    Check(Strength::TypicalGearPrice(items, 22) == 5000, "buy: the median of the band's green weapons and armour");
    Check(Strength::TypicalGearPrice(items, 35) == 70000, "buy: another band, its own pieces");
    Check(Strength::TypicalGearPrice(items, 45) == 0, "buy: a band the market does not know has no price");

    std::vector<std::size_t> const order = Strength::BehindFirst({2.0f, 0.0f, 9.5f, 2.0f, -1.0f, 4.0f});
    Check(order == std::vector<std::size_t>{2, 5, 0, 3}, "buy: the slots behind, the worst first, equal lags in order");
    Check(Strength::BehindFirst({0.0f, -3.0f}).empty(), "buy: no slot behind, no line");

    Check(Strength::GearCapped(true, false) && !Strength::GearCapped(false, false),
          "buy: any other visit keeps one gear purchase (WG.10)");
    Check(!Strength::GearCapped(true, true), "buy: the strength trip buys on after a purchase");

    Check(Strength::BuyEndOf(true, 2) == Strength::BuyEnd::Bought &&
              Strength::BuyEndWord(Strength::BuyEnd::Bought) == "bought",
          "buy: the gear step reached with purchases ends bought");
    Check(Strength::BuyEndOf(true, 0) == Strength::BuyEnd::NoOffer &&
              Strength::BuyEndWord(Strength::BuyEnd::NoOffer) == "no_offer",
          "buy: the gear step reached without one ends no_offer");
    Check(Strength::BuyEndOf(false, 0) == Strength::BuyEnd::Ended &&
              Strength::BuyEndWord(Strength::BuyEnd::Ended) == "ended",
          "buy: a trip that never reached the gear step ends ended");

    // Price and way to the choice, and the memory after the trip, whichever way it ended
    Parts parts;
    parts.level = 22;
    parts.gearLag = 10.0f;
    Money money;
    money.held = money.spendable = 20000;
    money.gearPrice = Strength::TypicalGearPrice(items, 22);
    Choice const buy = Strength::Choose(parts, money, 4.0f, Memory{});
    Choice const far = Strength::Choose(parts, money, 45.0f, Memory{});
    Money none = money;
    none.gearPrice = Strength::TypicalGearPrice(items, 45);
    Choice const unknown = Strength::Choose(parts, none, 4.0f, Memory{});
    Check(buy.remedy == Strength::Remedy::Buy && buy.sum == 5000 && Near(buy.minutes, 4.0f),
          "buy: a price the purse covers and a way within the bound choose the trip");
    Check(far.remedy == Strength::Remedy::None && far.reason == Strength::Reason::Bound,
          "buy: a way beyond 30 minutes is bound");
    Check(unknown.remedy != Strength::Remedy::Buy && unknown.reason != Strength::Reason::Holds,
          "buy: no market price, no trip");
    Memory const after = Strength::Remember(Memory{}, buy, parts);
    Choice const again = Strength::Choose(parts, money, 4.0f, Strength::Forget(after, parts));
    Parts grown = parts;
    grown.gearLag = 11.0f;
    Choice const grownAgain = Strength::Choose(grown, money, 4.0f, Strength::Forget(after, grown));
    Check(again.reason == Strength::Reason::NotAgain && grownAgain.remedy == Strength::Remedy::Buy,
          "buy: after bought or no_offer the part is not chosen again until its lag grew by a level");
}

// One chest piece of the holy paladin case
struct Chest
{
    std::uint32_t subclass = 0;  // 0: none
    float score = 0.0f;
};

// The item usage's armour answer, restated: whether `held` takes the slot of `worn`. ItemUsageValue::BeatsWornScore
// with the default EquipUpgradeThreshold 1.1
bool Takes(std::uint32_t playerClass, bool holy, std::uint32_t level, Chest const& held, Chest const& worn)
{
    constexpr float THRESHOLD = 1.1f;
    bool const servingMail = worn.subclass == Strength::ARMOR_MAIL && worn.score > 0.0f;
    bool const fits =
        held.score > 0.0f && (held.subclass == Strength::ArmorSubclassOf(playerClass, level) ||
                              Strength::LighterArmorFits(playerClass, holy, level, held.subclass, servingMail));
    if (!fits)
        return false;
    return !worn.subclass || held.score > std::max(worn.score, 0.0f) * THRESHOLD ||
           Strength::MailReplacesLighter(playerClass, holy, level, held.subclass, held.score, worn.subclass);
}

// The equip passes: every piece that takes the slot is judged against what is worn before the pass and put on from the
// lowest score up, until a pass changes nothing
Chest Dress(std::uint32_t playerClass, bool holy, std::uint32_t level, std::vector<Chest> held, Chest worn = {})
{
    std::sort(held.begin(), held.end(), [](Chest const& a, Chest const& b) { return a.score < b.score; });
    for (std::size_t pass = 0; pass <= held.size(); ++pass)
    {
        Chest const before = worn;
        for (Chest const& piece : held)
            if (Takes(playerClass, holy, level, piece, before))
                worn = piece;
    }
    return worn;
}

// A holy paladin below 40 wears leather or cloth while it has no mail that serves it (EF.3)
void CheckLighterArmor()
{
    constexpr std::uint32_t PALADIN = Strength::CLASS_PALADIN;
    Chest const badMail{Strength::ARMOR_MAIL, -2.52f};
    Chest const leather{Strength::ARMOR_LEATHER, 8.07f};  // item 6709
    Chest const cloth{Strength::ARMOR_CLOTH, 3.33f};      // item 6264
    Chest const mail{Strength::ARMOR_MAIL, 1.0f};
    Chest const plate{Strength::ARMOR_PLATE, 20.0f};

    Chest const first = Dress(PALADIN, true, 20, {badMail, leather, cloth});
    Check(first.subclass == Strength::ARMOR_LEATHER, "no serving mail: the leather is worn");
    Check(Dress(PALADIN, true, 20, {badMail, leather, cloth, mail}, first).subclass == Strength::ARMOR_MAIL,
          "serving mail replaces the better scored leather");
    Check(Dress(PALADIN, true, 20, {leather, cloth}, mail).subclass == Strength::ARMOR_MAIL,
          "no lighter piece replaces worn serving mail");
    Check(Dress(PALADIN, true, 20, {leather}, badMail).subclass == Strength::ARMOR_LEATHER,
          "leather replaces worn mail that does not serve");
    Check(Dress(PALADIN, true, 40, {leather, cloth, plate}).subclass == Strength::ARMOR_PLATE &&
              !Dress(PALADIN, true, 40, {leather, cloth, mail}).subclass,
          "at 40 plate only");
    Check(Dress(PALADIN, false, 20, {badMail, leather, cloth, mail}).subclass == Strength::ARMOR_MAIL &&
              !Dress(PALADIN, false, 20, {leather, cloth}).subclass,
          "another paladin spec wears mail only");
    Check(!Dress(Strength::CLASS_WARRIOR, true, 20, {leather, cloth}).subclass,
          "another class keeps its one armour kind");
}
}  // namespace

int main()
{
    CheckReference();
    CheckLevelTwelve();
    CheckEmptySlot();
    CheckTwoHander();
    CheckRewardFit();
    CheckLighterArmor();
    CheckFarAbove();
    CheckClasses();
    CheckGrades();
    CheckInvariants();
    CheckChoiceFine();
    CheckChoiceTraining();
    CheckChoiceGear();
    CheckChoiceDungeon();
    CheckChoiceRiding();
    CheckChoiceNoPrice();
    CheckChoiceOrder();
    CheckChoiceNotAgain();
    CheckChoiceForget();
    CheckChoiceWords();
    CheckChoiceInvariants();
    CheckBuyTrip();

    std::cout << "\nstrength: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
