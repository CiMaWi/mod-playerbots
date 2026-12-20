/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_LOADOUTBUY_H
#define _PLAYERBOT_LOADOUTBUY_H

#include <cstdint>
#include <vector>

#include "LoadoutBuyPick.h"

class Player;

// Loadouts WLO6a: the PvP item a bot buys next (LoadoutRules::PickBuys over the PvP gear catalogue), read from the game
// once and kept per bot, so the needs (map threads) never score the catalogue. No trip and no purchase here (WLO6b).
namespace Loadout
{
// World thread: the bot's picks now (its PvP set, honor, arena points, gold, rating, reputation; the PvP weights of its
// PvP spec), kept for BuyPickOf. A bot with no PvP set, or none to pay with, has none. Scores only the offers the
// wallet, the level and the rating allow
void RefreshBuyPick(Player* bot);

// Any thread: the picks the last refresh kept (largest gain first), empty before one
std::vector<LoadoutRules::BuyChoice> BuyPickOf(uint32_t guid);
}  // namespace Loadout

#endif
