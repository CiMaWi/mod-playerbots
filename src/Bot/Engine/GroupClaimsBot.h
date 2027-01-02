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

// A control on its way to a unit that no press names (a trap shot at a place): the owner's claim until it lands
void WriteControl(PlayerbotAI* owner, Unit const* unit, uint32 spellId, uint32 landsMs);

// Whether the bot sees a live claim on the key among its group's other bots on its map (never makes a store)
bool SeenKey(PlayerbotAI* botAI, Key const& key);

// The generic reader: the spell of a seen live claim of a kind on a unit, 0 for none
uint32 SeenOnUnit(PlayerbotAI* botAI, Kind kind, Unit const* unit);

// Whether the bot sees another bot's live Dispel claim on the unit whose spell removes the type (CF.281 (1)): by the
// spell, since a claim is keyed by its first dispel effect's type and a Cleanse removes three
bool SeenDispel(PlayerbotAI* botAI, Unit const* unit, uint32 dispelType);

// Whether the tool, cast by source, stops the unit's running cast (I-FP9)
bool StopsCast(SpellInfo const* tool, Unit* unit, Unit const* source);

// The cast a tool takes among the attackers in its range (CF.125 (4)); nullptr for none
Unit* PickCast(PlayerbotAI* botAI, uint32 toolId);

// A tool's effects at a unit; one lands where it reaches the unit itself and the unit is not immune to it or to the
// spell (the press's reading, shared with the crowd-control hold). The fourth is the core's extra interrupt
Effects ToolEffects(SpellInfo const* tool, Unit* unit, Unit const* caster);

// The hold's `immune` test (CF.140 (1)): one of the tool's control effects aimed at the unit (an aura of the stun,
// fear, confuse, charm or root types) lands; a tool with none aimed at it (a trap) passes, the cast test decides
bool ControlLands(SpellInfo const* tool, Unit* unit, Unit const* caster);

// A spell that lays a trap (an effect that summons a gameobject of the trap type, CF.169 (2)): the spell its trap
// casts and the trap's reach round where it lies (half its activation diameter); {} for any other spell
struct Trap
{
    SpellInfo const* spell = nullptr;
    float reach = 0.0f;
};
Trap TrapSpellOf(SpellInfo const* spell);

// The cast heals: by an effect of its own, or by a periodic trigger of a heal (Penance, Tranquility, Divine Hymn)
bool IsHeal(SpellInfo const* spell);

// Damage breaks what the spell puts on a unit (CF.141 (2)): ControlRules::ControlBreaks read on the spell's effects and
// aura interrupt flags, the core's break-by-damage test on the spell instead of the aura; a spell that lays a trap by
// the spell its trap casts (TrapSpellOf)
bool BreaksByDamage(SpellInfo const* spell);

// A hold the core ends by a damage cap (Hex; ControlRules::CappedHold, KC.74), read on the spell
bool CappedHold(SpellInfo const* spell);

// What a relieve tool puts on its unit (CF.151 (2)), read on the spell's effects: a stun, a root, a slow (decreased
// speed) aura, aimed or not
struct ReliefEffects
{
    bool stuns = false;
    bool roots = false;
    bool slows = false;
};
ReliefEffects ReliefOf(SpellInfo const* tool);

// Relieve's `immune` test (CF.152 (1)): one of the tool's stun, root or slow effects aimed at the unit lands; a tool
// with none aimed at it passes, the cast test decides
bool ReliefLands(SpellInfo const* tool, Unit* unit, Unit const* caster);

// The seen live Control claims of the group's other bots on a unit (CF.141 (4)): claimed (any control, the skill miss
// included) and whether one of them damage breaks. Gathered once per bot and world update at the first ask, then
// looked up; alone nothing is read
struct ControlSeen
{
    bool claimed = false;
    bool breaks = false;
};
ControlSeen SeenControl(PlayerbotAI* botAI, Unit const* unit);

// Whether the spell silences, and whether the bot sees another bot's live claim of such a spell on the unit
bool Silences(SpellInfo const* spell);
bool SeenSilence(PlayerbotAI* botAI, Unit const* unit);
}  // namespace GroupClaims

#endif
