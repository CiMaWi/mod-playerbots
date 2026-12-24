/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBANKSTORE_H
#define _PLAYERBOT_GUILDBANKSTORE_H

#include <vector>

#include "Define.h"
#include "GuildBankRules.h"

class Player;

// What each bot took out of its guild's bank (guilds WGU2b): the marks of the units it must not sell and the stacks of
// the day, as GuildBankRules::Ledger. One row per bot in playerbots_bot_guild_bank, loaded at startup, written
// asynchronously. A read is possible from any thread. A change comes from the thread that updates the bot: its map's,
// or the world thread between the map updates. It counts at once, so a sale in the same tick already sees the mark.
namespace GuildBankStore
{
// Startup, world thread: one query; registers its forget
void Load();

std::vector<GuildBankRules::Mark> Marks(uint32 guid);
uint32 Marked(uint32 guid, uint32 entry);
// The stacks taken since the core's last guild reset
uint32 TakenToday(uint32 guid);
// The core's next guild reset, unix seconds: the members' withdrawals of the day begin again
uint32 DayEnds();

// After the slots showed the move, in the same step: one stack (or a part of it) came into the bags. One went back
void NoteTaken(Player* bot, uint32 entry, uint32 units);
void NoteReturned(Player* bot, uint32 entry, uint32 units);
// The marks fall to what the bot still has in its bags, worn, in its bank and in its mail. Does nothing for a bot out
// of the world: only its load brings all of these
void Shrink(Player* bot);

// The units of the item in the bags; a worn piece is not in them
uint32 InBags(Player const* bot, uint32 entry);
// Of them, the units the bot may sell, give away or break down: neither marked nor held for a guild order
uint32 FreeInBags(Player const* bot, uint32 entry);
}  // namespace GuildBankStore

#endif
