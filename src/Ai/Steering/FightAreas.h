/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTAREAS_H
#define _PLAYERBOT_FIGHTAREAS_H

#include <cstddef>

#include "FightAreaRules.h"

class Multiplier;
class Player;
class PlayerbotAI;

// FP6's game side (CF19a; CF.115, CF.116): the harmful areas near a bot in a fight, and whether the combat engine lets
// the layer step out of them. On the bot's map thread; the fight step calls them (Steering.cpp)
namespace FightAreas
{
// Within FightAreaRules::SEARCH_YARDS: ground areas (dynamic objects of a caster not friendly to the bot whose spell
// harms periodically), traps ("nearest trap with damage": a trap that stays after it fires) and trigger creatures
// ("possible triggers": an unselectable unit whose periodic trigger strikes). A spell on AoeAvoidSpellWhitelist is left
// out; the radius cap is FightAreaRules::Merge's. Enemies that harm those around them are EnemyHarms::Find's. Returns
// the hits written to out
std::size_t FindAreas(PlayerbotAI* botAI, Player* bot, FightAreaRules::Hit* out, std::size_t outMax);

// CF.115: the combat engine's multipliers asked about the context's "avoid aoe" action, by the engine's own test (a
// value of 0 or less vetoes). No combat engine or no such action: allowed. A veto names its multiplier in vetoedBy
bool DangerAllowed(PlayerbotAI* botAI, Multiplier** vetoedBy);
}  // namespace FightAreas

#endif
