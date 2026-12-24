/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOT_NEWRPGSOUGHTTARGET_H
#define PLAYERBOT_NEWRPGSOUGHTTARGET_H

#include <cstddef>
#include <functional>
#include <vector>

#include "Define.h"
#include "ObjectGuid.h"

class Creature;
class Player;
class Unit;
struct NewRpgInfo;

// The sought-target attack of questing's executor (WT35a), shared with the gather status's creature stops
// (professions WR20c, family rule 16): the nearest open creature of an entry list, and the target an executor holds,
// which "new rpg attack quest target" attacks
namespace SoughtTarget
{
// A creature open to the bot's attack: alive in the world, not tapped by another (its kill would bring nothing) and
// not friendly
bool Open(Player* bot, Creature* creature);

// Whether what a quest's act or use turned on the bot is a foe: hostile, or one that no player could attack until a
// script opened it
bool Turned(Player* bot, Unit const* unit);

// The nearest creature of the entries within range of the bot that `valid` accepts; candidates: how many of the
// entries the search found. Null: none
Creature* Nearest(Player* bot, std::vector<uint32> const& entries, float range,
                  std::function<bool(Creature*)> const& valid, std::size_t& candidates);

// Questing-2 QS16a: as Nearest, and of the valid ones the nearest that `take` accepts, asked nearest first (a costly
// check, such as awareness's judgement, is asked only of those that would otherwise win)
Creature* Nearest(Player* bot, std::vector<uint32> const& entries, float range,
                  std::function<bool(Creature*)> const& valid, std::function<bool(Creature*)> const& take,
                  std::size_t& candidates);

// The creature the bot's running status holds as its target (the quest status's, the gather status's); empty: none
ObjectGuid Held(NewRpgInfo const& info);

// Questing-2 QS28: whether the quest status holds this creature and its attack may still start the fight: no call yet,
// or the first call less than ENGAGE_MS ago. The combat engine keeps such a critter as its target (AttackersValue):
// a player's attack puts no one in combat until it lands. O(1)
constexpr uint32 ENGAGE_MS = 20000;
bool Engaging(NewRpgInfo const& info, ObjectGuid guid);
}  // namespace SoughtTarget

#endif
