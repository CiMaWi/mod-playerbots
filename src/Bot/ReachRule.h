/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_REACHRULE_H
#define _PLAYERBOT_REACHRULE_H

#include <vector>

class Player;
class PlayerbotAI;
class WorldObject;

// The one "within reach" test for what a bot reads of another object (map chunks MC24, PLAN R5, MC.3): the object
// counts only in the world on the bot's map and, while the bot updates in a chunk task, within the reach
// (ReachCounter::Far, 8 search cells = 533 yd). Off a task (Chunks 0, an instance or battleground, the world thread)
// every object of the bot's map is within reach, as before the chunk pass. Far is only asked inside a task.
namespace ReachRule
{
constexpr bool Decide(bool inWorld, bool sameMap, bool inChunkTask, bool beyond)
{
    return inWorld && sameMap && (!inChunkTask || !beyond);
}

// Whether a unit is an enemy player's (the player or its pet) that the bot does not perceive (stealth, invisibility):
// the bot may use none of its true place. A wall hides nobody here: line of sight is another question
constexpr bool Hidden(bool ofPlayer, bool friendly, bool perceived) { return ofPlayer && !friendly && !perceived; }

// The object as the bot may read it (PlayerbotAI.cpp)
bool InReach(Player const* bot, WorldObject const* object);
// The bot's group members within reach, the bot included; without a group the bot alone
std::vector<Player*> MembersInReach(Player* bot);
// The group leader as PlayerbotAI::GetGroupLeader finds it, at any distance: only for who it is (this bot, a bot, a
// real player, its name), never its state; GetGroupLeader gives it within reach only
Player* GroupLeaderAnyReach(PlayerbotAI* botAI);
}  // namespace ReachRule

#endif
