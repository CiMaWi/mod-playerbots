/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "GroupPlaces.h"

#include <algorithm>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "Map.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "ReachCounter.h"
#include "ThreadCheck.h"
#include "Transport.h"
#include "WaypointMovementGenerator.h"
#include "WorldSession.h"

namespace
{
struct Entry
{
    ObjectGuid guid;
    FollowFar::Seen seen;
};

// Sorted by guid; rebuilt in place every world tick (its capacity stays)
std::vector<Entry> entries;

bool ByGuid(Entry const& entry, ObjectGuid guid) { return entry.guid < guid; }

// A grouped player (its battleground raid or its own group), or a real one: a bot's master need not be grouped. A far
// teleport takes a player out of the world until it arrives; it stays listed, being teleported
bool IsListed(Player* player)
{
    if (!player->IsInWorld() && !player->IsBeingTeleportedFar())
        return false;
    if (player->GetGroup() || player->GetOriginalGroup())
        return true;
    WorldSession* const session = player->GetSession();
    return session && !session->IsHeadless();
}
}  // namespace

FollowFar::Seen GroupPlaces::SeenOf(Unit* unit)
{
    FollowFar::Seen seen;
    Player* const player = unit->ToPlayer();
    Map const* const map = unit->FindMap();
    Transport const* const vessel = unit->GetTransport();
    seen.known = true;
    seen.inWorld = unit->IsInWorld();
    seen.teleporting = player && player->IsBeingTeleported();
    seen.instanced = map && map->Instanceable();
    seen.alive = unit->IsAlive();
    seen.ghost = player && player->HasPlayerFlag(PLAYER_FLAGS_GHOST);
    seen.flying = unit->HasUnitState(UNIT_STATE_IN_FLIGHT);
    seen.airborne = unit->IsFalling() || unit->GetMotionMaster()->IsArcInFlight();
    seen.instance = unit->GetInstanceId();
    seen.vessel = vessel ? vessel->GetGUID().GetRawValue() : 0;
    seen.counter = unit->GetGUID().GetCounter();
    seen.at = {unit->GetMapId(), unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ(), true};
    // The flight's end: the taxi path's last node, when it lies on the flyer's map
    MotionMaster* const motion = unit->GetMotionMaster();
    if (seen.flying && player && motion && motion->GetCurrentMovementGeneratorType() == FLIGHT_MOTION_TYPE)
    {
        TaxiPathNodeList const& nodes = static_cast<FlightPathMovementGenerator*>(motion->top())->GetPath();
        if (!nodes.empty() && nodes.back() && nodes.back()->mapid == unit->GetMapId())
        {
            TaxiPathNodeEntry const* const end = nodes.back();
            seen.flightEnd = {end->mapid, end->x, end->y, end->z, true};
        }
    }
    return seen;
}

void GroupPlaces::Update()
{
    PLAYERBOT_CHECK_WORLD_THREAD("GroupPlaces::Update");
    entries.clear();
    {
        std::shared_lock<std::shared_mutex> const lock(*HashMapHolder<Player>::GetLock());
        for (auto const& [guid, player] : ObjectAccessor::GetPlayers())
            if (player && IsListed(player))
                entries.push_back({guid, SeenOf(player)});
    }
    std::sort(entries.begin(), entries.end(), [](Entry const& a, Entry const& b) { return a.guid < b.guid; });
}

std::optional<GroupPlaces::Place> GroupPlaces::PlaceOf(Player const* viewer, ObjectGuid member)
{
    if (!viewer || member.IsEmpty())
        return std::nullopt;
    // Within the reach the unit itself (a lookup in a chunk task finds nothing beyond it, MC16); the reach is the
    // same test at every chunk setting
    if (viewer->IsInWorld())
        if (Unit* const live = ObjectAccessor::GetUnit(*viewer, member);
            live && live->IsInWorld() && !ReachCounter::Far(*viewer, *live))
            return Place{SeenOf(live), live};
    auto const it = std::lower_bound(entries.begin(), entries.end(), member, ByGuid);
    if (it == entries.end() || it->guid != member)
        return std::nullopt;
    return Place{it->seen, nullptr};
}

std::size_t GroupPlaces::Listed() { return entries.size(); }
