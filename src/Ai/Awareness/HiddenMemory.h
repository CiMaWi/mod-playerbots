/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_HIDDENMEMORY_H
#define _PLAYERBOT_HIDDENMEMORY_H

#include <cstdint>
#include <optional>

#include "HiddenRules.h"
#include "HiddenSearchRules.h"

class Aura;
class ObjectGuid;
class Player;
class PlayerbotAI;
class Spell;
class Unit;

// Memory of a hidden enemy (positioning VP10; the plan's INTERFACE.md section 2): the only code that touches the enemy
// for HiddenRules.h, and only through Perceives. The store stays closed: a reader gets it const, without a guid
namespace HiddenMemory
{
struct Store;

// The server shows the enemy to this player. A wall hides nobody here
bool Perceives(Player* bot, Unit* enemy);
// A unit of the picture or of the fight: an enemy that can hide begins the watch (BotWork::Hidden), a sapped member of
// the group is evidence of one that nobody saw
void Meet(PlayerbotAI* botAI, Unit* unit);
// The bot's own map thread, from UpdateAI while BotWork::Hidden is set
void Update(PlayerbotAI* botAI, Player* bot);
// The caster's map thread, before the cast takes effect: a cast that hides, for every bot that sees it
void NoteCast(Player* caster, Spell const* spell);
// The unit's map thread, any aura put on: a Sap on a player is evidence for the bots of its group, in a fight or not
void NoteAura(Unit* unit, Aura const* aura);

// Readers: what the bot knows, never where the enemy is
std::optional<HiddenRules::Recalled> Recall(PlayerbotAI const* botAI, ObjectGuid enemy);
HiddenRules::Memory const* Read(PlayerbotAI const* botAI);  // nullptr without a store
// Ask before any read of a unit in the bot's fight. A creature that no player controls is always Live
HiddenRules::Judged Judge(PlayerbotAI* botAI, Unit* unit);
bool Shown(PlayerbotAI* botAI, Unit* unit);  // Judge answers Live; false for nullptr

// The search for the enemy lost last (HiddenSearchRules.h), and after it the guard, which is Update's alone and casts
// nothing. Both live in the store and run only with TacticId::Search
bool SearchDue(PlayerbotAI const* botAI);  // one pointer test for a bot that remembers nobody
HiddenSearch::Skill SearchSkill(PlayerbotAI* botAI);
void NoteSearch(PlayerbotAI* botAI, HiddenSearch::Order const& order, HiddenSearch::Area const& area, bool channel);
void NoteNoSearch(PlayerbotAI* botAI, HiddenSearch::Answer answer);
// On guard beside its teammate, on the way there, or where it stands because the enemy would go for the bot itself
bool GuardStays(PlayerbotAI* botAI);
}  // namespace HiddenMemory

#endif
