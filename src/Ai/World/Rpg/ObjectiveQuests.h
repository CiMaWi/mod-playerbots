/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef _PLAYERBOT_OBJECTIVEQUESTS_H
#define _PLAYERBOT_OBJECTIVEQUESTS_H

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "ObjectiveStateRules.h"
#include "ObjectiveTable.h"
#include "QuestIndex.h"

class Player;
class PlayerbotAI;

// An outdoor PvP area's quests for one bot (outdoor-pvp-objectives WOP15, plan section 3.5). They stay out of the
// free quest list: only a visit for them takes and works them; the quest route hands a complete one in. Map thread
namespace ObjectiveQuests
{
struct Errand
{
    float worth{0.0f};                         // of the quests it holds open and the ones it can take, in quests
    std::optional<Planner::QuestPlace> giver;  // the nearest giver of one it can take, on the area's map
    std::vector<std::uint32_t> quests;         // the ones `worth` counts
};

// `known`: what the bot freshly knows of the area (empty: nothing); an open quest whose points have no work for the
// side is worth nothing. None for a test's bot without quest choices. Asks the core once per quest of the row (at most
// three a side)
Errand Of(PlayerbotAI* botAI, Objectives::AreaRow const& row, std::optional<Objectives::AreaState> const& known);

// A bit per point an open quest of the bot lacks; all bits when it lacks something no single point gives
std::uint8_t Wanted(Player* bot, Objectives::AreaRow const& row);

// Every objective's quest while the bot is on a visit for its area's quests, else none (Take::Facts::objectiveQuests)
std::span<std::uint32_t const> OfVisit(PlayerbotAI* botAI);
}  // namespace ObjectiveQuests

#endif
