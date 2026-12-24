/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_CASTWATCH_H
#define PLAYERBOTS_CASTWATCH_H

#include <string>

#include "Define.h"
#include "GroupClaims.h"

class PlayerbotAI;
class Spell;
class SpellInfo;
class Unit;

// The cast bars the bots see begin and end, and the press that goes out on a bar that is gone: the bot had picked the
// cast and could no longer hold its answer back (Reaction.h, Ended). The hooks run on the map thread of the caster,
// which all bots they reach share.
namespace CastWatch
{
// A bar began: a cast with a cast time (when it is prepared) or a channel (when it runs). In a match it wakes every
// hostile bot that sees a player's bar within the reach of a spell, and they remember the cast
void Began(Spell const* spell, Unit const* caster);
// The bar is gone before its time, whatever the reason: the event of each bot that had seen it ends
void Gone(Spell* spell, Unit const* caster);

// The unit whose cast is gone and whose stop by this ready tool still goes out now, unless the bot sees that
// another bot of its group has stopped it; nullptr for none. The bot's own check
Unit* LatePress(PlayerbotAI* botAI, std::string const& toolName);

// GroupClaims::ReadPress, and for a late press the cast it was meant for: the press claims that cast
GroupClaims::Press ReadPress(PlayerbotAI* botAI, Unit const* source, SpellInfo const* tool, Unit* target);
// The press started. One that stops a cast is the bot's answer to every bar of the unit it has seen
void Pressed(PlayerbotAI* botAI, GroupClaims::Press const& press);
}  // namespace CastWatch

#endif
