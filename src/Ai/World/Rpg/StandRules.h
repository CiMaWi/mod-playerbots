/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_STANDRULES_H
#define _PLAYERBOT_STANDRULES_H

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

// Where a bot stands to use a creature or an object (a talk, a trade, a turn-in, a loot, a mailbox, a flight master):
// one rule for the approach, the trip's end and the offline target check. Pure: no core headers, so
// tests/stand-selftest.cpp compiles it alone. The walk ends in a region round the target, found by the search
// (pathing PA.40; PathGenerator::CalculateRegionPath, NavMeshSnap::RegionOf builds the region from this file):
// 1. each walk draws its own ring between the least and the greatest distance (DrawRing: the greatest is what the
//    core's own check allows, less a margin, measured across the map for an end on the target's floor);
// 2. the band is what the reach allows (BandYards: every floor the core's check reaches the target from), and the
//    height price picks the floor (HEIGHT_PRICE, pathing PA155): a floor a storey off the target's costs more than any
//    walk within a building, a target over its only floor keeps its end; the search reaches only floor joined to the
//    bot's. The target's floor is its place's, or for an object whose base lies under a floor the floor it rises
//    through (FloorZ, LiftOf: pathing PA161d);
// 3. the occupants on that floor (the bots and players standing or headed there) keep APART_YARDS: the search goes on
//    to the next free point;
// 4. a creature and an object are searched alike: the end lies where the bot's own way brings it, whichever way the
//    target faces (questing QU.16: a creature turns to whoever talks to it, in the core). The stand row says on which
//    side of the target the end lies, seen from where the bot came from (CameFrom, SideWord: near or far).
//    A visit draws its ring near the target (VisitDraw, TALK_YARDS: as a player walks up to talk);
//    an approach's end needs sight of the target: with the sighted floor (PA.55, pathing PA207) the region's ends are
//    the floor points that see it, and the arrival asks sight; a target no floor sees, or none of whose seeing floor
//    can be walked to, is used without sight (PA.55 item 8, pathing PA208b), a cooking fire only from the floor of the
//    interior room it stands in (PB.13), else it is refused;
// 5. what the search answers is read by AfterRegion, one ladder (pathing PA148): an end is taken only where the target
//    can be used from it (Usable: by the height the bot will stand at, within the core's reach and on the floor the
//    search chose); none on the
//    drawn ring: the whole region [least, greatest] is asked with the occupants (a counter or a wall leaves floor at
//    other radii), then without them (the bot goes near and waits its turn), and there the region's nearest point is
//    taken where the target can be used from it, else the target is not reachable from here. The drawn ring's end off
//    the target's height (OffFloor) where the region holds floor at that height asks the whole region as well, and the
//    cheaper end of the two is taken (TakesWhole, pathing PA155): a ring must not keep a bot off the target's floor.
namespace StandRules
{
// The core's numbers (ObjectDefines.h INTERACTION_DISTANCE, DEFAULT_COMBAT_REACH; GameObject::GetInteractionDistance)
constexpr float INTERACTION_YARDS = 5.5f;
constexpr float BOT_SIZE_YARDS = 1.5f;  // a player's combat reach, which the core adds to a creature's reach
constexpr float MAILBOX_YARDS = 10.0f;
constexpr float DOOR_YARDS = 5.0f;
constexpr float QUESTGIVER_OBJECT_YARDS = 5.5555553f;
constexpr float BINDER_YARDS = 10.0f;
constexpr float CHAIR_YARDS = 3.0f;
// A spell focus's greatest distance (an anvil, a forge; pathing PA148): its range runs to 30 yd (a forge of range 30),
// but a bot walks up to the station as a player does, within this: a mailbox's reach less a yard
constexpr float FOCUS_YARDS = 9.0f;
// Tuning values (read from the nights)
constexpr float MARGIN_YARDS = 0.5f;  // the greatest distance stays this far inside the core's check
constexpr float LEAST_YARDS = 1.5f;   // keeps the bot's model off the target's (centre to centre)
constexpr float BODY_YARDS = 1.0f;    // a body's width: two bots nearer than this stand in each other
// Two ends keep a player's reach apart (the core's DEFAULT_PLAYER_COMBAT_REACH), more than a body's width, so a walk
// that ends up to half a yard off its end still leaves the two bodies apart (pathing PA47)
constexpr float APART_YARDS = 1.5f;
// The approach arrives at its end within this much across the floor (pathing PA47, G350); heights within
// ARRIVE_HEIGHT_YARDS count as one floor (the mesh's height under a point is not where the feet stand)
constexpr float ARRIVE_YARDS = 0.5f;
constexpr float ARRIVE_HEIGHT_YARDS = 2.0f;
// One floor (pathing PA96): two places whose heights differ by more than their distance across times this, plus
// ARRIVE_HEIGHT_YARDS, stand on two floors (one under the other), whatever their 3D distance
constexpr float FLOOR_SLOPE = 1.0f;
// The region (pathing PA.40, PA155). The depth its radius allows for (GreatestAcross): an end's floor this far under or
// over the target's place (a creature's feet, an object's base) keeps the core's reach at every radius; a counter or
// a table under a target is less, the next floor of a house or a city more, which the height price keeps off
constexpr float FLOOR_DEPTH_YARDS = 2.5f;
// The height price (Acore::CornerPath::Region::heightPrice, pathing PA155): yards of walk an end costs per yard its
// floor lies under or over the target's place. A storey (2.5 yd and more) then costs 50 yd and more, more than a walk
// round within a building (Ironforge's vendor 5169: the target's floor a longer walk than the room under it); a target
// over its only floor (an auctioneer behind a raised counter) pays the same at every end, so its end is unchanged
constexpr float HEIGHT_PRICE = 20.0f;
// The drawn ring's end lies off the target's floor (pathing PA155) when its floor is more than this under or over the
// target's place: past a slope's noise across a ring, less than a step's height
constexpr float OFF_FLOOR_YARDS = 1.0f;
// The ring drawn for one walk is this wide: the search ends on its near side, so bots of one target end at their own
// distances
constexpr float RING_WIDTH_YARDS = 1.0f;
// The sighted floor's grid step (pathing PA.55 item 1: one point per storey a yard apart, SightedFloor); the region is
// never narrower than it (GreatestAcross)
constexpr float SIGHT_GRID_YARDS = 1.0f;
// A visit's ring (pathing PA161, VisitDraw): its middle lies between the least and this, centre to centre, as near as a
// player stands to talk or trade; the whole region is still asked where the ring holds no end
constexpr float TALK_YARDS = 3.5f;
// The least height of an object's aim over its floor (ObjectAim; PA.55 item 3): a ray aims above the floor
constexpr float AIM_OVER_FLOOR_YARDS = 1.0f;
// An object's place as its floor is read (pathing PA161d, LiftOf): the bots' floor within this much across of its base
// (the mesh keeps off a wall by a body's width, and an object holds no floor of its own: the mesh has no objects)
constexpr float OBJECT_FLOOR_ACROSS_YARDS = 1.0f;
// The visit's end turns the bot to its target (pathing PA161) when the target lies outside this arc of its facing
constexpr float FACE_DEGREES = 30.0f;
// Where the bot came from (CameFrom, questing QU.16): the way's last point at least this far across from the target,
// beyond a visit's ring (TALK_YARDS), so it lies on the bot's way in and not on its last steps round the target
constexpr float COME_YARDS = 8.0f;

constexpr float PI = 3.14159265358979f;

// Game object types the core gives their own interaction distance (SharedDefines.h GameobjectTypes)
enum ObjectType : std::uint32_t
{
    OBJECT_DOOR = 0,
    OBJECT_QUESTGIVER = 2,
    OBJECT_BINDER = 4,
    OBJECT_CHAIR = 7,
    OBJECT_TEXT = 9,
    OBJECT_MAILBOX = 19,
    OBJECT_FLAGSTAND = 24,
    OBJECT_FLAGDROP = 26,
    OBJECT_MINI_GAME = 27,
    OBJECT_BARBER_CHAIR = 32,
    OBJECT_GUILD_BANK = 34
};

// A game object's model box in its own frame, scaled (GameObjectDisplayInfo min/max times the object's scale)
struct Box
{
    float minX{0.0f};
    float minY{0.0f};
    float minZ{0.0f};
    float maxX{0.0f};
    float maxY{0.0f};
    float maxZ{0.0f};
};

struct Target
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
    float facing{0.0f};
    float maxYards{0.0f};  // the greatest distance, measured as the core does (MaxYards)
    float minYards{0.0f};  // the least distance, centre to centre (MinYards)
    bool boxed{false};     // the core measures to the model box: maxYards is the box's margin, not a radius
    Box box;
    float rotation[4]{0.0f, 0.0f, 0.0f, 1.0f};  // the object's world rotation (x, y, z, w), for the box
    float capYards{0.0f};            // a centre-to-centre bound the caller's own reach check adds (CallerCap); 0: none
    float depth{FLOOR_DEPTH_YARDS};  // the depth the radius allows for (GreatestAcross); a spot's more (ForSpot)
    float lift{0.0f};  // an object's floor over its base (LiftOf, pathing PA161d); 0 for a creature or a place
};

