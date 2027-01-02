/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The node targets' spawns (questing WQ13, questing-2 QS23): a continent spawn's row, taken in the quest index's gather
// (PlannerQuests.cpp), and the post of the node targets' build from them; and the tier's closed places left out of the
// quest gather and the field spawns (global progression GP8). Apart from PlannerQuests.cpp since landing WQL5a
// (consolidation CS37's line ceiling).

#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "DBCStores.h"
#include "GatherRules.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "PlannerIndexViews.h"
#include "PlannerIndexes.h"
#include "PlannerPool.h"
#include "PlannerQuestInternal.h"
#include "PlannerService.h"
#include "PoolMgr.h"

namespace Planner
{
namespace
{
// WQ13: one level of a spawn's pool chain (GatherNodeMgr.cpp's LevelOf, for creatures too)
template <class T>
Gather::PoolLevel FieldPoolLevel(PoolGroup<T> const& group, uint32 maxLimit, uint32 member)
{
    Gather::PoolLevel level;
    level.maxLimit = maxLimit;
    level.equalMembers = static_cast<uint32>(group.GetEqualChanced().size());
    for (PoolObject const& object : group.GetExplicitlyChanced())
    {
        level.explicitSum += object.chance;
        if (object.guid == member)
            level.chance = object.chance;
    }
    return level;
}

// WQ13: the share of the time a spawn stands, over its pool and the mother pools above it (Gather::PoolShare, as the
// gather nodes count it); 1 outside a pool
template <class T>
float FieldPoolShare(ObjectGuid::LowType spawnId)
{
    uint32 poolId = sPoolMgr->IsPartOfAPool<T>(spawnId);
    if (!poolId)
        return 1.0f;
    PoolGroup<T> const* group = nullptr;
    if constexpr (std::is_same_v<T, Creature>)
        group = sPoolMgr->GetPoolCreatureGroup(poolId);
    else
        group = sPoolMgr->GetPoolGameObjectGroup(poolId);
    PoolTemplateData const* data = sPoolMgr->GetPoolTemplate(poolId);
    if (!group || !data)
        return 1.0f;
    std::vector<Gather::PoolLevel> chain{FieldPoolLevel(*group, data->MaxLimit, spawnId)};
    while (chain.size() < Gather::POOL_DEPTH)
    {
        uint32 const mother = sPoolMgr->IsPartOfAPool<::Pool>(poolId);
        PoolGroup<::Pool> const* motherGroup = mother ? sPoolMgr->GetPoolPoolGroup(mother) : nullptr;
        PoolTemplateData const* motherData = mother ? sPoolMgr->GetPoolTemplate(mother) : nullptr;
        if (!motherGroup || !motherData)
            break;
        chain.push_back(FieldPoolLevel(*motherGroup, motherData->MaxLimit, poolId));
        poolId = mother;
    }
    return Gather::PoolShare(chain);
}

bool OnContinent(uint32 mapId)
{
    MapEntry const* map = sMapStore.LookupEntry(mapId);
    return map && map->IsContinent();
}
}  // namespace

// WQ13: a continent's creature spawn for the node targets
std::optional<FieldSpawn> FieldCreature(ObjectGuid::LowType guid, CreatureData const& data, SpawnEntry const& one)
{
    if (!OnContinent(data.mapid) || !sObjectMgr->GetCreatureTemplate(one.entry))
        return std::nullopt;
    FieldSpawn spawn;
    spawn.kind = FieldKind::Creature;
    spawn.entry = one.entry;
    spawn.mapId = data.mapid;
    spawn.x = data.posX;
    spawn.y = data.posY;
    spawn.z = data.posZ;
    spawn.respawnSecs = data.spawntimesecs;
    spawn.share = FieldPoolShare<Creature>(guid) * one.chance;
    spawn.guid = guid;
    return spawn;
}

// WQ13: a continent's object spawn for the node targets; a respawn of 0 or less (spawned by a script) is none
std::optional<FieldSpawn> FieldObject(ObjectGuid::LowType guid, GameObjectData const& data, SpawnEntry const& one)
{
    if (!OnContinent(data.mapid) || !sObjectMgr->GetGameObjectTemplate(one.entry))
        return std::nullopt;
    FieldSpawn spawn;
    spawn.kind = FieldKind::Object;
    spawn.entry = one.entry;
    spawn.mapId = data.mapid;
    spawn.x = data.posX;
    spawn.y = data.posY;
    spawn.z = data.posZ;
    spawn.respawnSecs = data.spawntimesecs > 0 ? static_cast<uint32>(data.spawntimesecs) : 0;
    spawn.share = FieldPoolShare<GameObject>(guid) * one.chance;
    spawn.guid = guid;
    return spawn;
}

void LeaveOutClosedPlaces(QuestGather& input, std::vector<FieldSpawn>& fields)
{
    ContentLocks::LockSet const& locks = ContentLocks::Current();
    ZoneAt const zoneAt = [](uint32 mapId, float x, float y, float z)
    {
        uint32 zone = 0;
        uint32 area = 0;
        return ResolveArea(mapId, x, y, z, zone, area) ? zone : 0u;
    };
    QuestLeftOut const closed = LeaveOutClosed(input, locks, zoneAt);
    std::size_t const leftFields = ContentLocks::LeaveOutClosed(
        fields, locks, [&zoneAt](FieldSpawn const& spawn) { return zoneAt(spawn.mapId, spawn.x, spawn.y, spawn.z); });
    if (!locks.Empty())
        LOG_INFO("server.loading",
                 "Quest index: tier {}: left out in closed places {} giver and ender spawns, {} target spawns, {} "
                 "source spawns, {} POIs, {} area triggers, {} field spawns",
                 locks.tier, closed.places, closed.targets, closed.sources, closed.pois, closed.triggers, leftFields);
}

void PostNodeTargetsBuild(std::shared_ptr<std::vector<FieldSpawn>> spawns)
{
    bool const posted = Pool().Post([spawns = std::move(spawns)] { BuildNodeTargets(*spawns); });  // never throws
    if (!posted)
        LOG_ERROR("server.loading", "Quest node targets: the planner pool is not running; not built");
}
}  // namespace Planner
