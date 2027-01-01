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
// Groups-guilds WS19f (WS.74): the sight trigger at a field order's scan that holds nothing, at most every
// Playerbots.QuestGroup.SightSeconds (`lookMs`, its own stamp); PerfMonitor row `planner qgroup sight`
void SightLook(PlayerbotAI* botAI, Player* bot, uint32& lookMs);
// Planner-3 PV7: the spawn trigger, from a bot waiting at its empty node for a known respawn: the nearest bot within
// SPAWN_YARDS that waits there for a kind its order seeks too is asked (cause spawn)
inline constexpr float SPAWN_YARDS = 40.0f;
void SpawnTrigger(PlayerbotAI* botAI, Player* bot, Planner::QuestOrderRun const& run, uint32& lookMs);
// Groups-guilds WS17f (WS.49): a look of an arrived order at its group's held stop asks the group's spot
// (QuestGroupBoard::ReadSpot) and keeps its candidates to it (QuestFieldExec::SpotAnswer); none: no group stop, or no
// field order at a node's point (WS19a: QuestFieldExec::HasPoint), and the look works as any other. The member that
// set the spot writes it (`QuestGroup spot`, `quest_exec spot`)
// The wait place of a member whose look reads its group's spot: the spot itself (no spawn of its own to move on from)
inline constexpr uint32 GROUP_SPOT_PLACE = 0xFFFFFFFF;

// WS19a (WS.71): `moveOn`, the look's own ask (not a second ask after its judgement): a look with nothing at all at
// the group's idle spot asks the spot to move on (QuestGroupBoard::MoveSpotOn): Next or Wait
std::optional<Planner::QuestFieldExec::SpotChoice> AskSpot(Player* bot, Planner::QuestOrderRun& run,
                                                           std::vector<Planner::QuestFieldExec::Candidate>& candidates,
                                                           uint32 questId, bool moveOn = false);
// The spot moved to a take of the member's (SpotWord::Move): the board's move and its rows
void MoveSpot(Player* bot, Planner::QuestOrderRun const& run, float x, float y, float z, uint32 questId);
}  // namespace NewRpgInternal

namespace Planner
{
// Groups-guilds WS19a (WS.71), defined in PlannerOrders.cpp beside ListedNodes (its own header is widely included):
// the member's place of its order's held stop, read on its map thread at an empty look at the group's idle spot (not
// per tick): the nodes of its open needs of the order's field quests (ListedNodes) on its map within PLACE_YARDS of
// the order's point, at their travel graph points
std::vector<QuestFieldExec::PlaceNode> StopPlace(Player* bot, QuestOrderRun const& run);
// Planner-10 PK1, beside it: the nodes of `open` (QuestGroupBoard::PublishPlace) the member's look saw empty, nearest
// first (QuestFieldExec::EmptiedByLook; `at`: the spot's node), each once. Each until the soonest return of
// its quests' spawns there (SpawnsReturn) plus QuestAside's margin, else the look time (getMSTime's clock)
std::vector<QuestFieldExec::EmptyNote> EmptyInSight(Player* bot, QuestOrderRun const& run, uint32 at,
                                                    std::vector<QuestFieldExec::PlaceNode> const& open);
// The same nodes in the member's own memory (GoalApply::NoteSeenEmpty), which its group's plan joins; nothing for an
// order that is not its route's. Asks no plan: the order's own empty report does (NodeSeenEmpty)
void RememberEmpty(PlayerbotAI* botAI, QuestOrder const& order, uint32 at,
                   std::vector<QuestFieldExec::EmptyNote> const& seen);
}  // namespace Planner

#endif
