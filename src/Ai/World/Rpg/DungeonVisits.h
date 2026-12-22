/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_DUNGEONVISITS_H
#define _PLAYERBOT_DUNGEONVISITS_H

#include <cstdint>

class Player;

// The dungeons each bot has finished (dungeons WD5d; table playerbots_bot_dungeon, one row per bot and catalogue id).
// The world thread loads the rows at startup and notes a finished run in memory and as an asynchronous insert; the
// joiner's offer worth reads it on planner workers (a first visit is a reason to join). No database call on a map
// thread
namespace DungeonVisits
{
// World thread, at startup before any bot logs in: one query; registers the store's forget (BotStores)
void Load();

// World thread: the bot finished the dungeon (a run's `end done`); a new pair is written once, asynchronously
void Note(Player* bot, std::uint32_t dungeon);

// Any thread: whether the bot (characters.guid) has finished the dungeon (catalogue id)
bool Finished(std::uint32_t guid, std::uint32_t dungeon);
}  // namespace DungeonVisits

#endif
