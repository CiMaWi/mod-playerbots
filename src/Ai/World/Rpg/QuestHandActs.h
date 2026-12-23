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
    // The walk up to the grave brings two foes out, the second one's death counts
    rows.push_back(WithFoes(AtCreature(14016, 0, ActHow::Near, 34735), {35127, 35116}));
    return rows;
}
}  // namespace HandActs
}  // namespace Planner

#endif
