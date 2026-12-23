/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_PETCAST_H
#define PLAYERBOTS_PETCAST_H

#include "Define.h"

class Pet;
class Player;
class SpellInfo;
class Unit;

// CF.90: a spell the bot's pet has is the pet's cast, one predicate read by CastSpell, CanCastSpell and the reaction
// engine (a pet is out and has the spell). Its own header, not PlayerbotAI.h, so the predicate costs no rebuild of
// every file that includes the bot's AI
bool PetCasts(Player const* bot, uint32 spellId);

// The ranks the bot presses on the pet bar (Spell Lock, Devour Magic); the other pet spells are an autocast toggle
bool PetBarSpell(uint32 spellId);

// The core's pet action's check from where the pet stands: castable where the action casts (OK, or not in front,
// for the action turns the pet). Defined in PlayerbotAICastCheck.cpp
bool PetPressable(Pet* pet, SpellInfo const* spellInfo, Unit* target);

// A press the pet's global cooldown alone refuses (KC.41: its own autocast holds it, a felhunter's Shadow Bite at every
// global cooldown), the spell ready and the target in range and sight: the press waits for that cooldown as the core's
// pending pet cast. Defined in PlayerbotAICastCheck.cpp
bool PetWaitsForGlobalCooldown(Pet* pet, SpellInfo const* spellInfo, Unit* target);

#endif
