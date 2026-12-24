/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GUILDBANKREPORT_H
#define _PLAYERBOT_GUILDBANKREPORT_H

class ChatHandler;

// .playerbots guild bank <guild name>: the facts of the guild bank's rules (GuildBankRules.h) read from the online
// bots of the guild, as record lines, and what would move. Read only: nothing moves
bool HandleGuildBankCommand(ChatHandler* handler, char const* args);

#endif
