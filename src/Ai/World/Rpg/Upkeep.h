/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UPKEEP_H
#define _PLAYERBOT_UPKEEP_H

#include "Define.h"
#include "UpkeepRules.h"

class Player;
class PlayerbotAI;

namespace Upkeep
{
// Whether the bot gets the free handout of this kind (UpkeepRules.h: only when the bot is not persistent; every
// kind is honest since WU40, the kind names the handout at its site)
bool Granted(Player* bot, UpkeepKind kind);
// The same with BotKind::IsPersistentBot(bot) already known, for a site that hands out several kinds
bool Granted(Player* bot, UpkeepKind kind, bool persistentBot);
// The kind's honesty row (Honesty<word>) for a handout that ran
void Note(Player* bot, UpkeepKind kind, char const* source, uint32 id = 0, int64 amount = 0);
// The food cheat (Playerbots.BotCheats "food"): eating and drinking without an item, for every bot granted Food
bool FoodCheat(PlayerbotAI* botAI);
// SickLeavesLoot (UpkeepRules.h) of the bot now: the status first, so a healthy bot at work pays one compare
bool LeavesLoot(PlayerbotAI* botAI);
// The equipped ammo while the bot still holds some of it, else 0: the core never clears PLAYER_AMMO_ID when the
// quiver runs empty, and keeps the arrows selected when a gun replaces a bow (0 then too)
uint32 EquippedAmmoId(Player const* bot);

// Runs the handouts of one kind when the bot is granted it and writes the kind's row once
template <typename... Handouts>
bool HandOut(Player* bot, UpkeepKind kind, bool persistentBot, char const* source, Handouts&&... handouts)
{
    if (!Granted(bot, kind, persistentBot))
        return false;

    (handouts(), ...);
    Note(bot, kind, source);
    return true;
}
}  // namespace Upkeep

#endif
