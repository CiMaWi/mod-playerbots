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
// slot. Usage: strength-selftest. Exit code 1 on a failed check.
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>

#include "StrengthRules.h"

using Strength::Gear;
using Strength::GearLagResult;
using Strength::Part;
using Strength::PartLevel;
using Strength::Parts;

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
    for (std::uint32_t level = 1; level <= Strength::MAX_LEVEL; ++level)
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
        if (Strength::GearLag(Naked(Strength::MAX_LEVEL, playerClass)).slots[Strength::SLOT_RANGED].counts)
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
        if (Strength::CountsFrom(Strength::SLOT_SHIRT, playerClass) <= Strength::MAX_LEVEL ||
            Strength::CountsFrom(Strength::SLOT_TABARD, playerClass) <= Strength::MAX_LEVEL)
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
        Gear gear = Naked(1 + Next(seed) % Strength::MAX_LEVEL, CLASSES[Next(seed) % CLASSES.size()]);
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
}  // namespace

int main()
{
    CheckReference();
    CheckLevelTwelve();
    CheckEmptySlot();
    CheckTwoHander();
    CheckFarAbove();
    CheckClasses();
    CheckGrades();
    CheckInvariants();

    std::cout << "\nstrength: " << passed << " passed, " << failed << " failed\n";
    return failed ? 1 : 0;
}
