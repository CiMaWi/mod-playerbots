/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#ifndef PLAYERBOTS_WARTEST_H
#define PLAYERBOTS_WARTEST_H

class ChatHandler;

// Wintergrasp's war on a test server: a war with so many bots on each side, and how it stands (Playerbots.PvpTest)
namespace WarTest
{
bool HandleStartCommand(ChatHandler* handler, char const* args);
// A late hour of the war at once: the first lines before the relic are broken and everyone has the highest rank
bool HandleBreakCommand(ChatHandler* handler, char const* args);
bool HandleStatusCommand(ChatHandler* handler, char const* args);
bool HandleStopCommand(ChatHandler* handler, char const* args);
}  // namespace WarTest

#endif
