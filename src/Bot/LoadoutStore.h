/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTSTORE_H
#define _PLAYERBOT_LOADOUTSTORE_H

#include <string>
#include <vector>

#include "Define.h"

class Player;

// Loadouts WLO4: a random bot's store of equipped items it took off (playerbots_loadout_store; rules in
// Factory/LoadoutStoreRules.h). A stored item keeps its item_instance row and has no character_inventory row, as a
// mailed item; while the bot is online the store holds it as an Item that is in no container, no world and no update
// queue. The only mover of stored items (R1). World thread only.
namespace LoadoutStore
{
// Startup: every store row, one query; registers the store's forget
void Load();

// The bot's login (the world thread's login block): its stored items from the characters DB, one query when it has
// rows; a row the load rule drops is deleted and logged
void LoadFor(Player* bot);

// The bot's logout: its Items are freed, its rows stay
void OnLogout(Player* bot);

// A bot's delete (BotStores' forget): its Items and rows in memory
void Forget(uint32 guid);

// The worn item of an equipment slot into set 0 of the store: "" when stored, else the refusal
std::string Store(Player* bot, uint8 slot);

// A stored item back onto its empty slot: "" when restored, else the refusal
std::string Restore(Player* bot, uint8 set, uint8 slot);

// The set's stored slots of an online bot, ascending
std::vector<uint8> StoredSlots(Player* bot, uint8 set);

// The rows a bot has in memory (online or not)
uint32 StoredCount(uint32 guid);

// One text per item, the worn ones and the stored ones, of every equipment slot or of one (slot < 0: all):
// `slot=<n> guid=<item> entry=<n> ench=<perm>,<temp> gems=<1>,<2>,<3>,<bonus>,<prismatic> suffix=<n> dur=<n>
// where=worn|stored`
std::vector<std::string> ItemLines(Player* bot, int32 slot);
}  // namespace LoadoutStore

#endif