// The target's floor (pathing PA161d): the height the region, its floor checks and an object's sight are measured
// from. A creature's feet and a place stand on it; an object's base may lie under it (LiftOf)
inline float FloorZ(Target const& target) { return target.z + target.lift; }

// An object's floor over its base (pathing PA161d), from the bots' floor heights at its place: the highest above its
// base within FLOOR_DEPTH_YARDS (less than a storey), else 0 (its base on its floor or over it). A smithy's forge
// stands with its base on the ground, under the building's floor it rises through, where the smith stands; the ground
// under that floor, where the mesh holds it, is a layer under the forge's floor and no place to use it from
inline float LiftOf(float base, std::vector<float> const& floors)
{
    float lift = 0.0f;
    for (float const floor : floors)
        if (floor - base > lift && floor - base <= FLOOR_DEPTH_YARDS)
            lift = floor - base;
    return lift;
}

// The core's check for a creature: 5.5 plus both objects' sizes, 3D (Player::GetNPCIfCanInteractWith, Object.cpp
// _IsWithinDist); `targetSize` is the creature's combat reach (its model's, times its scale)
inline float CreatureReach(float targetSize, float botSize = BOT_SIZE_YARDS)
{
    return INTERACTION_YARDS + botSize + targetSize;
}

// The core's check for a game object (GameObject::GetInteractionDistance), measured to its model box where it has one
inline float ObjectReach(std::uint32_t type)
{
    switch (type)
    {
        case OBJECT_DOOR:
            return DOOR_YARDS;
        case OBJECT_QUESTGIVER:
        case OBJECT_TEXT:
        case OBJECT_FLAGSTAND:
        case OBJECT_FLAGDROP:
        case OBJECT_MINI_GAME:
            return QUESTGIVER_OBJECT_YARDS;
        case OBJECT_BINDER:
            return BINDER_YARDS;
        case OBJECT_CHAIR:
        case OBJECT_BARBER_CHAIR:
            return CHAIR_YARDS;
        case OBJECT_MAILBOX:
        case OBJECT_GUILD_BANK:
            return MAILBOX_YARDS;
        default:
            return INTERACTION_YARDS;
    }
}

inline float MaxYards(float coreReach) { return coreReach > MARGIN_YARDS ? coreReach - MARGIN_YARDS : 0.0f; }

inline float MinYards(float maxYards) { return maxYards * 0.5f < LEAST_YARDS ? maxYards * 0.5f : LEAST_YARDS; }

