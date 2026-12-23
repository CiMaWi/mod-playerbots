/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FLEEWAY_H
#define _PLAYERBOT_FLEEWAY_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "DetourCommon.h"
#include "DetourNavMesh.h"
#include "DetourNavMeshQuery.h"
#include "FleeEntries.h"
#include "FlightWayRules.h"
#include "SteeringRules.h"
#include "StraightStep.h"

// The way out of a bay, where the look round finds no straight one (world PvP WP63): one flood of the floor round the
// bot, and the way to the exit that leads farthest from the attackers for the yards it costs. It may lead back a
// stretch, also past an attacker when nothing else leads out. The layer walks it to its end (Steering::SetFlightWay).
// Detour and the rules only: the selftest runs it on a small mesh, the offline replay on the real one
namespace FleeRules
{
// The flood reaches this far on the map; what lies beyond is taken as open
constexpr float WAY_RADIUS_YARDS = 60.0f;
constexpr int WAY_POLYS = 1024;  // the nodes of the map's query (MMapMgr's SURFACE_QUERY_NODES)
constexpr int WAY_CORRIDOR = 128;
// A longer way to an exit costs what it is longer; one longer than this is worth less than a stand at the bay's end
constexpr float WAY_RUN_YARDS = 100.0f;
// A way past an attacker costs up to so many yards more, the nearer it passes; one who is held reaches less far
constexpr float WAY_FOE_YARDS = 8.0f;
constexpr float WAY_HELD_FOE_YARDS = 5.0f;
constexpr float WAY_FOE_COST = 25.0f;
// And the flood goes round him while that is no more than so many times as long
constexpr float WAY_FOE_DETOUR = 4.0f;
// The best exits by the flood's lengths are weighed again by the length of the way itself
constexpr std::size_t WAY_EXITS = 4;
// Its corners stand off the walls by so much, in a narrow place by this share of its width
constexpr float WAY_CORNER_YARDS = 0.7f;
constexpr float WAY_CORNER_SHARE = 0.3f;

// The floor's filter, with the price of coming near an attacker
class FoeFilter : public dtQueryFilter
{
public:
    FoeFilter(dtQueryFilter const& floor, Foe const* foes, std::size_t count)
        : dtQueryFilter(floor), foes(foes), count(count)
    {
    }

    // How near one piece of a way passes an attacker it comes nearer to: 0 out of his reach, 1 through him
    float Near(float const* pa, float const* pb) const
    {
        float closeness = 0.0f;
        for (std::size_t i = 0; i < count; ++i)
        {
            float const at[3] = {foes[i].at.y, 0.0f, foes[i].at.x};
            float t = 0.0f;
            float const nearest = std::sqrt(dtDistancePtSegSqr2D(at, pa, pb, t));
            float const reach = foes[i].held ? WAY_HELD_FOE_YARDS : WAY_FOE_YARDS;
            if (nearest < reach && nearest < dtVdist2D(at, pa) - 0.1f)
                closeness = std::max(closeness, 1.0f - nearest / reach);
        }
        return closeness;
    }

