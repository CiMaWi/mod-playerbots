/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_ENEMYHARMS_H
#define _PLAYERBOT_ENEMYHARMS_H

#include "EnemyHarmRules.h"

class Player;
class PlayerbotAI;
class Spell;
class Unit;

// The game side of EnemyHarmRules (AZ9): the enemy creatures near a bot that harm those around them, by a running aura
// or by their death. A pulse is read from the auras the creature bears now, a death from its kind's SmartAI script.
// What only a script's code casts is learned per creature kind when the server first sees it (AZ.11,
// EnemyHarmLearning.h): the first strike of a kind still lands. It is kept until the server stops
namespace EnemyHarms
{
// Which creature kinds strike around themselves when they die: a cast on themselves or around them in the script's
// death event, the events it links to, and the spell hit event that cast sets off. Per-spawn scripts, casts of
// a summoned helper and timed lists (a dead creature runs none) are not read. Once before any map runs, after the
// scripts and spells are loaded
void LoadDeathStrikes();

// Every spell cast, once its effects are done, on the caster's map thread: a creature's strike around itself is kept as
// a pulse when a periodic aura it bears cast it, else until the creature's update ends, for its death. Most casts end
// at a look at the caster and the spell's targets. A pulse whose script does not name its aura is not learned
void OnSpellCast(Spell* spell, Unit* caster);

// Every unit's death, after its scripts heard of it, on its map thread
void OnUnitDeath(Unit* unit, Unit* killer);

// The harms of the bot's possible targets within EnemyHarmRules::NEAR_YARDS of their edge. A creature a player
// controls is left out, as is a spell on AoeAvoidSpellWhitelist. On the bot's map thread
void Find(PlayerbotAI* botAI, Player* bot, EnemyHarmRules::Harms& harms);

// Between two searches, at every step: where each enemy stands, whether it follows the bot, how long it still lives and
// who else fights it; a dead or gone one leaves
void Refresh(PlayerbotAI* botAI, EnemyHarmRules::Harms& harms);
}  // namespace EnemyHarms

#endif
