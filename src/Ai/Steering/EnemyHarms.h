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

// The game side of EnemyHarmRules (AZ9): the enemy creatures near a bot that harm those around them, by a running aura
// or by their death. A pulse is read from the auras the creature bears now; a death from its kind's SmartAI script. A
// death cast of a C++ script is in no data and is not known here
namespace EnemyHarms
{
// Which creature kinds strike around themselves when they die: a cast on themselves or around them in the script's
// death event, the events it links to, and the spell hit event that cast sets off. Per-spawn scripts, casts of
// a summoned helper and timed lists (a dead creature runs none) are not read. Written once before any map runs, read
// only afterwards. After the scripts and spells are loaded
void LoadDeathStrikes();

// The harms of the bot's possible targets within EnemyHarmRules::NEAR_YARDS of their edge. A creature a player
// controls is left out, as is a spell on AoeAvoidSpellWhitelist. On the bot's map thread
void Find(PlayerbotAI* botAI, Player* bot, EnemyHarmRules::Harms& harms);

// Between two searches, at every step: where each enemy stands and how long it still lives; a dead or gone one leaves
void Refresh(PlayerbotAI* botAI, EnemyHarmRules::Harms& harms);
}  // namespace EnemyHarms

#endif
