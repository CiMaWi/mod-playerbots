/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMMANDSHARED_H
#define PLAYERBOTS_COMMANDSHARED_H

// What the `playerbots` command scripts share; only they include this header

#include "ChatCommandTags.h"
#include "Define.h"

class ChatHandler;
class PlayerbotAI;

// Sends its own error so the core does not append its generic help text.
PlayerbotAI* GetOnlineBotAI(ChatHandler* handler, Acore::ChatCommands::PlayerIdentifier const& target);

// `playerbots do <id> <command>`: the command's answer lines carry the id, the last line is `#<id> end ok|error`
bool HandleDoCommand(ChatHandler* handler, uint32 id, Acore::ChatCommands::Tail command);

void AddPlayerbotsAccountCommandscript();
void AddPlayerbotsAwCommandscript();
void AddPlayerbotsBridgeCommandscript();
void AddPlayerbotsEncounterCommandscript();
void AddPlayerbotsFightCommandscript();
void AddPlayerbotsGuildCommandscript();
void AddPlayerbotsLabCommandscript();
void AddPlayerbotsRouteCommandscript();
void AddPlayerbotsVisitCommandscript();

#endif
