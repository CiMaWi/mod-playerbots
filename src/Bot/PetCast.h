/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PETCAST_H
#define PLAYERBOTS_PETCAST_H

#include "Define.h"

class Player;

// CF.90: a spell the bot's pet has is the pet's cast, one predicate read by CastSpell, CanCastSpell and the reaction
// engine (a pet is out and has the spell). Its own header, not PlayerbotAI.h, so the predicate costs no rebuild of
// every file that includes the bot's AI
bool PetCasts(Player const* bot, uint32 spellId);

#endif
