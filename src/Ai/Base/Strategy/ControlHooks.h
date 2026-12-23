/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CONTROLHOOKS_H
#define PLAYERBOTS_CONTROLHOOKS_H

class Unit;

// cc.ownBreaks: the bot's (or its pet's) damage hit an enemy in a breakable CC of its team (the harness counts it)
void CcCountOwnBreak(Unit* attacker, Unit* victim);

// The DR memory's feed (unit hooks: a CC aura landing on and leaving a player or a player's pet), registered by
// Playerbots.cpp; with harness (PvpTestHooksOn) also the damage hooks of the own-break count
void AddCcTacticScripts(bool harness);

#endif
