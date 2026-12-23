/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_AMMOFIT_H
#define _PLAYERBOT_AMMOFIT_H

#include "Define.h"

class Player;
struct ItemTemplate;

// The ammunition a ranged weapon fires. The core keeps the selected ammunition when another weapon goes on, so a bot
// that changes from a bow to a gun holds arrows it cannot fire: every shot fails until fitting ammunition is selected
namespace AmmoFit
{
// The projectile subclass the weapon fires (arrows, bullets); 0 for a weapon that uses none (thrown, wand, melee)
uint32 KindOf(ItemTemplate const* weapon);
// The selected ammunition is of the weapon's kind and some of it is left; true for a weapon that uses none
bool Selected(Player const* bot, ItemTemplate const* weapon);
// The carried ammunition of the kind that does the most damage and that the bot can use, 0 for none (a bag scan)
uint32 Carried(Player* bot, uint32 kind);

// The bot could fire the weapon: it uses no ammunition, the bot carries some, or the bot is handed it for free
bool CanFire(Player* bot, ItemTemplate const* weapon);
// A hunter keeps the ranged weapon it wears instead of this one: it can fire the worn one but not the other. Every
// other class wears a ranged weapon for its stats
bool Disarms(Player* bot, ItemTemplate const* weapon);

// World thread, after the ranged weapon changed: selects fitting ammunition from the bags; a bot that is handed its
// ammunition gets a stock when it carries none
void Fit(Player* bot);
}  // namespace AmmoFit

#endif
