/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPMEMBERS_H
#define _PLAYERBOT_GROUPMEMBERS_H

#include <vector>

#include "Group.h"
#include "ObjectGuid.h"

class Player;

// A bot group's members: made, added and removed here, on the world thread. A removal takes effect at once, its
// GroupLeave row written first, while the bot is still a member. A bot on a map's thread keeps the queued leave
// (PlayerbotAI::LeaveOrDisbandGroup)
namespace GroupMembers
{
// A new group led by `leader`, known to the group manager; null when the core refuses it
Group* Make(Player* leader);
bool Add(Group* group, Player* member, uint8 roles = 0);

// The GroupLeave row of a member, on its map when it is online
void WriteLeave(ObjectGuid member, uint32 groupId, char const* cause);
// Takes `member` out at once (the core disbands a group of two with it). Its row is the caller's
void Remove(Group* group, ObjectGuid member, RemoveMethod method = GROUP_REMOVEMETHOD_DEFAULT);

// `bot` leaves its group: row and removal. Nothing for a self bot or in a battleground. Called on a map's thread
// (the random bot update comes that way too) it queues the leave instead
void Leave(Player* bot, char const* cause, RemoveMethod method = GROUP_REMOVEMETHOD_LEAVE);
// Several members, online or not, leave one group: every row before the first removal, so a disband on the way
// loses none
void LeaveAll(uint32 groupId, std::vector<ObjectGuid> const& members, char const* cause);
}  // namespace GroupMembers

#endif
