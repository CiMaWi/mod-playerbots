/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DEATHKNIGHTSTARTRULES_H
#define _PLAYERBOT_DEATHKNIGHTSTARTRULES_H

#include <array>
#include <cstdint>
#include <vector>

// Global progression GP48: what a player's Death Knight holds after its start zone, for a Death Knight bot made as a
// player's character (GP14): the chain's quests, their gear, and where it stands. From the world DB's quests of zone
// -372 (class mask 32, read 2026-12-08); the spells, reputation and talent points come from the core's own quest data
// (Player::learnQuestRewardedSpells, RewardReputation, the rewarded quests at login). Engine-free: the selftest reads
// it (tests/dk-start-selftest.cpp).
namespace DeathKnightStartRules
{
// The start zone's map (MAP_EBON_HOLD)
constexpr uint32_t EbonHoldMap = 609;

// The chain every Death Knight completes, without its race's and its faction's quest (44 of 46). Left out: 12625 and
// 12626 (no quest giver; 12626 disabled) and the repeatable 12718 (no talent point, only a consumable). The race quest
// comes after 12738 and the faction quest after 13166; the order does not matter here
constexpr std::array<uint32_t, 44> CommonQuests = {
    12593, 12619, 12636, 12641, 12657, 12670, 12678, 12679, 12680, 12687, 12697, 12698, 12700, 12701, 12706,
    12711, 12714, 12715, 12716, 12717, 12719, 12720, 12722, 12723, 12724, 12725, 12727, 12733, 12738, 12751,
    12754, 12755, 12756, 12757, 12778, 12779, 12800, 12801, 12842, 12848, 12849, 12850, 13165, 13166};

// The chain's race quests by race (quest_template.AllowableRaces is the race's bit), and its last quest by faction
struct RaceStart
{
    uint8_t race;
    uint32_t quest;
    uint32_t capitalZone;  // the race's capital (AreaTable zone)
};
constexpr std::array<RaceStart, 10> Races = {{
    {1, 12742, 1519},   // human: Stormwind City
    {2, 12748, 1637},   // orc: Orgrimmar
    {3, 12744, 1537},   // dwarf: Ironforge
    {4, 12743, 1657},   // night elf: Darnassus
    {5, 12750, 1497},   // undead: Undercity
    {6, 12739, 1638},   // tauren: Thunder Bluff
    {7, 12745, 1537},   // gnome: Ironforge
    {8, 12749, 1637},   // troll: Orgrimmar
    {10, 12747, 3487},  // blood elf: Silvermoon City
    {11, 12746, 3557},  // draenei: The Exodar
}};
constexpr uint32_t AllianceQuest = 13188;
constexpr uint32_t HordeQuest = 13189;
// The faction's capital, where a race without an inn of its own capital goes
constexpr uint32_t AllianceCapitalZone = 1519;
constexpr uint32_t HordeCapitalZone = 1637;

inline RaceStart const* RaceStartOf(uint8_t race)
{
    for (RaceStart const& start : Races)
        if (start.race == race)
            return &start;
    return nullptr;
}

constexpr uint32_t FactionQuest(bool alliance) { return alliance ? AllianceQuest : HordeQuest; }

// The Light of Dawn puts a Death Knight in Ebon Hold's battle phase (spell_area 58354, phase 256) until its faction's
// quest is rewarded: there the hold's flight master and trainers of the normal phase do not exist for it
constexpr uint32_t LightOfDawnQuest = 12801;
// What the chain holds after it, in the chain's order: whoever is given that quest is given these too
constexpr std::array<uint32_t, 3> QuestsAfterLightOfDawn(bool alliance)
{
    return {13165, 13166, FactionQuest(alliance)};
}

// The grant and the bind wait for the planner index (the capital's inns) only while its build can still finish
constexpr bool WaitsForIndex(bool ready, bool failed) { return !ready && !failed; }

// A teleport out of Ebon Hold can succeed and its transfer still be aborted: after this many the creation gives up
constexpr uint32_t MaxTeleports = 5;

// What a pass does once the start is given; all but Teleport end the creation
enum class WayOut : uint8_t
{
    Outside,         // the bot has left Ebon Hold
    NoInn,           // bound in Ebon Hold: no capital inn, or the index build failed
    TeleportsSpent,  // still in Ebon Hold after MaxTeleports
    Teleport,        // to its bind; the next pass looks again
};

constexpr WayOut NextWayOut(bool inEbonHold, bool boundInEbonHold, uint32_t teleports)
{
    if (!inEbonHold)
        return WayOut::Outside;
    if (boundInEbonHold)
        return WayOut::NoInn;
    return teleports < MaxTeleports ? WayOut::Teleport : WayOut::TeleportsSpent;
}

// The quests a Death Knight of this race and faction has completed at the chain's end, the faction's quest last (the
// grant's guard: it is rewarded only once everything else is); empty for a race without a Death Knight
inline std::vector<uint32_t> ChainQuests(uint8_t race, bool alliance)
{
    std::vector<uint32_t> quests;
    RaceStart const* start = RaceStartOf(race);
    if (!start)
        return quests;
    quests.assign(CommonQuests.begin(), CommonQuests.end());
    quests.push_back(start->quest);
    quests.push_back(FactionQuest(alliance));
    return quests;
}

// Equipment slots (Player.h EquipmentSlots)
constexpr uint8_t SlotHead = 0;
constexpr uint8_t SlotNeck = 1;
constexpr uint8_t SlotShoulders = 2;
constexpr uint8_t SlotChest = 4;
constexpr uint8_t SlotWaist = 5;
constexpr uint8_t SlotLegs = 6;
constexpr uint8_t SlotFeet = 7;
constexpr uint8_t SlotWrists = 8;
constexpr uint8_t SlotHands = 9;
constexpr uint8_t SlotFinger1 = 10;
constexpr uint8_t SlotFinger2 = 11;
constexpr uint8_t SlotTrinket1 = 12;
constexpr uint8_t SlotTrinket2 = 13;
constexpr uint8_t SlotBack = 14;
constexpr uint8_t SlotMainHand = 15;
constexpr uint8_t SlotRanged = 17;  // the sigil's relic slot

// What the chain's rewards put in one equipment slot: one item, or the quest's choice of up to three
struct Gear
{
    uint8_t slot;
    std::array<uint32_t, 3> options;  // 0 = none
};
constexpr std::array<Gear, 16> Worn = {{
    {SlotHead, {38661, 0, 0}},          // 12779
    {SlotNeck, {38662, 0, 0}},          // 12657
    {SlotShoulders, {38663, 0, 0}},     // 12757
    {SlotChest, {38665, 0, 0}},         // 12727
    {SlotWaist, {38668, 0, 0}},         // 12716
    {SlotLegs, {38669, 0, 0}},          // 12706
    {SlotFeet, {38670, 0, 0}},          // 12722
    {SlotWrists, {38666, 0, 0}},        // 12701
    {SlotHands, {38667, 0, 0}},         // 12724
    {SlotFinger1, {38671, 0, 0}},       // 12678
    {SlotFinger2, {38672, 0, 0}},       // 12720
    {SlotTrinket1, {38674, 0, 0}},      // 12698
    {SlotTrinket2, {38675, 0, 0}},      // 12751
    {SlotBack, {39320, 38664, 39322}},  // 12679's choice
    {SlotMainHand, {38632, 38633, 0}},  // 12801's choice: the chain's best weapon
    {SlotRanged, {39208, 0, 0}},        // 12687
}};
// The chain's other kept rewards, carried in the bags: the first runeblade (12619, a two-hander the choice replaces)
// and the third trinket (12733)
constexpr std::array<uint32_t, 2> Carried = {38707, 40483};

// The number of options a gear row offers
inline uint32_t OptionCount(Gear const& gear)
{
    uint32_t count = 0;
    for (uint32_t item : gear.options)
        count += item != 0;
    return count;
}
}  // namespace DeathKnightStartRules

#endif
