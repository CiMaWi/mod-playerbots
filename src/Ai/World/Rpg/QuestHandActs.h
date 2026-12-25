/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTHANDACTS_H
#define _PLAYERBOT_QUESTHANDACTS_H

#include <cstdint>
#include <vector>

#include "QuestActRules.h"

// Questing-coverage: the acts whose credit the core's C++ or a chain of scripts gives, so that no fact of the gather
// ties them to the quest. A row wins over a gathered act
namespace Planner
{
struct HandAct
{
    ActRow row{};
    std::uint32_t menu{0};  // the talk's page and option, 0: no option to pick
    std::uint32_t option{0};
};

namespace HandActs
{
inline HandAct Fight(std::uint32_t quest, std::uint32_t goal, std::vector<std::uint32_t> entries)
{
    HandAct act;
    act.row.questId = quest;
    act.row.goal = goal;
    act.row.act.how = ActHow::Fight;
    act.row.act.entries = std::move(entries);
    return act;
}

inline HandAct AtTrigger(std::uint32_t quest, std::uint32_t goal, std::uint32_t trigger)
{
    HandAct act;
    act.row.questId = quest;
    act.row.goal = goal;
    act.row.act.how = ActHow::Trigger;
    act.row.places.push_back({.trigger = trigger});
    return act;
}

inline HandAct AtCreature(std::uint32_t quest, std::uint32_t goal, ActHow how, std::uint32_t creature)
{
    HandAct act;
    act.row.questId = quest;
    act.row.goal = goal;
    act.row.act.how = how;
    act.row.creature = creature;
    return act;
}

inline HandAct Click(std::uint32_t quest, std::uint32_t goal, std::vector<std::uint32_t> objects)
{
    HandAct act = Fight(quest, goal, std::move(objects));
    act.row.act.how = ActHow::Click;
    return act;
}

inline HandAct WithFoes(HandAct act, std::vector<std::uint32_t> foes)
{
    act.row.act.foes = std::move(foes);
    return act;
}

inline HandAct WithTalk(HandAct act, std::uint32_t menu, std::uint32_t option)
{
    act.menu = menu;
    act.option = option;
    return act;
}

// A talk whose option begins a scene that ends in the credit, or turns the foes on the bot; holdMs: how long that takes
inline HandAct TalkTo(std::uint32_t quest, std::uint32_t goal, std::uint32_t creature, std::uint32_t menu,
                      std::uint32_t option, std::uint32_t holdMs, std::vector<std::uint32_t> foes = {})
{
    HandAct act = WithFoes(WithTalk(AtCreature(quest, goal, ActHow::Talk, creature), menu, option), std::move(foes));
    act.row.act.holdMs = holdMs;
    return act;
}

// A manaforge's shutdown: the console's talk with its crystal, then two minutes of technicians who would stop it
// (`goal`: the quest's kill credit, 0: its event)
inline HandAct Manaforge(std::uint32_t quest, std::uint32_t goal, std::uint32_t console, std::uint32_t menu)
{
    constexpr std::int32_t FIRST_ITEM_SLOT = 4;  // POI_FIRST_ITEM: the crystal is the quest's own item
    constexpr std::uint32_t NPC_TECHNICIAN = 20218;
    HandAct act = WithFoes(WithTalk(Click(quest, goal, {console}), menu, 0), {NPC_TECHNICIAN});
    act.row.act.holdMs = 150 * 1000;
    act.row.needs = FIRST_ITEM_SLOT;
    return act;
}

// Taking the quest turns its giver on the bot; settleMs: from the fight's end to the credit
inline HandAct BeatGiver(std::uint32_t quest, std::uint32_t giver, std::uint32_t settleMs)
{
    HandAct act = AtCreature(quest, 0, ActHow::Beat, giver);
    act.row.act.holdMs = settleMs;
    return act;
}

inline std::vector<HandAct> Rows()
{
    constexpr std::uint32_t TEXT_EMOTE_SALUTE = 78;
    std::vector<HandAct> rows;
    // The Missing Diplomat: the private beaten down, then the archmage's scene
    rows.push_back(BeatGiver(1324, 4966, 60 * 1000));
    // The Shattered Salute: the salute answered (npc_shenthul), six seconds after the take at the earliest
    rows.push_back(AtCreature(2460, 0, ActHow::Emote, 3401));
    rows.back().row.act.emote = TEXT_EMOTE_SALUTE;
    rows.back().row.act.holdMs = 4000;
    // The Second Trial: the harbinger clicked, its four champions fought
    rows.push_back(WithFoes(Click(9686, 0, {182052}), {17809, 17810, 17811, 17812}));
    // A Visit With The Ancestors: near each of four markers (npc_creditmarker_visit_with_ancestors)
    for (std::uint32_t marker = 18840; marker <= 18843; ++marker)
        rows.push_back(AtCreature(10085, marker, ActHow::Near, marker));
    // The guard's death frees its prisoner, who gives the credit
    rows.push_back(Fight(12253, 27359, {27370}));
    // The victim's death frees, once in a while, the warrior asked for
    rows.push_back(Fight(10873, 22459, {22355}));
    // The walk up to the grave brings two foes out, the second one's death counts
    rows.push_back(WithFoes(AtCreature(14016, 0, ActHow::Near, 34735), {35127, 35116}));
    rows.push_back(Click(12274, 27445, {188713}));
    for (bool const event : {false, true})
    {
        for (std::uint32_t const quest : {10299u, 10329u})
            rows.push_back(Manaforge(quest, event ? 0 : 20209, 183770, 8036));
        for (std::uint32_t const quest : {10321u, 10330u})
            rows.push_back(Manaforge(quest, event ? 0 : 20417, 183956, 8113));
        for (std::uint32_t const quest : {10322u, 10338u})
            rows.push_back(Manaforge(quest, event ? 0 : 20418, 184311, 8115));
        for (std::uint32_t const quest : {10323u, 10365u})
            rows.push_back(Manaforge(quest, event ? 0 : 20440, 184312, 8116));
    }
    // Talks whose credit comes at the end of a scene
    rows.push_back(TalkTo(9437, 17119, 17119, 7371, 0, 90 * 1000));
    rows.push_back(TalkTo(10201, 19606, 19606, 7999, 0, 45 * 1000));
    rows.push_back(TalkTo(11126, 23602, 23602, 8762, 0, 25 * 1000, {23602}));
    rows.push_back(TalkTo(11133, 4979, 4979, 8851, 0, 30 * 1000));
    rows.push_back(TalkTo(12140, 26810, 26810, 9462, 0, 90 * 1000));
    // One creature's options for several quests with the same credit: the option of this quest
    rows.push_back(TalkTo(24555, 36715, 27990, 10199, 1, 150 * 1000));
    rows.push_back(TalkTo(13232, 31312, 31304, 10040, 1, 10 * 1000));
    // The margrave calls the foe out: a scene, then the fight
    rows.push_back(TalkTo(13235, 30698, 31306, 10060, 0, 120 * 1000, {30698}));
    // The suspects, seen through with the quest's item, attack after the talk and count as kills (npc_hidden_cultist)
    rows.push_back(TalkTo(11794, 25827, 25827, 9217, 0, 30 * 1000, {25827}));
    rows.push_back(TalkTo(11794, 25828, 25828, 9219, 0, 30 * 1000, {25828}));
    rows.push_back(TalkTo(11794, 25248, 25248, 9218, 0, 30 * 1000, {25248}));
    // Prisoners who answer a talk with a fight
    rows.push_back(TalkTo(12245, 27376, 27376, 9507, 0, 30 * 1000, {27376}));
    rows.push_back(TalkTo(12245, 27378, 27378, 9508, 0, 30 * 1000, {27378}));
    rows.push_back(TalkTo(12245, 27379, 27379, 9509, 0, 30 * 1000, {27379}));
    rows.push_back(TalkTo(12245, 27381, 27381, 9510, 0, 30 * 1000, {27381}));
    // A test flight begins with the talk
    rows.push_back(TalkTo(10557, 0, 21461, 8304, 0, 60 * 1000));
    rows.push_back(TalkTo(10710, 0, 21461, 8454, 0, 60 * 1000));
    rows.push_back(TalkTo(10711, 0, 21461, 8304, 2, 60 * 1000));
    return rows;
}
}  // namespace HandActs
}  // namespace Planner

#endif
