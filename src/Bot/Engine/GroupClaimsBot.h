/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPCLAIMSBOT_H
#define _PLAYERBOT_GROUPCLAIMSBOT_H

#include "Define.h"
#include "GroupClaims.h"

class PlayerbotAI;
class Spell;
class SpellInfo;
class Unit;

// The group's claims in the game (combat-foundation CF15b, CF.125): the press point's writer, the reader over the
// group's bot members on the bot's map, and a tool's one pick of the casts around it. The rules are GroupClaims.h's.
namespace GroupClaims
{
// The running cast's identity in its claim key, the same for every reader on the map: the core's Spell object, which
// lives as long as the cast (a start computed as now minus the elapsed time differs between readers by an update)
uint32 CastIdentity(Spell const* cast);

// A press of a spell at a unit, read before the press runs (it may stop the cast it claims). A spell that claims
// nothing, or no unit (an area), reads as unit 0
Press ReadPress(Unit const* caster, SpellInfo const* info, Unit* target);

// A press that started: its claim into the owner's store (a pet's press into its owner's), made at the first claim
void Write(PlayerbotAI* owner, Press const& press, uint32 spellId, uint32 castMs);

// Whether the bot sees a live claim on the key among its group's other bots on its map (never makes a store)
bool SeenKey(PlayerbotAI* botAI, Key const& key);

// The generic reader: the spell of a seen live claim of a kind on a unit, 0 for none
uint32 SeenOnUnit(PlayerbotAI* botAI, Kind kind, Unit const* unit);

// The cast a tool takes among the attackers in its range (CF.125 (4)); nullptr for none
Unit* PickCast(PlayerbotAI* botAI, uint32 toolId);

// Whether the tool stops the unit's running cast (I-FP9) and the bot sees no Interrupt claim on it: the pick's two
// tests without its choice, for the Interrupt tactic's own path where the tactic is on (CF.129)
bool StopsUnclaimed(PlayerbotAI* botAI, uint32 toolId, Unit* unit);
}  // namespace GroupClaims

#endif
