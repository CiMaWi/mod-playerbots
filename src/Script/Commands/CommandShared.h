/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_COMMANDSHARED_H
#define PLAYERBOTS_COMMANDSHARED_H

// What the `playerbots` command scripts share; only they include this header

#include "ChatCommandTags.h"

class ChatHandler;
class PlayerbotAI;

// Sends its own error so the core does not append its generic help text.
PlayerbotAI* GetOnlineBotAI(ChatHandler* handler, Acore::ChatCommands::PlayerIdentifier const& target);

void AddPlayerbotsAccountCommandscript();
void AddPlayerbotsAwCommandscript();
void AddPlayerbotsBridgeCommandscript();
void AddPlayerbotsLabCommandscript();
void AddPlayerbotsRouteCommandscript();

#endif