inline float Distance(float ax, float ay, float az, float bx, float by, float bz)
{
    float const dx = ax - bx;
    float const dy = ay - by;
    float const dz = az - bz;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// How far a point lies outside the model box, per axis as the core's test (the box grown by the radius on each axis,
// GameObject::IsAtInteractDistance): the point passes a radius r exactly when this is at most r
// v turned by the object's rotation (x, y, z, w), normalized, a zero quaternion no turn; `inverse` turns back, from the
// world into the box's frame
inline std::array<float, 3> TurnedBy(float const (&rotation)[4], bool inverse, float vx, float vy, float vz)
{
    float const sign = inverse ? -1.0f : 1.0f;
    float qx = sign * rotation[0];
    float qy = sign * rotation[1];
    float qz = sign * rotation[2];
    float qw = rotation[3];
    float const length = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
    if (length > 0.0f)
    {
        qx /= length;
        qy /= length;
        qz /= length;
        qw /= length;
    }
    else
        qw = 1.0f;
    float const tx = 2.0f * (qy * vz - qz * vy);
    float const ty = 2.0f * (qz * vx - qx * vz);
    float const tz = 2.0f * (qx * vy - qy * vx);
    return {vx + qw * tx + (qy * tz - qz * ty), vy + qw * ty + (qz * tx - qx * tz), vz + qw * tz + (qx * ty - qy * tx)};
}

inline float BoxYards(Target const& target, float x, float y, float z)
{
    std::array<float, 3> const local = TurnedBy(target.rotation, true, x - target.x, y - target.y, z - target.z);
    auto const outside = [](float value, float low, float high)
    { return value < low ? low - value : (value > high ? value - high : 0.0f); };
    float const ox = outside(local[0], target.box.minX, target.box.maxX);
    float const oy = outside(local[1], target.box.minY, target.box.maxY);
    float const oz = outside(local[2], target.box.minZ, target.box.maxZ);
    return ox > oy ? (ox > oz ? ox : oz) : (oy > oz ? oy : oz);
}

// How far across the map from the target's place the box check reaches (pathing PA208b, LOOKS L-28): the farthest
// corner of the model box grown by `grow` on each axis, turned with the object
inline float BoxCornerAcross(Target const& target, float grow)
{
    float farthest = 0.0f;
    for (float const x : {target.box.minX - grow, target.box.maxX + grow})
        for (float const y : {target.box.minY - grow, target.box.maxY + grow})
            for (float const z : {target.box.minZ - grow, target.box.maxZ + grow})
            {
                std::array<float, 3> const corner = TurnedBy(target.rotation, false, x, y, z);
                float const across = std::sqrt(corner[0] * corner[0] + corner[1] * corner[1]);
                farthest = across > farthest ? across : farthest;
            }
    return farthest;
}

// The distance the greatest is measured in: to the model box for a boxed object, else centre to centre (3D)
inline float CoreYards(Target const& target, float x, float y, float z)
{
    return target.boxed ? BoxYards(target, x, y, z) : Distance(x, y, z, target.x, target.y, target.z);
}

// Whether two places stand on one floor (FLOOR_SLOPE, PA96)
inline bool OnFloor(float ax, float ay, float az, float bx, float by, float bz)
{
    return std::fabs(az - bz) <= Distance(ax, ay, 0.0f, bx, by, 0.0f) * FLOOR_SLOPE + ARRIVE_HEIGHT_YARDS;
}

// The bearing of x, y from the target's place: degrees from the world's x axis, -180 to 180 (the stand row's deg)
inline float Bearing(Target const& target, float x, float y)
{
    return std::atan2(y - target.y, x - target.x) * 180.0f / PI;
}

// Where the bot came from (questing QU.16): walking back from the way's end, the bearing from the target of the first
// point at least COME_YARDS across from it; the way's first point when none is (a bot that set out near the target);
// 0 for an empty way
inline float CameFrom(std::vector<std::array<float, 3>> const& way, Target const& target)
{
    if (way.empty())
        return 0.0f;
    for (auto point = way.rbegin(); point != way.rend(); ++point)
        if (Distance((*point)[0], (*point)[1], 0.0f, target.x, target.y, 0.0f) >= COME_YARDS)
            return Bearing(target, (*point)[0], (*point)[1]);
    return Bearing(target, way.front()[0], way.front()[1]);
}

// The stand row's side of the target (questing QU.16): near when the end's bearing lies within 90 degrees of where the
// bot came from (CameFrom), far when the bot walked round the target to it
inline char const* SideWord(float cameDegrees, float endDegrees)
{
    float off = std::fmod(std::fabs(endDegrees - cameDegrees), 360.0f);
    if (off > 180.0f)
        off = 360.0f - off;
    return off <= 90.0f ? "near" : "far";
}

// How far out (in 3D) the core's check can reach from the target's place
inline float OuterYards(Target const& target)
{
    auto const capped = [&target](float outer)
    { return target.capYards > 0.0f && target.capYards < outer ? target.capYards : outer; };
    if (!target.boxed)
        return capped(target.maxYards);
    float const hx = std::fabs(target.box.minX) > std::fabs(target.box.maxX) ? std::fabs(target.box.minX)
                                                                             : std::fabs(target.box.maxX);
    float const hy = std::fabs(target.box.minY) > std::fabs(target.box.maxY) ? std::fabs(target.box.minY)
                                                                             : std::fabs(target.box.maxY);
    float const hz = std::fabs(target.box.minZ) > std::fabs(target.box.maxZ) ? std::fabs(target.box.minZ)
                                                                             : std::fabs(target.box.maxZ);
    return capped(std::sqrt(hx * hx + hy * hy + hz * hz) + target.maxYards);  // the box may be turned any way
}

// Whose points count for a target (pathing PA47): every bot and claim within the band's reach plus APART_YARDS of the
// target's place, keyed by place and not by object, so neighbouring targets (two bankers side by side) and a trip's
// end at the place see each other's points
inline float OccupantYards(Target const& target) { return OuterYards(target) + APART_YARDS; }

inline bool CountsFor(Target const& target, float x, float y, float z)
{
    return Distance(target.x, target.y, FloorZ(target), x, y, z) <= OccupantYards(target);
}

// The approach's target (pathing PA47), built from the live creature or object as the offline check builds it from the
// stores. The caller's reach is measured as its own check measures it, between the two bodies' edges
// (Unit::IsWithinDistInMap, WorldObject::GetDistance): it bounds the centre at that reach plus both sizes, less the
// margin, beside the kind's own greatest distance
inline float CallerCap(float callerYards, float botSize, float targetSize)
{
    return MaxYards(callerYards + botSize + targetSize);
}

inline Target Placed(float x, float y, float z, float facing)
{
    Target target;
    target.x = x;
    target.y = y;
    target.z = z;
    target.facing = facing;
    return target;
}

// A creature: the core's reach for its size, within the caller's
inline Target ForCreature(float x, float y, float z, float facing, float size, float botSize, float callerYards)
{
    Target target = Placed(x, y, z, facing);
    float const kind = MaxYards(CreatureReach(size, botSize));
    float const caller = CallerCap(callerYards, botSize, size);
    target.maxYards = kind < caller ? kind : caller;
    target.minYards = MinYards(target.maxYards);
    return target;
}

// A game object: the core's reach for its type, measured to its model box where it has one, within the caller's
inline Target ForObject(float x, float y, float z, float facing, std::uint32_t type, Box const* box,
                        float const (&rotation)[4], float objectSize, float botSize, float callerYards)
{
    Target target = Placed(x, y, z, facing);
    float const kind = MaxYards(ObjectReach(type));
    float const caller = CallerCap(callerYards, botSize, objectSize);
    if (box)
    {
        target.boxed = true;
        target.box = *box;
        for (int i = 0; i < 4; ++i)
            target.rotation[i] = rotation[i];
        target.maxYards = kind;
        target.capYards = caller;
        target.minYards = MinYards(caller);
        return target;
    }
    target.maxYards = kind < caller ? kind : caller;
    target.minYards = MinYards(target.maxYards);
    return target;
}

// A place (a trip's goal): the caller's reach less the margin, centre to centre
inline Target ForPlace(float x, float y, float z, float reachYards)
{
    Target target = Placed(x, y, z, 0.0f);
    target.maxYards = MaxYards(reachYards);
    target.minYards = MinYards(target.maxYards);
    return target;
}

// A spot to come near (a visit's walk to its spawn, pathing PA148): a place whose height is a spawn's (a banker on a
// dais, a station over the bots' floor), not a floor to stand on, so its radius allows for a floor SPOT_DEPTH_YARDS
// under or over it: every end on such a floor stays within the reach in 3D (GreatestAcross). The band and the height
// price are every target's (pathing PA155)
constexpr float SPOT_DEPTH_YARDS = 6.0f;

inline Target ForSpot(float x, float y, float z, float reachYards)
{
    Target target = ForPlace(x, y, z, reachYards);
    target.depth = SPOT_DEPTH_YARDS;
    return target;
}

// A spell focus (a craft station): the caller's reach centre to centre, as the spell's focus check measures it, at
// most the kind's greatest (FOCUS_YARDS)
inline Target ForFocus(float x, float y, float z, float facing, float yards)
{
    Target target = Placed(x, y, z, facing);
    target.maxYards = yards < FOCUS_YARDS ? yards : FOCUS_YARDS;
    target.minYards = MinYards(target.maxYards);
    return target;
}

// The region's distances across the map (PA.40 item 2). The least is the target's; the greatest keeps the core's check
// for an end on a floor the target's depth under or over it: for a radius, at that depth; for a model box, as far as
// the box check reaches (BoxCornerAcross, pathing PA208b): the ring's points beyond the check on other bearings are
// none of the sighted floor's (SightedFloor keeps only points within reach); within the caller's bound. At least a grid
// step beyond the least, whatever the depth leaves (a cooking fire approached at 2 yd), so the grid has floor to ask
inline float LeastAcross(Target const& target) { return target.minYards; }

inline float GreatestAcross(Target const& target)
{
    float const depth = target.depth;
    auto const across = [depth](float yards)
    { return yards > depth ? std::sqrt(yards * yards - depth * depth) : 0.0f; };
    float greatest = target.boxed ? BoxCornerAcross(target, target.maxYards) : across(target.maxYards);
    if (target.capYards > 0.0f && across(target.capYards) < greatest)
        greatest = across(target.capYards);
    float const narrowest = target.minYards + SIGHT_GRID_YARDS;
    return greatest > narrowest ? greatest : narrowest;
}

struct Ring
{
    float least{0.0f};
    float greatest{0.0f};
};

// One walk's ring (PA.40 item 3): `draw` in [0, 1] places it between the least and the greatest, RING_WIDTH_YARDS wide
// and never beyond either
inline Ring DrawRing(Target const& target, float draw)
{
    float const least = LeastAcross(target);
    float const greatest = GreatestAcross(target);
    float const share = draw < 0.0f ? 0.0f : (draw > 1.0f ? 1.0f : draw);
    float const radius = least + share * (greatest - least);
    Ring ring;
    ring.least = radius - RING_WIDTH_YARDS * 0.5f < least ? least : radius - RING_WIDTH_YARDS * 0.5f;
    ring.greatest = radius + RING_WIDTH_YARDS * 0.5f > greatest ? greatest : radius + RING_WIDTH_YARDS * 0.5f;
    return ring;
}

// A visit's draw (pathing PA161): `draw` in [0, 1] scaled so the ring's middle lies between the least and TALK_YARDS
// (DrawRing); a target whose least is TALK_YARDS or more draws its least
inline float VisitDraw(Target const& target, float draw)
{
    float const share = draw < 0.0f ? 0.0f : (draw > 1.0f ? 1.0f : draw);
    float const least = LeastAcross(target);
    float const span = GreatestAcross(target) - least;
    if (span <= 0.0f)
        return share;
    float const talk = TALK_YARDS - least;
    if (talk <= 0.0f)
        return 0.0f;
    return talk >= span ? share : share * talk / span;
}

// The whole region (pathing PA148): every radius between the least and the greatest, asked when the drawn ring has no
// end the target can be used from
inline Ring WholeRing(Target const& target) { return {LeastAcross(target), GreatestAcross(target)}; }

// The region's band up and down (pathing PA155): every floor the core's check can reach the target from; the height
// price picks the target's own among them
inline float BandYards(Target const& target) { return OuterYards(target); }

// A search's end off the target's floor (pathing PA155): the mesh's height at the end (the floor the search chose) more
// than OFF_FLOOR_YARDS under or over the target's floor (FloorZ)
inline bool OffFloor(Target const& target, float floorZ)
{
    return std::fabs(floorZ - FloorZ(target)) > OFF_FLOOR_YARDS;
}

// A height on the target's floor (an occupant's feet): within the depth the radius allows for
inline bool OnTargetFloor(Target const& target, float z) { return std::fabs(z - FloorZ(target)) <= target.depth; }

// The core's reach as the region measures it: its greatest distance plus the margin it keeps inside the core's check
inline float ReachYards(Target const& target) { return target.maxYards + MARGIN_YARDS; }

// The sighted floor (pathing PA.55): the floor points round a target from which a bot's eye sees it, found before the
// search. This part is pure; SightFloor::Build (RpgSightFloor.h) asks the rays, the offline tool (tools/nav/sight)
// takes the same aim
// A cooking fire or campfire (spellFocus.focusId): without sight it is used only from its own room (PB.13,
// SightFloor::HasRoom), unlike every other target (PA.55 item 8)
constexpr std::uint32_t FIRE_FOCUS = 4;
// A blind arrival's ask again leaves out the seen points this near where the bot stands (DropBlind, pathing PA207): a
// wall's blind side is a stretch, not one point
constexpr float SIGHT_DROP_YARDS = 3.0f;
// A trip to a seen point (TripAim, pathing PA207) arrives this near it, so the region asked from there reaches it in a
// few yards; a trip's usual GoTo::ARRIVED_YARDS (10) held a bot on a wall's blind side, 9 yd from its aim, as arrived
// at once (sight-goal, run scenario-1797227899019): its ask again found no way and ended no_path
constexpr float TRIP_AIM_YARDS = 3.0f;

// A display box that can be an object's body (PA.55 item 3): an extent on every axis. A display without geometry holds
// zeros or an inverted box (min over max); its object keeps the sphere
inline bool UsableBox(Box const& box) { return box.maxX > box.minX && box.maxY > box.minY && box.maxZ > box.minZ; }

// Vector steps of the aims, operation for operation as G3D::Vector3 does them (the core's hit sphere, the tool's aim),
// so the module, the selftest and the tool answer the same floats
namespace SightMath
{
using Vec = std::array<float, 3>;

inline Vec Add(Vec const& a, Vec const& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }

inline Vec Sub(Vec const& a, Vec const& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }

inline Vec Scaled(Vec const& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }

inline Vec Cross(Vec const& a, Vec const& b)
{
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

inline float Length(Vec const& a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

// G3D::Vector3::directionOrZero
inline Vec DirectionOrZero(Vec const& a)
{
    float const length = Length(a);
    if (length < 0.0000001f)
        return {0.0f, 0.0f, 0.0f};
    if (length < 1.00001f && length > 0.99999f)
        return a;
    return Scaled(a, 1.0f / length);
}

// v turned by the unit quaternion (u, w)
inline Vec Turned(Vec const& u, float w, Vec const& v)
{
    Vec const s = Scaled(Cross(u, v), 2.0f);
    return Add(Add(v, Scaled(s, w)), Cross(u, s));
}
}  // namespace SightMath

// The point a creature is looked at (PA.55 item 3: the core's own test, WorldObject::GetHitSpherePointFor from plain
// values): its hit sphere's middle `height` over its feet, towards the eye by its combat reach `reach`, or by the eye's
// distance to its feet where that is less
inline std::array<float, 3> CreatureAim(std::array<float, 3> const& feet, float height, float reach,
                                        std::array<float, 3> const& eye)
{
    using namespace SightMath;
    Vec const centre{feet[0], feet[1], feet[2] + height};
    float const toFeet = Length(Sub(eye, feet));
    return Add(centre, Scaled(DirectionOrZero(Sub(eye, centre)), reach < toFeet ? reach : toFeet));
}

// The point an object is looked at (PA.55 item 3): the ray from the eye towards the object's middle runs to where it
// reaches the body. The middle is never lower than AIM_OVER_FLOOR_YARDS over the object's floor `floorZ` (FloorZ: a ray
// aims above the floor). A usable display box (`box`, UsableBox; scaled, in the object's frame about its base `base`,
// turned by `rotation` as BoxYards reads it, a zero quaternion no turn): towards the box's centre, raised to that
// height where it lies lower, cut where the segment enters the box; a segment that never enters it runs to that point.
// Without one (null or not usable): a sphere of `radius` (LeastAcross) round the point AIM_OVER_FLOOR_YARDS over the
// floor, cut where the segment enters it. An eye inside the body sees it: the answer is the eye itself
inline std::array<float, 3> ObjectAim(std::array<float, 3> const& base, float floorZ, Box const* box,
                                      float const (&rotation)[4], float radius, std::array<float, 3> const& eye)
{
    using namespace SightMath;
    float const least = floorZ + AIM_OVER_FLOOR_YARDS;
    if (!box || !UsableBox(*box))
    {
        Vec const middle{base[0], base[1], least};
        float const d = Length(Sub(middle, eye));
        return d <= radius ? eye : Add(eye, Scaled(Sub(middle, eye), (d - radius) / d));
    }
    Vec u{rotation[0], rotation[1], rotation[2]};
    float w = rotation[3];
    float const length = std::sqrt((u[0] * u[0] + u[1] * u[1] + u[2] * u[2]) + w * w);
    u = length > 0.0f ? Scaled(u, 1.0f / length) : Vec{0.0f, 0.0f, 0.0f};
    w = length > 0.0f ? w / length : 1.0f;
    float const low[3] = {box->minX, box->minY, box->minZ};
    float const high[3] = {box->maxX, box->maxY, box->maxZ};
    Vec const centre{(low[0] + high[0]) * 0.5f, (low[1] + high[1]) * 0.5f, (low[2] + high[2]) * 0.5f};
    Vec aim = Add(base, Turned(u, w, centre));
    aim[2] = aim[2] > least ? aim[2] : least;
    Vec const back{-u[0], -u[1], -u[2]};
    Vec const from = Turned(back, w, Sub(eye, base));  // the box's frame
    Vec const way = Sub(Turned(back, w, Sub(aim, base)), from);
    float in = 0.0f;
    float out = 1.0f;
    for (int i = 0; i < 3; ++i)
    {
        if (std::fabs(way[i]) < 1e-6f)
        {
            if (from[i] < low[i] || from[i] > high[i])
                return aim;  // beside this slab all the way
            continue;
        }
        float const a = (low[i] - from[i]) / way[i];
        float const b = (high[i] - from[i]) / way[i];
        float const enters = a < b ? a : b;
        float const leaves = a < b ? b : a;
        in = enters > in ? enters : in;
        out = leaves < out ? leaves : out;
    }
    if (in > out + 1e-4f)
        return aim;            // never enters
    in = in < out ? in : out;  // only rounding makes a flat box's interval empty
    return in <= 0.0f ? eye : Add(eye, Scaled(Sub(aim, eye), in));
}

// Whether a place lies in the region round the target: in the ring across the map and in the band (BandYards) round
// the target's floor (FloorZ), both bounds included
inline bool InRegion(Target const& target, Ring const& ring, std::array<float, 3> const& place)
{
    float const across = Distance(place[0], place[1], 0.0f, target.x, target.y, 0.0f);
    return across >= ring.least && across <= ring.greatest && std::fabs(place[2] - FloorZ(target)) <= BandYards(target);
}

// Whether the core's own check passes from a bot standing at `bot`: to the model box or centre to centre, below the
// core's reach, and within the caller's bound
inline bool InReach(Target const& target, std::array<float, 3> const& bot)
{
    float const centre = Distance(bot[0], bot[1], bot[2], target.x, target.y, target.z);
    return CoreYards(target, bot[0], bot[1], bot[2]) < ReachYards(target) &&
           (target.capYards <= 0.0f || centre < target.capYards + MARGIN_YARDS);
}

// The sighted floor (PA.55 item 1): of the floor's points (a grid's, one per storey) and the bot's own place `own`
// where it lies in the ring and band, those from which the target can be used (InReach: a boxed object's ring reaches
// its box's corners, pathing PA208b) and from which sees(place) holds (placeOf(point) -> std::array<float, 3>, the
// floor under the eye; sees asked once per point, in that order). `asked` counts the points asked, `blind` (when given)
// takes the others asked: with the seen ones, the floor the target can be used from, which an ask without sight lists.
// No point seen is an answer of its own, "no floor sees the target", which the caller decides (to a region search an
// empty list is the whole region)
template <class Point, class PlaceFn, class SeesFn>
std::vector<Point> SightedFloor(std::vector<Point> const& floor, Point const* own, Target const& target,
                                Ring const& ring, PlaceFn&& placeOf, SeesFn&& sees, std::size_t& asked,
                                std::vector<Point>* blind = nullptr)
{
    std::vector<Point> seen;
    asked = 0;
    auto const ask = [&](Point const& point)
    {
        if (!InReach(target, placeOf(point)))
            return;
        ++asked;
        if (sees(placeOf(point)))
            seen.push_back(point);
        else if (blind)
            blind->push_back(point);
    };
    for (Point const& point : floor)
        ask(point);
    if (own && InRegion(target, ring, placeOf(*own)))
        ask(*own);
    return seen;
}

// Where an approach may answer There (pathing PA96): the core's own check passes from the bot (InReach), and the bot
// stands on its end's floor (OnFloor). The 3D check alone passes a bot on the floor below a target within reach
inline bool Reaches(Target const& target, std::array<float, 3> const& point, std::array<float, 3> const& bot)
{
    return InReach(target, bot) && OnFloor(point[0], point[1], point[2], bot[0], bot[1], bot[2]);
}

// Whether the target can be used from a region's end (pathing PA155): the end where the bot will stand (the way's
// last point, on the ground) within the core's reach (Reaches) and on the floor the search chose (`floorZ`, the
// mesh's height at the end; OnFloor): a ground lookup that falls to the floor under the mesh's is no end of it
inline bool Usable(Target const& target, std::array<float, 3> const& end, float floorZ)
{
    return Reaches(target, end, end) && OnFloor(end[0], end[1], floorZ, end[0], end[1], end[2]);
}

// What a region search's answer leads to (PA.40 item 3, pathing PA148; the core's FOUND and SHORT, PathGenerator's
// PATHFIND_SHORT_OF_REGION), one ladder: the drawn ring with the occupants, the whole region with them, the whole
// region alone. Take its end; Widen, ask the whole region with the same occupants; AskAlone, ask it again without
// them; Unreachable, the target is not reachable from here (the approach's no_path). onRing: the ask was the drawn
// ring; found: the search answered a way; shortOf: to the region's nearest point; crowded: occupants were given;
// usable: the target can be used from the end (Usable), for every end: an end off the floor the search chose is none
// of the target's; offFloor: the drawn ring's usable end lies off the target's floor (OffFloor) and the region holds
// floor at the target's height, so the whole region is asked too (pathing PA155; TakesWhole picks between the two).
// No way at all is not asked again (a wider region does not change the start), but for one: no way within the bound on
// the whole region with occupants is what a crowd that fills every near end reads as, so it is asked without them
// before any trip (pathing PA196). listed: the caller listed the region's ends (the sighted floor's points, pathing
// PA207): the region's nearest point is none of them and never taken (PA.55 item 7)
enum class RegionStep : std::uint8_t
{
    Take,
    Widen,
    AskAlone,
    Unreachable
};

inline RegionStep AfterRegion(bool onRing, bool found, bool shortOf, bool crowded, bool usable, bool offFloor = false,
                              bool tooLong = false, bool listed = false)
{
    if (listed && shortOf)
        usable = false;
    // A drawn ring beyond GoTo::ApproachBound (pathing PA115e) says nothing of the whole region's nearer floor
    if (!found)
    {
        if (!tooLong)
            return RegionStep::Unreachable;
        if (onRing)
            return RegionStep::Widen;
        return crowded ? RegionStep::AskAlone : RegionStep::Unreachable;
    }
    if (!shortOf && usable)
        return onRing && offFloor ? RegionStep::Widen : RegionStep::Take;
    if (onRing)
        return RegionStep::Widen;
    if (crowded)
        return RegionStep::AskAlone;
    return shortOf && usable ? RegionStep::Take : RegionStep::Unreachable;
}

// A region the ladder answers Unreachable for want of a way within the bound goes by a trip first (a way far round is
// the travel graph's), once per approach: where the approach's own trip has arrived (`tripped`), a second such answer
// ends it no_path, whatever the region has become (pathing PA196)
constexpr bool TripFirst(bool found, bool tooLong, bool tripped) { return !found && tooLong && !tripped; }

// The whole region's answer against the drawn ring's usable end off the target's floor (pathing PA155): the whole
// region's end is taken where it is one (Take) and costs no more (the search's cost: the way and the end's prices);
// else the ring's end stands, and the ladder asks nothing more
inline bool TakesWhole(RegionStep whole, float wholeCost, float ringCost)
{
    return whole == RegionStep::Take && wholeCost <= ringCost;
}

// The ladder's searches in their order (NewRpgInternal::AskRegion): ask(onRing, alone) answers one region search (an
// answer with `step` from AfterRegion, `usable`, `shortOf` and `cost`), the drawn ring with the occupants first. Widen
// asks the whole region with them, where the drawn ring's usable end stands unless the whole region's is taken and
// costs no more (TakesWhole); AskAlone asks the whole region without them. At most three searches
template <class Answer, class AskFn>
Answer AskLadder(AskFn&& ask)
{
    Answer answer = ask(true, false);
    if (answer.step == RegionStep::Widen)
    {
        Answer ring = answer;
        ring.step = RegionStep::Take;
        answer = ask(false, false);
        if (ring.usable && !ring.shortOf && !TakesWhole(answer.step, answer.cost, ring.cost))
            return ring;
    }
    if (answer.step == RegionStep::AskAlone)
        answer = ask(false, true);
    return answer;
}

// The approach under the sighted floor (PA.55, pathing PA207), in its order: the set built once per re-pick
// (SightedFloor, its grid at GridOffset), its verdict (JudgeSight), one region asked with the seen points as its only
// ends (AskLadder, AfterRegion with `listed`), its answer (AfterAsk), a trip first to the seen point nearest the target
// (TripAim), the arrival in reach and in sight (Arrive with sight, AfterArrival) and a blind arrival's one ask again
// (DropBlind)

// The grid's offset for one approach (PA.55 item 1): `draw` in [0, 1] (rand_norm) scaled to [0, SIGHT_GRID_YARDS);
// a draw that reaches the step (a float rounds a draw under 1 up to 1) takes the last float under it
inline float GridOffset(double draw)
{
    float const offset = static_cast<float>(draw * static_cast<double>(SIGHT_GRID_YARDS));
    if (!(offset > 0.0f))
        return 0.0f;
    return offset < SIGHT_GRID_YARDS ? offset : std::nextafter(SIGHT_GRID_YARDS, 0.0f);
}

// The sighted floor's verdict, per bot from its own set (PA.55 items 7, 8; pathing PA208b): of `asked` floor points
// `seen` see the target; `fire`, a cooking fire or campfire (FIRE_FOCUS). Seen: the region's ends are the seen points
// and the arrival asks sight; Refused: a fire with no floor that sees it and none in its room: no search and no trip,
// the approach ends no_path (row out_of_sight); Unsighted: any other target no floor sees is used without sight (a
// stopgap), and a fire with `room` floor points in its room: the region's ends are the floor points asked (all within
// reach; a fire's: the room points), the arrival asks no sight, row out_of_sight; NoFloor: none asked,
// the region holds no floor point, which is not "none sees": the ladder without points (its own unreachable). An empty
// list of ends is the whole region to the core, never "none seen"
enum class SightVerdict : std::uint8_t
{
    Seen,
    NoFloor,
    Unsighted,
    Refused
};

constexpr SightVerdict JudgeSight(std::size_t asked, std::size_t seen, bool fire, std::size_t room = 0)
{
    if (seen > 0)
        return SightVerdict::Seen;
    if (fire)
        return room > 0 ? SightVerdict::Unsighted : SightVerdict::Refused;
    return asked == 0 ? SightVerdict::NoFloor : SightVerdict::Unsighted;
}

// The region is asked with the seen points as its ends, and the arrival asks sight, only where they exist
constexpr bool BySight(SightVerdict verdict) { return verdict == SightVerdict::Seen; }

// None of the seeing floor can be walked to (PA.55 item 8, pathing PA208b): the region asked with the seen points
// answers no way (AskStep::NoPath), or the trip to one fails. Every target but a fire is then asked without sight
// (Unsighted, its list every floor point asked), for the rest of the approach; a fire only where `room` floor exists
// (its list those points), else it ends no_path
constexpr bool FallsBack(bool bySight, bool fire, bool room = false) { return bySight && (!fire || room); }

// The stand row's reason under the sighted floor, first match: out_of_sight (used without sight, a fire from its room
// included, or a fire refused),
// nearest (the region's nearest point, taken only without listed ends), crowded (asked again without the occupants),
// wide (in the whole region), ok
inline char const* SightedWord(SightVerdict verdict, bool shortOf, bool alone, bool wide)
{
    if (verdict == SightVerdict::Unsighted || verdict == SightVerdict::Refused)
        return "out_of_sight";
    if (shortOf)
        return "nearest";
    return alone ? "crowded" : (wide ? "wide" : "ok");
}

// What an approach does with its region's answer (pathing PA196, PA207): Take its end; Trip, no way within the bound
// goes by a trip first, once per approach (TripFirst); Await, the status's own trip is under way to the target
// (awaits() -> bool, GoTo::AwaitsTrip, asked only then); else NoPath. A Refused verdict asks no region: NoPath before
enum class AskStep : std::uint8_t
{
    Take,
    Trip,
    Await,
    NoPath
};

template <class AwaitsFn>
AskStep AfterAsk(bool found, bool tooLong, bool tripped, AwaitsFn&& awaits)
{
    if (found)
        return AskStep::Take;
    if (TripFirst(found, tooLong, tripped))
        return AskStep::Trip;
    return awaits() ? AskStep::Await : AskStep::NoPath;
}

// The trip's aim under the sighted floor (pathing PA207): the seen point nearest the target across the map, the first
// of equals, reached within TRIP_AIM_YARDS; placeOf(point) -> std::array<float, 3>.
// None seen answers seen.size(): no trip of this kind (a trip without sight goes to the target's place)
template <class Point, class PlaceFn>
std::size_t TripAim(std::vector<Point> const& seen, Target const& target, PlaceFn&& placeOf)
{
    std::size_t best = seen.size();
    float bestYards = 0.0f;
    for (std::size_t index = 0; index < seen.size(); ++index)
    {
        std::array<float, 3> const place = placeOf(seen[index]);
        float const yards = Distance(place[0], place[1], 0.0f, target.x, target.y, 0.0f);
        if (best == seen.size() || yards < bestYards)
        {
            best = index;
            bestYards = yards;
        }
    }
    return best;
}

// How far a bot stands from its end as the approach's arrival measures it (pathing PA47, G350): across the
// floor within ARRIVE_HEIGHT_YARDS of height, in 3D beyond (another floor). Arrived: within ARRIVE_YARDS
inline float PointYards(float bx, float by, float bz, float px, float py, float pz)
{
    if (std::fabs(bz - pz) > ARRIVE_HEIGHT_YARDS)
        return Distance(bx, by, bz, px, py, pz);
    return Distance(bx, by, 0.0f, px, py, 0.0f);
}

enum class Arrival : std::uint8_t
{
    Walk,   // the walk's measure says not yet
    There,  // on its end, and Reaches holds
    Short,  // on its end, Reaches refuses: the approach ends (no_path), a walk to where it stands would not end
    Blind   // on its end, Reaches holds, the target out of sight from where the bot stands (pathing PA207)
};

// An approach's arrival (PA96): on its end (PointYards within ARRIVE_YARDS), then Reaches, asked only then
// (reaches() -> bool)
template <class ReachesFn>
Arrival Arrive(float pointYards, ReachesFn&& reaches)
{
    if (pointYards > ARRIVE_YARDS)
        return Arrival::Walk;
    return reaches() ? Arrival::There : Arrival::Short;
}

// The arrival under the sighted floor (PA.55, pathing PA207): in reach and in sight. sees() -> bool, one ray from where
// the bot stands, asked only where Reaches holds and `bySight` (the approach's ends were seen points, BySight)
template <class ReachesFn, class SeesFn>
Arrival Arrive(float pointYards, ReachesFn&& reaches, bool bySight, SeesFn&& sees)
{
    Arrival const arrival = Arrive(pointYards, reaches);
    if (arrival != Arrival::There || !bySight)
        return arrival;
    return sees() ? Arrival::There : Arrival::Blind;
}

// A granted There holds while neither the bot nor its object has moved: the arrival's checks and ray would answer the
// same, so they are not asked again
inline bool StillThere(std::array<float, 3> const& bot, std::array<float, 3> const& thereBot,
                       std::array<float, 3> const& object, std::array<float, 3> const& thereObject)
{
    return bot == thereBot && object == thereObject;
}

// How far a target moves from where its stand was picked before a short arrival picks again (yards): a person who walks
constexpr float STAND_MOVED_YARDS = 1.0f;

// A stand claim older than `keepMs` no longer counts. The age has a sign: another map thread can stamp a claim a few ms
// after `now`, and it is right across the clock's 49-day wrap
constexpr bool ClaimExpired(std::uint32_t atMs, std::uint32_t now, std::uint32_t keepMs)
{
    return static_cast<std::int32_t>(now - atMs) > static_cast<std::int32_t>(keepMs);
}

// What an arrival leads to (pathing PA207): Walk on; There; AskAgain, a first blind arrival asks the region again from
// where the bot stands, with the seen points round it dropped (DropBlind) and the approach's search bound kept (pathing
// PA199c). So an approach asks its region once per re-pick and once after a blind arrival, and no ask repeats from the
// same place with the same set. Repick, short on a target that moved more than STAND_MOVED_YARDS (pathing PD8b, PD.4);
// Unsighted, blind a second time or with no point left, where FallsBack allows; else NoPath
enum class ArrivalStep : std::uint8_t
{
    Walk,
    There,
    AskAgain,
    Repick,
    Unsighted,
    NoPath
};

constexpr ArrivalStep AfterArrival(Arrival arrival, bool askedAgain, float movedYards = 0.0f, bool fallsBack = false)
{
    switch (arrival)
    {
        case Arrival::Walk:
            return ArrivalStep::Walk;
        case Arrival::There:
            return ArrivalStep::There;
        case Arrival::Blind:
            if (!askedAgain)
                return ArrivalStep::AskAgain;
            return fallsBack ? ArrivalStep::Unsighted : ArrivalStep::NoPath;
        default:
            return movedYards > STAND_MOVED_YARDS ? ArrivalStep::Repick : ArrivalStep::NoPath;
    }
}

// A blind arrival's set (pathing PA207): the seen points within SIGHT_DROP_YARDS of where the bot stands (PointYards:
// across on its floor, in 3D to another) dropped, since a wall's blind side is a stretch; placeOf(point) ->
// std::array<float, 3>. False when none is left: no ask again (an empty list is the whole region)
template <class Point, class PlaceFn>
bool DropBlind(std::vector<Point>& seen, std::array<float, 3> const& at, PlaceFn&& placeOf)
{
    std::size_t kept = 0;
    for (std::size_t index = 0; index < seen.size(); ++index)
    {
        std::array<float, 3> const place = placeOf(seen[index]);
        if (PointYards(at[0], at[1], at[2], place[0], place[1], place[2]) <= SIGHT_DROP_YARDS)
            continue;
        if (kept != index)
            seen[kept] = seen[index];
        ++kept;
    }
    seen.erase(seen.begin() + static_cast<std::ptrdiff_t>(kept), seen.end());
    return !seen.empty();
}
}  // namespace StandRules

#endif
