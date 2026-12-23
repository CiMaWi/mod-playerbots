/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_PVPKEEP_H
#define _PLAYERBOT_PVPKEEP_H

#include <cstdint>
#include <optional>

#include "PvpKeepRules.h"

class ObjectGuid;
class PlayerbotAI;

// The store of what a persistent bot keeps of world PvP (WP60; rules in PvpKeepRules.h, table playerbots_bot_pvp,
// BotRowStore). The live copy is in the bot's AI (BotEnthusiasm). Only the world thread writes the store, from the
// live copy; no database call runs on a map thread
namespace WorldPvp
{
// World thread, at startup before any bot logs in: one query; registers the store's forget (BotStores)
void LoadKept();

// Any thread: what the bot had at its last save; none for a bot that is not persistent
std::optional<PvpKeep::Kept> FindKept(PlayerbotAI* botAI);

// The bot's map thread or the world thread: a one-off edit, a kill or the end of an engagement changed what the bot
// keeps. The save runs on the world thread and takes the state the bot has then
void SaveKept(PlayerbotAI* botAI);

// World thread: a login takes the stored value now, so all its time in play counts; a logout (a clean shutdown too)
// saves the last state
void OnKeptLogin(PlayerbotAI* botAI);
void OnKeptLogout(PlayerbotAI* botAI);

// The bot's map thread or the world thread: whether this player, or its pet, killed the bot in the last four hours of
// the server's clock. O(1)
bool KilledBy(PlayerbotAI* botAI, ObjectGuid player);

// FightEnthusiasm.cpp, for the store. KeptNow: the live state, settled; none before the first use of the enthusiasm.
// StartEnthusiasm: makes the enthusiasm now, from the store when it has the bot
std::optional<PvpKeep::Kept> KeptNow(PlayerbotAI* botAI);
void StartEnthusiasm(PlayerbotAI* botAI);
}  // namespace WorldPvp

#endif
