/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GROUPPLACES_H
#define _PLAYERBOT_GROUPPLACES_H

#include <cstddef>
#include <optional>

#include "FollowRules.h"
#include "ObjectGuid.h"

class Player;
class Unit;

// Where each grouped player is, bots and real players alike, and every real player (a bot's master may stand outside
// a group): the list of whereabouts (map chunks MC35, MC.35). The world thread writes it once per world tick in the
// world hook, which runs after MapMgr::Update has waited for every map; map threads read it only while they update.
// Writer and readers never overlap, so it has no lock. A planner or route job copies what it needs into its request,
// since those workers run on while the world thread writes
namespace GroupPlaces
{
// A member as a viewer may read it. live: the unit itself, within the reach on the viewer's map, read now; none
// beyond the reach or on another map, where seen is the list's entry (at most a world tick old)
struct Place
{
    FollowFar::Seen seen;
    Unit* live = nullptr;
};

// The world hook's row "WorldHook GroupPlaces": the list rebuilt, O(online players), world thread only
void Update();

// The live unit within the reach on the viewer's map, else the list's entry; none for a member not listed
// (offline, or an ungrouped bot beyond the reach)
std::optional<Place> PlaceOf(Player const* viewer, ObjectGuid member);

// A live unit's whereabouts, read on the thread that owns it (the writer, or a viewer within the reach)
FollowFar::Seen SeenOf(Unit* unit);

std::size_t Listed();
}  // namespace GroupPlaces

#endif
