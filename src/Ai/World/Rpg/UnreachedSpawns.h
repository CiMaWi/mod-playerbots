/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_UNREACHEDSPAWNS_H
#define _PLAYERBOT_UNREACHEDSPAWNS_H

#include <cstddef>
#include <string_view>

#include "Define.h"

class WorldObject;

// Pathing PA199e (INTERFACE 5): the spawns no bot walks to, playerbots_unreached_spawn (PA199d's build in the hub's
// tools/nav: a spawn on a piece of the mesh no road joins, on no floor, or under water). Read once at startup on the
// world thread, before any bot logs in, into an immutable table published to every thread; nothing writes it later
namespace UnreachedSpawns
{
// One query on the world thread at startup (Playerbots.cpp); a second call keeps the first table
void Load();

// The list's cause word (island, no_floor or water) of the object's spawn, or empty: a creature or game object of the
// world database, listed for the map it stands on. Empty too for a spawn listed for water where the map's water boxes
// hold it: a bot dives there (water-movement WM8b). The object's map thread, O(1). The callers' one question
// (INTERFACE 5)
std::string_view CauseOf(WorldObject const* object);

// CauseOf by the table's own key, for a spawn that is no object: kind 0 a creature, 1 a game object, and its spawn
// id (PN43: the node targets' build). Any thread, O(1)
std::string_view CauseOfSpawn(uint8 kind, uint32 spawnId);

// The object's spawn id (the world database's guid), 0 for an object that is no spawn (a summon, a player)
uint32 SpawnOf(WorldObject const* object);

// The yards from where the object stands to its spawn point: 0 for a game object, which does not move; a creature
// without spawn data reads farther than any bound
float YardsFromSpawn(WorldObject const* object);

// The listed spawns (0 before the load or with an empty table)
std::size_t Count();
}  // namespace UnreachedSpawns

#endif
