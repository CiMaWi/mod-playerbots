/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UPKEEPGEAR_H
#define _PLAYERBOT_UPKEEPGEAR_H

#include "Define.h"
#include "UpkeepGearRules.h"

class Item;
class Player;
class StatsWeightCalculator;

// UpkeepGearRules.h read off a bot (VL22). The bot's own map thread, or the world thread: the store changes only on
// the world thread, which waits while maps update
namespace UpkeepGear
{
Bodies BodiesOf(Player* bot);
// The body's piece in the slot, nullptr when it has none
Item* PieceAt(Player* bot, Body body, uint8 slot);
// What the bot has on in the slot when it wears the body
Item* BesideAt(Player* bot, Body body, uint8 slot);
// The equip compare's setup, with the PvP weights for a PvP set
void SetUp(StatsWeightCalculator& calculator, Player* bot, Body body);
}  // namespace UpkeepGear

#endif