    float getCost(float const* pa, float const* pb, dtPolyRef, dtMeshTile const*, dtPoly const*, dtPolyRef,
                  dtMeshTile const*, dtPoly const*, dtPolyRef, dtMeshTile const*, dtPoly const*) const override
    {
        return dtVdist(pa, pb) * (1.0f + WAY_FOE_DETOUR * Near(pa, pb));
    }

private:
    Foe const* foes;
    std::size_t count;
};

// The opening between two polygons of a corridor, narrowed to stand off the walls: a way through it goes round no
// corner so close that the layer's straight test meets the wall. In Detour's axes; the ends as the polygon has its
// corners
struct Opening
{
    float left[3];
    float right[3];
};

inline bool OpeningOf(dtNavMesh const& mesh, dtPolyRef from, dtPolyRef to, Opening& opening)
{
    dtMeshTile const* tile = nullptr;
    dtPoly const* poly = nullptr;
    mesh.getTileAndPolyByRefUnsafe(from, &tile, &poly);
    for (unsigned int i = poly->firstLink; i != DT_NULL_LINK; i = tile->links[i].next)
    {
        dtLink const& link = tile->links[i];
        if (link.ref != to)
            continue;
        float const* const a = &tile->verts[poly->verts[link.edge] * 3];
        float const* const b = &tile->verts[poly->verts[(link.edge + 1) % poly->vertCount] * 3];
        // A link over a tile's border may open a part of the edge
        bool const part = link.side != 0xff && (link.bmin != 0 || link.bmax != 255);
        float const first = part ? link.bmin / 255.0f : 0.0f;
        float const last = part ? link.bmax / 255.0f : 1.0f;
        dtVlerp(opening.left, a, b, first);
        dtVlerp(opening.right, a, b, last);
        float const width = dtVdist2D(opening.left, opening.right);
        float const in = width > 0.01f ? std::min(WAY_CORNER_YARDS / width, WAY_CORNER_SHARE) : 0.0f;
        float narrow[3];
        dtVlerp(narrow, opening.left, opening.right, in);
        dtVlerp(opening.right, opening.right, opening.left, in);
        dtVcopy(opening.left, narrow);
        return true;
    }
    return false;
}

// The shortest way through the openings of a corridor (the funnel): its corners into `way`, the end the last. False
// when it has more corners than a way keeps (the way then ends at the last kept one)
inline bool Straighten(float const* start, Opening const* openings, std::size_t count, float const* end,
                       Steering::FlightWay& way)
{
    auto const add = [&](float const* at)
    {
        if (way.count == way.points.size())
            return false;
        way.points[way.count++] = {at[2], at[0]};
        return true;
    };
    float apex[3];
    float left[3];
    float right[3];
    dtVcopy(apex, start);
    dtVcopy(left, start);
    dtVcopy(right, start);
    std::size_t leftAt = 0;
    std::size_t rightAt = 0;
    for (std::size_t i = 1; i <= count + 1; ++i)
    {
        float const* const nextLeft = i <= count ? openings[i - 1].left : end;
        float const* const nextRight = i <= count ? openings[i - 1].right : end;
        bool turned = false;
        if (dtTriArea2D(apex, right, nextRight) <= 0.0f)
        {
            if (dtVdist2DSqr(apex, right) < 1e-6f || dtTriArea2D(apex, left, nextRight) > 0.0f)
            {
                dtVcopy(right, nextRight);
                rightAt = i;
            }
            else
            {
                if (!add(left))
                    return false;
                dtVcopy(apex, left);
                i = leftAt;
                turned = true;
            }
        }
        if (!turned && dtTriArea2D(apex, left, nextLeft) >= 0.0f)
        {
            if (dtVdist2DSqr(apex, left) < 1e-6f || dtTriArea2D(apex, right, nextLeft) < 0.0f)
            {
                dtVcopy(left, nextLeft);
                leftAt = i;
            }
            else
            {
                if (!add(right))
                    return false;
                dtVcopy(apex, right);
                i = rightAt;
                turned = true;
            }
        }
        if (turned)
        {
            dtVcopy(left, apex);
            dtVcopy(right, apex);
            leftAt = i;
            rightAt = i;
        }
    }
    return add(end);
}

struct WayStats
{
    int polys = 0;
    bool full = false;  // the flood had no room for more: what it did not reach counts as no exit
};

// False: the bot stands on no floor, or no way was found
inline bool FindWay(dtNavMeshQuery const& query, dtQueryFilter const& floor, Place const& from, Foe const* foes,
                    std::size_t foeCount, Steering::FlightWay& way, WayStats* stats = nullptr)
{
    way = {};
    float const point[3] = {from.y, from.z, from.x};
    Acore::CornerPath::Place start;
    if (!foeCount || !Acore::Straight::PlaceOf(query, floor, point, start))
        return false;
    FoeFilter const filter(floor, foes, foeCount);
    std::array<dtPolyRef, WAY_POLYS> refs;
    std::array<dtPolyRef, WAY_POLYS> parents;
    std::array<float, WAY_POLYS> costs;
    int count = 0;
    dtStatus const status = query.findPolysAroundCircle(start.ref, start.pos, WAY_RADIUS_YARDS, &filter, refs.data(),
                                                        parents.data(), costs.data(), &count, WAY_POLYS);
    if (dtStatusFailed(status) || !count)
        return false;
    if (stats)
        *stats = {count, dtStatusDetail(status, DT_OUT_OF_NODES) || dtStatusDetail(status, DT_BUFFER_TOO_SMALL)};

    struct Exit
    {
        dtPolyRef ref = 0;
        float at[3];
        float worth = -1.0e9f;
        bool open = false;
    };
    // How far from the attackers a place is, in the mean
    auto const off = [&](float const* at)
    {
        float sum = 0.0f;
        for (std::size_t i = 0; i < foeCount; ++i)
            sum += std::hypot(at[2] - foes[i].at.x, at[0] - foes[i].at.y);
        return sum / static_cast<float>(foeCount);
    };
    std::array<Exit, WAY_EXITS> best;
    auto const take = [&](Exit const& exit)
    {
        // One exit a polygon, the best first
        std::size_t i = 0;
        while (i < best.size() && best[i].ref != exit.ref)
            ++i;
        if (i == best.size())
            --i;
        if (best[i].worth >= exit.worth)
            return;
        best[i] = exit;
        for (; i > 0 && best[i].worth > best[i - 1].worth; --i)
            std::swap(best[i], best[i - 1]);
    };
    dtNavMesh const* const mesh = query.getAttachedNavMesh();
    for (int i = 0; i < count; ++i)
    {
        dtMeshTile const* tile = nullptr;
        dtPoly const* poly = nullptr;
        mesh->getTileAndPolyByRefUnsafe(refs[i], &tile, &poly);
        if (poly->getType() != DT_POLYTYPE_GROUND)
            continue;
        float centre[3] = {0.0f, 0.0f, 0.0f};
        for (int v = 0; v < poly->vertCount; ++v)
            dtVmad(centre, centre, &tile->verts[poly->verts[v] * 3], 1.0f / poly->vertCount);
        Exit inside;
        inside.ref = refs[i];
        dtVcopy(inside.at, centre);
        // The end of a bay: no farther than here
        inside.worth = std::min(off(centre), off(centre) + WAY_RUN_YARDS - costs[i]);
        take(inside);
        for (int v = 0; v < poly->vertCount; ++v)
        {
            if (!poly->neis[v])
                continue;
            float const* const a = &tile->verts[poly->verts[v] * 3];
            float const* const b = &tile->verts[poly->verts[(v + 1) % poly->vertCount] * 3];
            Exit exit;
            exit.ref = refs[i];
            exit.open = true;
            dtVlerp(exit.at, a, b, 0.5f);
            if (dtVdist2D(exit.at, start.pos) < WAY_RADIUS_YARDS)
                continue;
            exit.worth = off(exit.at) + WAY_RUN_YARDS - costs[i];
            take(exit);
        }
    }

    float bestWorth = -1.0e9f;
    for (Exit const& exit : best)
    {
        if (!exit.ref)
            continue;
        std::array<dtPolyRef, WAY_CORRIDOR> corridor;
        int polys = 0;
        if (dtStatusFailed(query.getPathFromDijkstraSearch(exit.ref, corridor.data(), &polys, WAY_CORRIDOR)) ||
            !polys || corridor[polys - 1] != exit.ref)
            continue;
        std::array<Opening, WAY_CORRIDOR> openings;
        bool open = true;
        for (int c = 0; c + 1 < polys && open; ++c)
            open = OpeningOf(*mesh, corridor[c], corridor[c + 1], openings[c]);
        if (!open)
            continue;
        Steering::FlightWay found;
        Straighten(start.pos, openings.data(), polys - 1, exit.at, found);
        float last[3];
        dtVcopy(last, start.pos);
        float yards = 0.0f;
        float closeness = 0.0f;
        for (std::size_t i = 0; i < found.count; ++i)
        {
            float const at[3] = {found.points[i].y, 0.0f, found.points[i].x};
            yards += dtVdist2D(last, at);
            closeness = std::max(closeness, filter.Near(last, at));
            dtVcopy(last, at);
        }
        float const left = WAY_RUN_YARDS - yards;
        float const worth = off(last) + (exit.open ? left : std::min(0.0f, left)) - closeness * WAY_FOE_COST;
        if (worth <= bestWorth)
            continue;
        bestWorth = worth;
        way = found;
        way.open = exit.open;
    }
    return way.count != 0;
}
}  // namespace FleeRules

#endif
