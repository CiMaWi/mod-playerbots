/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CRAFTRECORD_H
#define _PLAYERBOT_CRAFTRECORD_H

#include "CraftRules.h"
#include "Define.h"

class Player;
class PlayerbotAI;

namespace Recipes
{
struct Recipe;
}

// Planner PN9: a craft's failed-attempt record read from the bot (CraftRules::FailedCraft). The craft visit
// (CraftVisit.cpp) writes it at a visit's end and its queue reads it before it offers a craft again.
namespace BankMail
{
// The state a craft's failed-attempt record compares: the skill, the inputs held and the free slots (bags_full only;
// the visit's end sets bagsFull). recipe: the
// recipe's index row, null for a processing cast of source (or a spell the index lacks). Bag reads: the bot's own map
// thread inside its AI update, or the world thread between the map updates
CraftRules::FailedCraft CraftStateOf(Player* bot, uint32 spell, uint32 source, Recipes::Recipe const* recipe);

// The craft's record stands: its last visit made nothing for the station's or the core's own answer, and the bot's
// state is the one it ended at. A few comparisons while the bot has no record (the errand trigger's path)
bool RecordRefuses(PlayerbotAI* botAI, Player* bot, uint32 spell, uint32 source, Recipes::Recipe const* recipe);
}  // namespace BankMail

#endif
