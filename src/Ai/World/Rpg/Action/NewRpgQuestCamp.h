/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGQUESTCAMP_H
#define PLAYERBOTS_NEWRPGQUESTCAMP_H

#include <optional>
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
// DoQuest::traced's attack bit (NewRpgQuestAttack.cpp; ClearTarget clears it per hold); the walk's bits are
// NewRpgQuestExec.cpp's
inline constexpr uint8 TRACED_ATTACK = 1;

void AskBotsSeen(PlayerbotAI* botAI, Player* bot, Player* tapper, QuestGroupBoard::Trigger cause, uint32& lookMs);
// Planner-3 PV7: the spawn trigger, from a bot waiting at its empty node for a known respawn: the nearest bot within
// SPAWN_YARDS that waits there for a kind its order seeks too is asked (cause spawn)
inline constexpr float SPAWN_YARDS = 40.0f;
void SpawnTrigger(PlayerbotAI* botAI, Player* bot, Planner::QuestOrderRun const& run, uint32& lookMs);
// Groups-guilds WS17f (WS.49): a look of an arrived order at its group's held stop asks the group's spot
// (QuestGroupBoard::ReadSpot) and keeps its candidates to it (QuestFieldExec::SpotAnswer); none: no group stop, the
// look works as any other. The member that set the spot writes it (`QuestGroup spot`, `quest_exec spot`)
// The wait place of a member whose look reads its group's spot: the spot itself (no spawn of its own to move on from)
inline constexpr uint32 GROUP_SPOT_PLACE = 0xFFFFFFFF;

std::optional<Planner::QuestFieldExec::SpotChoice> AskSpot(Player* bot, Planner::QuestOrderRun& run,
                                                           std::vector<Planner::QuestFieldExec::Candidate>& candidates,
                                                           uint32 questId);
// The spot moved to a take of the member's (SpotWord::Move): the board's move and its rows
void MoveSpot(Player* bot, Planner::QuestOrderRun const& run, float x, float y, float z, uint32 questId);
}  // namespace NewRpgInternal

#endif
