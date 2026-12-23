/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTCIRCLEMESH_H
#define _PLAYERBOT_FIGHTCIRCLEMESH_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "DetourNavMesh.h"
#include "DetourNavMeshQuery.h"
#include "FightCircleRules.h"

// The edges of a mesh's floor for FightCircleRules (positioning INTERFACE.md section 1.18): Detour and the rules only,
// so an offline check reads a map's files with the same code. Detour's (x, y, z) are the world's (y, height, x).
namespace FightCircleMesh
{
using FightCoverRules::Cell;

struct Cursor
{
    int tile = 0;
    int poly = 0;
};

inline Cell CellOf(float const* vertex) { return {vertex[2], vertex[0], vertex[1]}; }

inline bool IsFloor(dtPoly const& poly, dtQueryFilter const& filter)
{
    return poly.getType() == DT_POLYTYPE_GROUND && (poly.flags & filter.getIncludeFlags()) &&
           !(poly.flags & filter.getExcludeFlags());
}

// The parts of one polygon's edges with no floor beyond, the floor to the left of each
inline void WallsOf(dtNavMesh const& mesh, dtMeshTile const& tile, dtPoly const& poly, dtQueryFilter const& filter,
                    std::vector<FightCircleRules::Wall>& walls)
{
    auto const corner = [&](int i) { return CellOf(&tile.verts[poly.verts[i % poly.vertCount] * 3]); };
    float area = 0.0f;
    for (int e = 0; e < poly.vertCount; ++e)
        area += corner(e).x * corner(e + 1).y - corner(e + 1).x * corner(e).y;
    for (int e = 0; e < poly.vertCount; ++e)
    {
        // The stretches of the edge that lead on to floor, each a share of its length from its first corner
        std::array<std::pair<float, float>, 16> open;
        std::size_t count = 0;
        for (unsigned int l = poly.firstLink; l != DT_NULL_LINK && count + 1 < open.size(); l = tile.links[l].next)
        {
            dtLink const& link = tile.links[l];
            dtMeshTile const* otherTile = nullptr;
            dtPoly const* other = nullptr;
            if (link.edge != e || dtStatusFailed(mesh.getTileAndPolyByRef(link.ref, &otherTile, &other)) ||
                !IsFloor(*other, filter))
                continue;
            bool const whole = link.side == 0xff;
            float const from = whole ? 0.0f : static_cast<float>(link.bmin) / 255.0f;
            float const to = whole ? 1.0f : static_cast<float>(link.bmax) / 255.0f;
            open[count++] = {std::min(from, to), std::max(from, to)};
        }
        std::sort(open.begin(), open.begin() + count);
        open[count++] = {1.0f, 1.0f};
        Cell const a = corner(e);
        Cell const b = corner(e + 1);
        auto const at = [&](float t)
        { return Cell{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t}; };
        float done = 0.0f;
        for (std::size_t i = 0; i < count; ++i)
        {
            if (open[i].first - done > 0.005f)
            {
                FightCircleRules::Wall wall{at(done), at(open[i].first)};
                if (area < 0.0f)
                    std::swap(wall.a, wall.b);
                walls.push_back(wall);
            }
            done = std::max(done, open[i].second);
        }
    }
}

// The next `polys` polygons of the mesh; true: it is read to its end
inline bool Read(dtNavMesh const& mesh, dtQueryFilter const& filter, Cursor& cursor, std::size_t polys,
                 std::vector<FightCircleRules::Wall>& walls)
{
    for (; cursor.tile < mesh.getMaxTiles(); ++cursor.tile, cursor.poly = 0)
    {
        dtMeshTile const* const tile = mesh.getTile(cursor.tile);
        if (!tile || !tile->header)
            continue;
        for (; cursor.poly < tile->header->polyCount; ++cursor.poly)
        {
            if (!polys--)
                return false;
            if (IsFloor(tile->polys[cursor.poly], filter))
                WallsOf(mesh, *tile, tile->polys[cursor.poly], filter, walls);
        }
    }
    return true;
}

// Whether a ring's point lies on the floor, not in another wall beside it
inline bool OnFloor(dtNavMeshQuery const& query, dtQueryFilter const& filter, Cell const& at)
{
    float const point[3] = {at.y, at.z, at.x};
    float const extents[3] = {0.3f, 2.0f, 0.3f};
    float nearest[3];
    dtPolyRef ref = 0;
    return dtStatusSucceed(query.findNearestPoly(point, extents, &filter, &ref, nearest)) && ref &&
           std::hypot(nearest[0] - point[0], nearest[2] - point[2]) < 0.3f;
}
}  // namespace FightCircleMesh

#endif
