/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_QUESTSHARE_H
#define _PLAYERBOT_QUESTSHARE_H

#include <vector>

#include "Define.h"

class Player;
class Quest;

// The game's quest share between group members (groups and guilds WS13d; dungeons WD27 shares a party's dungeon
// quests before its set-out). World thread only
namespace QuestShare
{
// Why a member of the sharer's group on its map does not take the quest (the core's push checks in their order, the
// game's take check split by the part that fails); null when the push offers it to the member
char const* ShareRefusal(Player* member, Quest const* quest);
// The holder shares the quest with its group as a player does; each bot offered it accepts by its own check. Rows
// `decision:share given|taken|refused`; named: the member whose plan named the share (0: none). Answers the members on
// the holder's map (guids)
std::vector<uint64> GiveShare(Player* holder, uint32 questId, uint64 named);
}  // namespace QuestShare

#endif
