/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGQUESTCAMP_H
#define PLAYERBOTS_NEWRPGQUESTCAMP_H

#include <vector>

#include "Common.h"
#include "QuestFieldExec.h"
#include "QuestGroupBoard.h"

class Creature;
class Player;
class PlayerbotAI;

// The quest executor's camp groups: what NewRpgQuestExec.cpp calls of NewRpgQuestCamp.cpp, and the seek's two bounds
// both use
namespace NewRpgInternal
{
inline constexpr uint32 QUEST_SCAN_MS = Planner::QuestFieldExec::SCAN_MS;  // a seek at most this often
inline constexpr float QUEST_SCAN_YARDS = 150.0f;                          // and at most this far (and within sight)

void CampTrigger(PlayerbotAI* botAI, Player* bot, Creature* creature, QuestGroupBoard::Trigger cause, uint32& lookMs);
std::vector<Planner::QuestFieldExec::Mate> PartyMates(Player* bot, Planner::QuestOrder const& order, float range);
}  // namespace NewRpgInternal

#endif
