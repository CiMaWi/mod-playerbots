/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RPGSIGHTFLOOR_H
#define _PLAYERBOT_RPGSIGHTFLOOR_H

#include <array>
#include <cstddef>
#include <optional>
#include <vector>

#include "Define.h"
#include "PathGenerator.h"
#include "StandRules.h"

class Map;
class Player;
class Unit;
class WorldObject;

// The sighted floor (pathing PA.55): which floor round a target sees it, one answer for the approach, the route check
// and the offline tool (tools/nav/sight; PA.16's one rule). The floor is the core's grid (PathGenerator::FloorPoints,
// Acore::FloorGrid) in the target's ring and band, a point a yard apart per storey; each point is asked by one ray
// from a bot's eye on foot over it (StandRules::SightedFloor, CreatureAim, ObjectAim). Built per ask, nothing kept
// (PA.55 item 2). Everything here runs on the target's map's thread.
namespace SightFloor
{
// What a ray must reach of a target (PA.55 item 3), from plain values: the route check builds it from the stores
struct Body
{
    bool creature{false};
    float height{0.0f};  // a creature: its hit sphere's middle over its feet (its collision height)
    float reach{0.0f};   // and the sphere's radius (its combat reach)
    // an object: its display box, scaled, in its own frame about its base, turned by `rotation`; a box that is not
    // StandRules::UsableBox (a display without geometry) leaves the sphere of `radius` (StandRules::LeastAcross)
    StandRules::Box box;
    float rotation[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float radius{0.0f};
    bool fire{false};  // a cooking fire or campfire (StandRules::FIRE_FOCUS): never used without sight (item 8)
};

// A live creature's or object's stand target (pathing PA47; the approach's) and its body. The caller's reach
// `callerYards` as its own check measures it, `botSize` the bot's object size; an object's lift is the caller's
// (NavMeshSnap::ObjectLift: it reads the map's mesh)
struct Live
{
    StandRules::Target target;
    Body body;
};

Live Of(WorldObject const* object, float botSize, float callerYards);

// The bot's eye on foot (PA.55 item 4): the core's collision height of its own model (Unit::GetCollisionHeight's
// formula without its mount branch, from the same stores): a stand is judged for the bot on its feet, whatever it rides
float EyeOnFoot(Unit const* unit);

// The collision height of a display at a scale, from the same stores (EyeOnFoot's formula; a creature body's height)
float CollisionHeightOf(uint32 displayId, float scale);

struct Floor
{
    std::vector<PathRegion::Point> seen;   // on their polygons; the own place with ref 0
    std::vector<PathRegion::Point> blind;  // the others asked: with the seen ones, the ends of an ask without sight
    std::size_t asked{0};                  // the points asked; none seen of some asked is "no floor sees it"
    // A fire only: the blind points standing in the fire's own room, its ends without sight (HasRoom)
    std::vector<PathRegion::Point> room;
    // Places in open water round a target under water (BuildWater): no floor, judged by a path search
    bool water{false};
};

// The stand points of a target under water (water-movement WM8a): the places of StandRules::WaterPoints that lie in
// the map's water boxes and within the target's reach, split by sight as Build splits its floor. None without boxes or
// without such a place: the caller takes the floor
std::optional<Floor> BuildWater(Map* map, uint32 phaseMask, StandRules::Target const& target, Body const& body,
                                StandRules::Ring const& ring, float eye);

// Whether a fire has floor in its own room (PB.13): the room is the building part (WMO instance and group) the fire's
// base stands in, an interior one (mogp flag 0x8 unset); outside, or behind an outer wall, there is none. Fills
// floor.room from floor.blind when still empty. The map's thread
bool HasRoom(Map* map, StandRules::Target const& target, Floor& floor);

// The sighted floor of `target` (its stand target, its lift set) with its `body`, in the ring `ring` and the target's
// band, for an eye `eye` yards over the floor, in the phase `phaseMask`: the grid's points at the offset
// (offsetX, offsetY) in [0, StandRules::SIGHT_GRID_YARDS) and the bot's own place `own` when given and in the ring and
// band, within the target's reach (StandRules::SightedFloor); `blind` the points asked that do not see it. A creature
// by the core's test (eye to its hit sphere, LINEOFSIGHT_ALL_CHECKS), an object to ObjectAim against the world's models
// (LINEOFSIGHT_CHECK_VMAP); trees and lamps (M2) hide nothing. The map's thread; PerfMonitor row `sight_floor`
Floor Build(Map* map, uint32 phaseMask, StandRules::Target const& target, Body const& body,
            StandRules::Ring const& ring, float eye, std::array<float, 3> const* own, float offsetX, float offsetY);

// Whether an eye `eye` yards over `place` (a floor point) sees the target (Build's test of one point): the approach's
// arrival asks it of where the bot stands (pathing PA207). The map's thread
bool Sees(Map* map, uint32 phaseMask, StandRules::Target const& target, Body const& body, float eye,
          std::array<float, 3> const& place);

// `playerbots route sight` (TestOrders): the sighted floor of the nearest loaded creature (`object` false) or object
// of `entry` round the bot, at offset 0, with the whole ring and the offline tool's caller reach (a spell focus
// StandRules::FOCUS_YARDS, else the interaction distance): `[Probe] <bot> sight seen|blind <n>: x,y,z ...` lines (the
// own place marked `*`) and `[Route] <bot> sight done: ...`. Nothing on the bot changes; the bot's map thread
void Probe(Player* bot, uint32 entry, bool object);
}  // namespace SightFloor

#endif
