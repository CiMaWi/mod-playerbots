/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "FightCircles.h"

#include <map>
#include <mutex>
#include <utility>

#include "FightCircleMesh.h"
#include "Log.h"
#include "MMapMgr.h"
#include "Map.h"
#include "PerfMonitor.h"
#include "Player.h"

namespace FightCircles
{
namespace
{
using FightCoverRules::Cell;

// The work of one call
constexpr std::size_t POLYS_STEP = 256;
constexpr std::size_t LINKS_STEP = 32;   // each looks at every wall
constexpr std::size_t POINTS_STEP = 24;  // of a ring, asked for the floor under them
constexpr std::size_t RAYS_STEP = 4;
constexpr float OFF_FLOOR_SHARE = 0.1f;  // a ring with more of its points in a wall is none

constexpr std::uint32_t MAP_DALARAN_SEWERS = 617;
constexpr std::uint32_t MAP_RING_OF_VALOR = 618;

enum class Phase : std::uint8_t
{
    Walls,
    Lines,
    Rings,
    Done
};

struct Found
{
    std::mutex lock;
    Phase phase = Phase::Walls;
    FightCircleMesh::Cursor cursor;
    FightCircleRules::Search search;
    std::size_t ring = 0;
    std::size_t point = 0;
    std::size_t off = 0;
    std::size_t pair = 0;
    std::size_t hidden = 0;
    std::vector<FightCircleRules::Ring> good;
    Rings rings;
};

// The entries are never removed, so a pointer to one stays good
Found& FoundOf(std::uint32_t mapId)
{
    static std::mutex lock;
    static std::map<std::uint32_t, std::unique_ptr<Found>> maps;
    std::lock_guard<std::mutex> const guard(lock);
    std::unique_ptr<Found>& found = maps[mapId];
    if (!found)
        found = std::make_unique<Found>();
    return *found;
}

// Ring of Valor's obstacles move; the Sewers were not measured
bool Searched(Player const* bot)
{
    return bot->InArena() && bot->GetMapId() != MAP_RING_OF_VALOR && bot->GetMapId() != MAP_DALARAN_SEWERS;
}

// The walls of the map's models alone: a door is no obstacle, and it moves
bool Sees(Player* bot, Cell const& from, Cell const& to)
{
    float const eye = bot->GetCollisionHeight();
    return bot->GetMap()->isInLineOfSight(from.x, from.y, from.z + eye, to.x, to.y, to.z + eye, bot->GetPhaseMask(),
                                          LINEOFSIGHT_CHECK_VMAP, VMAP::ModelIgnoreFlags::M2);
}

// One ring: its points on the floor, then the sight across it. True: it is judged
bool Judge(Player* bot, Found& found, dtNavMeshQuery const& query, dtQueryFilter const& filter)
{
    FightCircleRules::Ring const& ring = found.search.rings[found.ring];
    if (found.point < ring.at.size())
    {
        std::size_t const end = std::min(found.point + POINTS_STEP, ring.at.size());
        for (; found.point < end; ++found.point)
            found.off += !FightCircleMesh::OnFloor(query, filter, ring.at[found.point]);
        return false;
    }
    if (static_cast<float>(found.off) > OFF_FLOOR_SHARE * static_cast<float>(ring.at.size()))
        return true;
    for (std::size_t i = 0; i < RAYS_STEP && found.pair < FightCircleRules::HIDE_PAIRS; ++i, ++found.pair)
    {
        float const along =
            ring.round * 0.5f * static_cast<float>(found.pair) / static_cast<float>(FightCircleRules::HIDE_PAIRS);
        found.hidden += !Sees(bot, ring.On(along), ring.On(along + ring.round * 0.5f));
    }
    if (found.pair < FightCircleRules::HIDE_PAIRS)
        return false;
    if (found.hidden >= FightCircleRules::HIDES_LEAST)
        found.good.push_back(ring);
    return true;
}

void Advance(Player* bot, Found& found)
{
    MMapData& data = bot->GetMap()->GetMapCollisionData().GetMMapData();
    dtNavMesh const* const mesh = data.GetNavMesh();
    dtNavMeshQuery const* const query = data.GetNavMeshQuery();
    // The bots' own floor (PathGenerator::FloorPoints)
    dtQueryFilter filter;
    filter.setIncludeFlags(MMAP::CORNER_FLOOR_INCLUDE);
    filter.setExcludeFlags(MMAP::CORNER_FLOOR_EXCLUDE);
    if (!mesh || !query)
        return;
    switch (found.phase)
    {
        case Phase::Walls:
            if (FightCircleMesh::Read(*mesh, filter, found.cursor, POLYS_STEP, found.search.walls))
                found.phase = Phase::Lines;
            if (found.search.walls.size() > FightCircleRules::WALLS_MAX)
            {
                LOG_ERROR("playerbots", "Circling: map {} has more than {} walls, no obstacle is taken there",
                          bot->GetMapId(), FightCircleRules::WALLS_MAX);
                found.search = {};
                found.phase = Phase::Lines;
            }
            break;
        case Phase::Lines:
            if (FightCircleRules::Trace(found.search, LINKS_STEP))
                found.phase = Phase::Rings;
            break;
        case Phase::Rings:
            if (found.ring < found.search.rings.size())
            {
                if (Judge(bot, found, *query, filter))
                {
                    ++found.ring;
                    found.point = found.off = found.pair = found.hidden = 0;
                }
                break;
            }
            LOG_INFO("playerbots", "Circling: map {} has {} obstacles to go round", bot->GetMapId(), found.good.size());
            found.rings = std::make_shared<std::vector<FightCircleRules::Ring> const>(std::move(found.good));
            found.search = {};
            found.phase = Phase::Done;
            break;
        case Phase::Done:
            break;
    }
}
}  // namespace

Rings Of(Player* bot)
{
    if (!Searched(bot))
        return nullptr;
    Found& found = FoundOf(bot->GetMapId());
    std::unique_lock<std::mutex> const guard(found.lock, std::try_to_lock);
    if (!guard.owns_lock())
        return nullptr;
    if (found.phase != Phase::Done)
    {
        PerfMonitorScope const scope(
            PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "steering circle search") : nullptr);
        Advance(bot, found);
    }
    return found.rings;
}
}  // namespace FightCircles
