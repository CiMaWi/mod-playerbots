/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_STRANDSIDE_H
#define PLAYERBOTS_STRANDSIDE_H

#include <array>
#include <numbers>

#include "BattlegroundSA.h"
#include "StrandRules.h"

// Strand's spots, for the side's plan and for the actions that carry it out
namespace BgSide::Strand
{
// In the order of the rules' gates
constexpr std::array<uint32, GATES> GATE_OBJECTS = {BG_SA_GREEN_GATE, BG_SA_BLUE_GATE,   BG_SA_PURPLE_GATE,
                                                    BG_SA_RED_GATE,   BG_SA_YELLOW_GATE, BG_SA_ANCIENT_GATE};
constexpr std::array<uint32, GRAVEYARDS> FLAG_OBJECTS = {BG_SA_RIGHT_FLAG, BG_SA_LEFT_FLAG, BG_SA_CENTRAL_FLAG};
// The two guns of each gate but the last
constexpr std::array<std::array<uint32, 2>, GATES - 1> GUNS = {{{BG_SA_GUN_1, BG_SA_GUN_2},
                                                                {BG_SA_GUN_5, BG_SA_GUN_6},
                                                                {BG_SA_GUN_9, BG_SA_GUN_10},
                                                                {BG_SA_GUN_7, BG_SA_GUN_8},
                                                                {BG_SA_GUN_3, BG_SA_GUN_4}}};
constexpr uint32 ENGINES_A_PARK = 2;

inline Point ObjectAt(uint32 number) { return {BG_SA_ObjSpawnlocs[number][0], BG_SA_ObjSpawnlocs[number][1]}; }
inline Point CreatureAt(uint32 number) { return {BG_SA_NpcSpawnlocs[number][0], BG_SA_NpcSpawnlocs[number][1]}; }

inline bool IsBroken(Battleground& bg, int gate)
{
    GameObject const* const object = bg.GetBGObject(GATE_OBJECTS[gate]);
    return !object || object->GetDestructibleState() == GO_DESTRUCTIBLE_DESTROYED;
}

// Its driver gets out, and nobody takes it any more
inline bool Burns(Unit const& engine)
{
    constexpr float health = 10.0f;
    return engine.GetHealthPct() < health;
}

// The ground's height at a spot of the plan: there is a wall or a roof above some, so the search starts at the height
// of what stands nearest
inline float FloorAt(Map const& map, Point const& at)
{
    // On a slope between two spots the lower one's height lies under the ground
    constexpr std::array<float, 3> above = {6.0f, 20.0f, 40.0f};
    float nearest = std::numeric_limits<float>::max();
    float height = 0.0f;
    auto const look = [&](float const(&spot)[4])
    {
        if (float const yards = Straight(at, {spot[0], spot[1]}); yards < nearest)
        {
            nearest = yards;
            height = spot[2];
        }
    };
    for (uint32 number = BG_SA_GREEN_GATE; number <= BG_SA_TITAN_RELIC; ++number)
        look(BG_SA_ObjSpawnlocs[number]);

    for (uint32 number = BG_SA_CENTRAL_FLAG; number <= BG_SA_LEFT_FLAG; ++number)
        look(BG_SA_ObjSpawnlocs[number]);

    for (uint32 number = BG_SA_GUN_1; number <= BG_SA_DEMOLISHER_8; ++number)
        look(BG_SA_NpcSpawnlocs[number]);

    for (float const yards : above)
    {
        if (float const floor = map.GetHeight(at.X, at.Y, height + yards); floor > INVALID_HEIGHT)
            return floor;
    }

    return height;
}
}  // namespace BgSide::Strand

#endif
