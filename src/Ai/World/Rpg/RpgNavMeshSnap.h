/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_RPGNAVMESHSNAP_H
#define _PLAYERBOT_RPGNAVMESHSNAP_H

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "DetourCommon.h"
#include "MMapMgr.h"
#include "Map.h"
#include "MapCollisionData.h"
#include "PathGenerator.h"
#include "StandRules.h"
#include "TravelWalkTypes.h"
#include "WorldTravelRules.h"

// The nearest nav mesh poly a bot may walk (the bots' path filter: ground or water, no magma, slime or steep ground)
// around a point: grind spots and level teleport spots snap onto it, a stuck bot finds out whether it stands off the
// mesh. It uses the map's own nav mesh query, which is not thread safe: call it on the map's update thread, or on the
// world thread outside the map updates.
namespace NavMeshSnap
{
enum class Result : uint8
{
    Unknown,  // the map has no nav mesh or the point's tile is not loaded: nothing can be judged
    Found,    // x, y, z now hold the nearest point on that poly
    None      // no walkable poly within the box
};

// Searches `across` yd to each side and `vertical` yd up and down; `include` NAV_GROUND alone leaves water out, and a
// liquid that hurts counts only where it is named
inline Result Nearest(Map* map, float& x, float& y, float& z, float across, float vertical,
                      uint16 include = NAV_GROUND | NAV_EVENT_FLOOR | NAV_WATER)
{
    if (!map)
        return Result::Unknown;

    MMapData& mmap = map->GetMapCollisionData().GetMMapData();
    dtNavMesh const* mesh = mmap.GetNavMesh();
    dtNavMeshQuery const* query = mmap.GetNavMeshQuery();
    if (!mesh || !query)
        return Result::Unknown;

    float const point[3] = {y, z, x};
    int tileX = 0;
    int tileY = 0;
    mesh->calcTileLoc(point, &tileX, &tileY);
    if (!mesh->getTileAt(tileX, tileY, 0))
        return Result::Unknown;

    dtQueryFilter filter;
    filter.setIncludeFlags(include);
    filter.setExcludeFlags(static_cast<uint16>(TravelWalk::BOT_EXCLUDE_FLAGS & ~include));
    float const extents[3] = {across, vertical, across};
    dtPolyRef poly = 0;
    float nearest[3] = {0.0f, 0.0f, 0.0f};
    if (dtStatusFailed(query->findNearestPoly(point, extents, &filter, &poly, nearest)) || !poly)
        return Result::None;

    x = nearest[2];
    y = nearest[0];
    z = nearest[1];
    return Result::Found;
}

// The bots' floor within `reach` yd of a point: for each of its pieces (the floor no link joins to the rest,
// CornerPath::Pieces) the place nearest the point, the nearest piece first. For the rare rescue of a stuck bot only: it
// looks at every polygon in the box. Empty without a mesh or its tables. The map's query: the thread rule above holds
inline std::vector<WorldTravel::FloorPlace> FloorsNear(Map* map, float x, float y, float z, float reach)
{
    std::vector<WorldTravel::FloorPlace> places;
    if (!map)
        return places;
    MMapData& mmap = map->GetMapCollisionData().GetMMapData();
    dtNavMeshQuery const* query = mmap.GetNavMeshQuery();
    MMAP::MeshTables const* tables = mmap.GetMeshTables();
    if (!mmap.GetNavMesh() || !query || !tables)
        return places;

    struct Pieces final : dtPolyQuery
    {
        struct Piece
        {
            dtPolyRef ref;
            float pos[3];
            float yards;
        };

        Pieces(dtNavMeshQuery const& query, MMAP::MeshTables const& tables, float const* point, float reach)
            : query(query), tables(tables), point(point), reach(reach)
        {
        }

        void process(dtMeshTile const*, dtPoly**, dtPolyRef* refs, int count) override
        {
            for (int i = 0; i < count; ++i)
            {
                Piece at{refs[i], {0.0f, 0.0f, 0.0f}, 0.0f};
                if (dtStatusFailed(query.closestPointOnPoly(refs[i], point, at.pos, nullptr)))
                    continue;
                at.yards = dtVdist(at.pos, point);
                if (at.yards > reach)
                    continue;
                auto const known = std::find_if(found.begin(), found.end(), [&](Piece const& piece)
                                                { return tables.cornerFloor.Same(piece.ref, at.ref); });
                if (known == found.end())
                    found.push_back(at);
                else if (at.yards < known->yards)
                    *known = at;
            }
        }

        dtNavMeshQuery const& query;
        MMAP::MeshTables const& tables;
        float const* point;
        float reach;
        std::vector<Piece> found;
    };

    float const point[3] = {y, z, x};
    float const extents[3] = {reach, reach, reach};
    dtQueryFilter filter;
    filter.setIncludeFlags(NAV_GROUND | NAV_EVENT_FLOOR | NAV_WATER);
    filter.setExcludeFlags(TravelWalk::BOT_EXCLUDE_FLAGS);
    Pieces pieces(*query, *tables, point, reach);
    query->queryPolygons(point, extents, &filter, &pieces);
    std::sort(pieces.found.begin(), pieces.found.end(),
              [](Pieces::Piece const& a, Pieces::Piece const& b) { return a.yards < b.yards; });
    places.reserve(pieces.found.size());
    for (Pieces::Piece const& piece : pieces.found)
        places.push_back({piece.pos[2], piece.pos[0], piece.pos[1], piece.yards});
    return places;
}

// Why a target has no floor to stand on: steep ground (a polygon the bots' filter leaves out, area NAV_GROUND_STEEP)
// within `reach` in 3D, or a polygon the bots may walk within `reach` horizontally on another level (`tallVertical` yd
// up and down). Read only for a target whose region search found none
struct Miss
{
    bool steep{false};
    bool otherFloor{false};
};

inline Miss ClassifyMiss(Map* map, float x, float y, float z, float reach, float tallVertical)
{
    Miss miss;
    if (!map)
        return miss;
    MMapData& mmap = map->GetMapCollisionData().GetMMapData();
    dtNavMesh const* mesh = mmap.GetNavMesh();
    dtNavMeshQuery const* query = mmap.GetNavMeshQuery();
    if (!mesh || !query)
        return miss;

    float const point[3] = {y, z, x};
    dtQueryFilter steepOk;
    steepOk.setIncludeFlags(NAV_GROUND | NAV_EVENT_FLOOR | NAV_WATER | NAV_GROUND_STEEP);
    steepOk.setExcludeFlags(static_cast<uint16>(TravelWalk::BOT_EXCLUDE_FLAGS & ~NAV_GROUND_STEEP));
    float const box[3] = {reach, reach, reach};
    dtPolyRef poly = 0;
    float closest[3] = {0.0f, 0.0f, 0.0f};
    dtMeshTile const* tile = nullptr;
    dtPoly const* data = nullptr;
    if (dtStatusSucceed(query->findNearestPoly(point, box, &steepOk, &poly, closest)) && poly &&
        dtStatusSucceed(mesh->getTileAndPolyByRef(poly, &tile, &data)) && data && data->getArea() == NAV_GROUND_STEEP &&
        std::sqrt((closest[0] - y) * (closest[0] - y) + (closest[1] - z) * (closest[1] - z) +
                  (closest[2] - x) * (closest[2] - x)) <= reach)
        miss.steep = true;

    dtQueryFilter bots;
    bots.setIncludeFlags(NAV_GROUND | NAV_EVENT_FLOOR | NAV_WATER);
    bots.setExcludeFlags(TravelWalk::BOT_EXCLUDE_FLAGS);
    float const tall[3] = {reach, tallVertical, reach};
    poly = 0;
    if (dtStatusSucceed(query->findNearestPoly(point, tall, &bots, &poly, closest)) && poly)
    {
        float const dx = closest[2] - x;
        float const dy = closest[0] - y;
        miss.otherFloor = std::sqrt(dx * dx + dy * dy) <= reach;
    }
    return miss;
}

// Whether the bots' floor holds a polygon within `across` yd of a point on the map and `vertical` yd of its height
// (pathing PA155: a region's floor at the target's height). Conservative: Detour's boxes, so a polygon that only passes
// near counts. Without a mesh true: the caller asks the search, which answers for itself
inline bool HoldsFloor(Map* map, float x, float y, float z, float across, float vertical)
{
    if (!map)
        return true;
    MMapData& mmap = map->GetMapCollisionData().GetMMapData();
    dtNavMeshQuery const* query = mmap.GetNavMeshQuery();
    if (!mmap.GetNavMesh() || !query)
        return true;
    float const point[3] = {y, z, x};
    float const extents[3] = {across, vertical, across};
    dtQueryFilter filter;
    filter.setIncludeFlags(NAV_GROUND | NAV_EVENT_FLOOR | NAV_WATER);
    filter.setExcludeFlags(TravelWalk::BOT_EXCLUDE_FLAGS);
    dtPolyRef poly = 0;
    int count = 0;
    query->queryPolygons(point, extents, &filter, &poly, &count, 1);
    return count > 0;
}

// An object's floor over its base (pathing PA161d, StandRules::LiftOf): the bots' floor heights at its place (within
// OBJECT_FLOOR_ACROSS_YARDS across, from its base up to FLOOR_DEPTH_YARDS over it). One small query per stand pick;
// the map's query, so the thread rule of Nearest holds
inline float ObjectLift(Map* map, StandRules::Target const& target)
{
    if (!map)
        return 0.0f;
    MMapData& mmap = map->GetMapCollisionData().GetMMapData();
    dtNavMeshQuery const* query = mmap.GetNavMeshQuery();
    if (!mmap.GetNavMesh() || !query)
        return 0.0f;
    float const half = StandRules::FLOOR_DEPTH_YARDS * 0.5f;
    float const centre[3] = {target.y, target.z + half, target.x};
    float const extents[3] = {StandRules::OBJECT_FLOOR_ACROSS_YARDS, half, StandRules::OBJECT_FLOOR_ACROSS_YARDS};
    dtQueryFilter filter;
    filter.setIncludeFlags(NAV_GROUND | NAV_EVENT_FLOOR | NAV_WATER);
    filter.setExcludeFlags(TravelWalk::BOT_EXCLUDE_FLAGS);
    constexpr int MOST = 16;
    dtPolyRef polys[MOST];
    int count = 0;
    if (dtStatusFailed(query->queryPolygons(centre, extents, &filter, polys, &count, MOST)))
        return 0.0f;
    float const base[3] = {target.y, target.z, target.x};
    std::vector<float> floors;
    for (int i = 0; i < count; ++i)
    {
        float closest[3] = {0.0f, 0.0f, 0.0f};
        bool over = false;
        if (dtStatusSucceed(query->closestPointOnPoly(polys[i], base, closest, &over)) &&
            StandRules::Distance(closest[2], closest[0], 0.0f, target.x, target.y, 0.0f) <=
                StandRules::OBJECT_FLOOR_ACROSS_YARDS)
            floors.push_back(closest[1]);
    }
    return StandRules::LiftOf(target.z, floors);
}

// The region an approach or a trip's end searches to (pathing PA.40, StandRules.h): a ring (the walk's DrawRing, or
// the WholeRing), the band round the target's floor (BandYards, FloorZ) with the height price, the occupants on the
// target's floor at APART_YARDS; every side of the target alike (questing QU.16: no front).
// PathGenerator::CalculateRegionPath searches it
inline PathRegion RegionOf(StandRules::Target const& target, StandRules::Ring const& ring,
                           std::vector<std::array<float, 3>> const& occupants)
{
    PathRegion region;
    region.centre = G3D::Vector3(target.x, target.y, StandRules::FloorZ(target));
    region.least = ring.least;
    region.greatest = ring.greatest;
    region.below = StandRules::BandYards(target);
    region.above = region.below;
    region.heightPrice = StandRules::HEIGHT_PRICE;
    for (std::array<float, 3> const& occupant : occupants)
        if (StandRules::OnTargetFloor(target, occupant[2]))
            region.occupants.push_back({G3D::Vector3(occupant[0], occupant[1], occupant[2]), StandRules::APART_YARDS});
    return region;
}
}  // namespace NavMeshSnap

#endif
