/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTHANDUSES_H
#define _PLAYERBOT_QUESTHANDUSES_H

#include <cstdint>
#include <vector>

#include "QuestUseRules.h"

// Questing-coverage: the uses whose credit the core's C++ or a chain of scripts gives, so that no fact of the gather
// names the target. A row says where the bot does what (HandUse); the quest index and the executor work it as any other
// use rule. The gather drops a row whose spell, item or target the world does not have. A quest that the gathered facts
// serve (a script's direct credit for the hit, the spell's own credit) needs no row
namespace Planner
{
namespace HandUses
{
constexpr float TOUCH_YARDS = 5.0f;
constexpr float CAST_YARDS = 30.0f;
constexpr std::uint32_t CREDIT_MS = 3000;  // the script answers at once

// Garments of the ...: Lesser Heal (Rank 2), then Power Word: Fortitude (Rank 1) on the wounded guard
// (npc_garments_of_quests)
inline void AddGarments(std::vector<HandUse>& rows, std::uint32_t quest, std::uint32_t guard)
{
    constexpr std::uint32_t SPELL_LESSER_HEAL_R2 = 2052;
    constexpr std::uint32_t SPELL_FORTITUDE_R1 = 1243;
    rows.push_back({quest, guard, 0, SPELL_LESSER_HEAL_R2, UseKind::UnitAlive, {guard}, CAST_YARDS, CREDIT_MS, 0});
    rows.push_back({quest, guard, 0, SPELL_FORTITUDE_R1, UseKind::UnitAlive, {guard}, CAST_YARDS, CREDIT_MS, 1});
}

// All Along the Watchtowers: the torch at each tower's focus; the tower's creature credits a player near the torch
// (npc_andorhal_tower)
inline void AddWatchtowers(std::vector<HandUse>& rows, std::uint32_t quest)
{
    constexpr std::uint32_t ITEM_BEACON_TORCH = 12815;
    constexpr std::uint32_t SPELL_PLACE_TORCH = 17016;
    constexpr std::uint32_t NPC_TOWER_ONE = 10902;
    constexpr std::uint32_t GO_TOWER_ONE_FOCUS = 176094;
    constexpr float FOCUS_YARDS = 10.0f;
    for (std::uint32_t tower = 0; tower < 4; ++tower)
        rows.push_back({quest,
                        NPC_TOWER_ONE + tower,
                        ITEM_BEACON_TORCH,
                        SPELL_PLACE_TORCH,
                        UseKind::Focus,
                        {GO_TOWER_ONE_FOCUS + tower},
                        FOCUS_YARDS,
                        CREDIT_MS,
                        0});
}

// Razaani Light Orbs: the trap or totem set down by an orb draws it in and credits its owner
inline void AddLightOrbs(std::vector<HandUse>& rows, std::uint32_t quest, std::uint32_t item, std::uint32_t spell)
{
    constexpr std::uint32_t NPC_CREDIT = 21929;
    constexpr std::uint32_t NPC_LIGHT_ORB = 20635;
    constexpr std::uint32_t NPC_LIGHT_ORB_MINI = 20771;
    constexpr float DRAW_YARDS = 15.0f;
    constexpr std::uint32_t DRAWN_MS = 12000;
    rows.push_back({quest,
                    NPC_CREDIT,
                    item,
                    spell,
                    UseKind::UnitAlive,
                    {NPC_LIGHT_ORB, NPC_LIGHT_ORB_MINI},
                    DRAW_YARDS,
                    DRAWN_MS,
                    0});
}

inline std::vector<HandUse> Rows()
{
    std::vector<HandUse> rows;
    AddGarments(rows, 5621, 12429);
    AddGarments(rows, 5624, 12423);
    AddGarments(rows, 5625, 12427);
    AddGarments(rows, 5648, 12430);
    AddGarments(rows, 5650, 12428);
    AddWatchtowers(rows, 5097);
    AddWatchtowers(rows, 5098);
    AddLightOrbs(rows, 10674, 30852, 37899);
    AddLightOrbs(rows, 10859, 31668, 38862);

    // Rescue the Survivors!: Gift of the Naaru, one spell per class; the survivor thanks 5 s later
    for (std::uint32_t const gift : {28880u, 59542u, 59543u, 59544u, 59545u, 59547u, 59548u})
        rows.push_back({9283, 16483, 0, gift, UseKind::UnitAlive, {16483}, CAST_YARDS, 7000, 0});
    // Thirst Unending: Arcane Torrent, one spell per power, by a Mana Wyrm
    for (std::uint32_t const torrent : {28730u, 25046u, 50613u})
        rows.push_back({8346, 15468, 0, torrent, UseKind::UnitAlive, {15274}, TOUCH_YARDS, CREDIT_MS, 0});
    // Little Morsels: the core casts the credit spell from the feeding aura's tick (29917 -> 29916)
    for (std::uint32_t const animal : {17113u, 17111u, 17112u})
        rows.push_back({9440, animal, 23659, 29917, UseKind::UnitAlive, {animal}, TOUCH_YARDS, 15000, 0});
    // Prepping the Speech: the listener credits when the played speech ends
    for (std::uint32_t const listener : {1268u, 7955u, 6119u})
        rows.push_back({25283, listener, 52709, 74222, UseKind::UnitAlive, {listener}, 10.0f, 25000, 0});
    // The Taste Test: a sample for each of the three (npc_jungle_punch_target)
    for (std::uint32_t const taster : {27986u, 28047u, 28568u})
        rows.push_back({12645, taster, 38697, 51962, UseKind::UnitAlive, {taster}, 10.0f, 15000, 0});
    // Catching up with Brann: the call itself credits (spell_item_branns_communicator), made by the giver
    rows.push_back({12920, 29579, 40971, 61122, UseKind::UnitAlive, {29651}, 10.0f, CREDIT_MS, 0});
    // Drop It then Rock It!: the planted banner gives the event once it stood its time
    rows.push_back({11429, 0, 34051, 44117, UseKind::Focus, {186863}, 15.0f, 60000, 0});
    return rows;
}
}  // namespace HandUses
}  // namespace Planner

#endif
