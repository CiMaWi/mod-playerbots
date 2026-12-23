/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CASTPAYNOW_H
#define PLAYERBOTS_CASTPAYNOW_H

class Player;
class SpellInfo;

// The cast gate's cost test (CastPayRules.h: power, runes, reagents, ammunition) for the bot's own spell without its
// notes or refusal: the bot can pay for it now. Its own header, not PlayerbotAI.h; defined in PlayerbotAICastCheck.cpp
bool CanPayNow(Player* bot, SpellInfo const* spellInfo);

#endif
