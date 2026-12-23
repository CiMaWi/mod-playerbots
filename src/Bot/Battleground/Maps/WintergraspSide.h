/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_WINTERGRASPSIDE_H
#define PLAYERBOTS_WINTERGRASPSIDE_H

#include <algorithm>
#include <array>

#include "BattlefieldWG.h"
#include "Vehicle.h"
#include "WintergraspRules.h"

// Wintergrasp's spots, for the side's plan and for the actions that carry it out
namespace BgSide::Wintergrasp
{
// In the order of the rules
constexpr std::array<uint32, LINES> LINE_OBJECTS = {190375, 191805, 191810};
constexpr std::array<uint32, TOWERS> TOWER_OBJECTS = {190356, 190357, 190358};
constexpr std::array<uint32, 4> ENGINES = {NPC_WINTERGRASP_CATAPULT, NPC_WINTERGRASP_DEMOLISHER,
                                           NPC_WINTERGRASP_SIEGE_ENGINE_ALLIANCE, NPC_WINTERGRASP_SIEGE_ENGINE_HORDE};
constexpr uint32 PORTAL = 190763;         // lets defenders in through a wall
constexpr uint32 ENGINE_PORTAL = 192951;  // and their engines out
constexpr Point RELIC_AT = {5440.4f, 2840.5f};
constexpr Point FORTRESS = {5345.0f, 2842.0f};

inline bool IsEngine(Unit const* unit) { return unit && std::ranges::find(ENGINES, unit->GetEntry()) != ENGINES.end(); }

inline Player* DriverOf(Unit const* engine)
{
    Vehicle const* const kit = engine && engine->IsAlive() ? engine->GetVehicleKit() : nullptr;
    Unit* const driver = kit ? kit->GetPassenger(0) : nullptr;
    return driver ? driver->ToPlayer() : nullptr;
}

// Inside the fortress's outer walls: the front court and the main court behind it
inline bool IsInside(Point const& at)
{
    return (at.X > 5163.0f && at.Y > 2747.0f && at.Y < 2934.0f) || (at.X > 5279.0f && at.Y > 2631.0f && at.Y < 3047.0f);
}

// The way down for who stands outside beside the front court
inline Position const* SlopeBeside(Point const& at)
{
    static Position const south(5144.0f, 2646.0f, 383.9f);
    static Position const north(5144.0f, 3036.0f, 385.0f);
    if (at.X < 5163.0f || at.X > 5279.0f || IsInside(at))
        return nullptr;

    return at.Y < FORTRESS.Y ? &south : &north;
}

// Most graveyards lie on hills whose only way down is too steep to walk: who rises there hops down from the edge
struct Hill
{
    Position Edge;
    Position Foot;
};
inline Hill const* HillUnder(WorldObject const& object)
{
    constexpr float wholeTop = 50.0f;
    constexpr float belowEdge = 1.0f;
    static std::array<Hill, 5> const hills = {
        {{{5105.9f, 2284.3f, 366.9f}, {5108.8f, 2283.5f, 364.5f}},    // northeastern workshop
         {{5131.2f, 2177.3f, 388.5f}, {5131.5f, 2186.1f, 380.8f}},    // Alliance
         {{5029.6f, 3704.3f, 372.0f}, {5025.1f, 3700.5f, 363.7f}},    // Horde
         {{4334.8f, 3248.9f, 386.3f}, {4341.1f, 3253.9f, 374.9f}},    // southwestern workshop
         {{4334.9f, 2411.2f, 388.3f}, {4341.3f, 2411.2f, 374.7f}}}};  // southeastern workshop
    auto const hill = std::ranges::find_if(hills,
                                           [&](Hill const& one) {
                                               return object.GetExactDist2d(one.Edge) < wholeTop &&
                                                      object.GetPositionZ() > one.Edge.GetPositionZ() - belowEdge;
                                           });
    return hill == hills.end() ? nullptr : &*hill;
}

// The front wall's top reaches farther out than its foot
inline bool IsOnFrontWall(WorldObject const& object)
{
    return object.GetPositionZ() > 416.0f && object.GetPositionX() > 5140.0f && object.GetPositionX() < 5180.0f;
}

inline bool IsAtFrontGuns(Point const& at)
{
    return at.X > 5145.0f && at.X < 5164.0f && at.Y > 2810.0f && at.Y < 2872.0f;
}

// The height of the ground at a spot of the plan, from the height of what stands nearest: there are walls and roofs
// above some
inline float FloorAt(Map const& map, Point const& at)
{
    constexpr float above = 8.0f;
    struct Spot
    {
        Point At;
        float Z;
    };
    static constexpr std::array<Spot, 17> spots = {{{{4949.3f, 2432.6f}, 320.0f},
                                                    {{4948.5f, 3342.3f}, 377.0f},
                                                    {{4398.1f, 2356.5f}, 376.0f},
                                                    {{4390.8f, 3304.1f}, 372.0f},
                                                    {{4354.0f, 3313.0f}, 372.0f},
                                                    {{5392.0f, 2708.0f}, 409.0f},
                                                    {{5393.0f, 2975.0f}, 409.0f},
                                                    {{5118.0f, 2841.0f}, 405.0f},
                                                    {{5188.0f, 2841.0f}, 409.0f},
                                                    {{5234.0f, 2841.0f}, 409.0f},
                                                    {{5304.0f, 2841.0f}, 409.0f},
                                                    {{5352.0f, 2841.0f}, 409.0f},
                                                    {{5422.0f, 2841.0f}, 420.0f},
                                                    {RELIC_AT, 421.0f},
                                                    {{4557.2f, 3623.9f}, 396.0f},
                                                    {{4398.2f, 2822.5f}, 406.0f},
                                                    {{4459.1f, 1944.3f}, 435.0f}}};
    Spot const& nearest = *std::ranges::min_element(spots, {}, [&](Spot const& spot) { return Straight(spot.At, at); });
    constexpr float known = 60.0f;
    return map.GetHeight(at.X, at.Y, Straight(nearest.At, at) < known ? nearest.Z + above : MAX_HEIGHT);
}
}  // namespace BgSide::Wintergrasp

#endif
