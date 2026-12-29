/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ENCOUNTERGATECHECK_H
#define PLAYERBOTS_ENCOUNTERGATECHECK_H

class ChatHandler;

// What the encounter gate installs (living-world pve-development WPE22), for the server's console only: other callers
// run beside the map threads. Both print counts; rows with their encounters only where asked.
namespace EncounterGateCheck
{
// .playerbots encounter check [<strategy>]: every instance strategy built with everything, nothing and each encounter
// of its table opened; with a name also that strategy's rules. It needs one bot online, which it does not change.
bool HandleCheckCommand(ChatHandler* handler, char const* args);
// .playerbots encounter bot <name>: what the bot knows in its instance and what its engines hold of the strategy there
bool HandleBotCommand(ChatHandler* handler, char const* args);
}  // namespace EncounterGateCheck

#endif
