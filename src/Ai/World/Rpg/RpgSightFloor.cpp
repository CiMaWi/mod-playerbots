/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RpgSightFloor.h"

#include <algorithm>
#include <chrono>
#include <string>

#include "Creature.h"
#include "DBCStores.h"
#include "GameObject.h"
#include "Log.h"
#include "Map.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "RpgNavMeshSnap.h"
#include "StringFormat.h"

namespace
{
// How far round the bot `route sight` looks for its target
constexpr float PROBE_YARDS = 100.0f;
// Points per `[Probe]` line
constexpr std::size_t PROBE_POINTS_PER_LINE = 20;

std::array<float, 3> PlaceOf(PathRegion::Point const& point) { return {point.at.x, point.at.y, point.at.z}; }

void LogPoints(std::string const& name, char const* kind, std::vector<PathRegion::Point> const& points)
{
    for (std::size_t first = 0; first < points.size(); first += PROBE_POINTS_PER_LINE)
    {
        std::string line;
        std::size_t const last = std::min(points.size(), first + PROBE_POINTS_PER_LINE);
        for (std::size_t i = first; i < last; ++i)
            line += Acore::StringFormat(" {:.2f},{:.2f},{:.2f}{}", points[i].at.x, points[i].at.y, points[i].at.z,
                                        points[i].ref ? "" : "*");
        LOG_INFO("playerbots", "[Probe] {} sight {} {}:{}", name, kind, first / PROBE_POINTS_PER_LINE, line);
    }
}
}  // namespace

namespace SightFloor
{
Live Of(WorldObject const* object, float botSize, float callerYards)
{
    Live live;
    float const x = object->GetPositionX();
    float const y = object->GetPositionY();
    float const z = object->GetPositionZ();
    float const facing = object->GetOrientation();
    if (Unit const* const unit = object->ToUnit())
    {
        live.target = StandRules::ForCreature(x, y, z, facing, unit->GetCombatReach(), botSize, callerYards);
        live.body.creature = true;
        live.body.height = unit->GetCollisionHeight();
        live.body.reach = unit->GetCombatReach();
        return live;
    }
    GameObject const* const go = object->ToGameObject();
    GameObjectTemplate const* const info = go ? go->GetGOInfo() : nullptr;
    GameObjectDisplayInfoEntry const* const display =
        info ? sGameObjectDisplayInfoStore.LookupEntry(info->displayId) : nullptr;
    if (display)
    {
        float const scale = go->GetObjectScale();
        live.body.box = {display->minX * scale, display->minY * scale, display->minZ * scale,
                         display->maxX * scale, display->maxY * scale, display->maxZ * scale};
    }
    if (go)
    {
        G3D::Quat const& turn = go->GetWorldRotation();
        live.body.rotation[0] = turn.x;
        live.body.rotation[1] = turn.y;
        live.body.rotation[2] = turn.z;
        live.body.rotation[3] = turn.w;
    }
    // a spell focus is measured centre to centre (its target holds no box), its body is its display's like any other's
    if (!info || info->type == GAMEOBJECT_TYPE_SPELL_FOCUS)
    {
        live.target = StandRules::ForFocus(x, y, z, facing, callerYards);
        live.body.forge = info && info->spellFocus.focusId == StandRules::FORGE_FOCUS;
    }
    else
        live.target = StandRules::ForObject(x, y, z, facing, info->type, display ? &live.body.box : nullptr,
                                            live.body.rotation, go->GetObjectSize(), botSize, callerYards);
    live.body.radius = StandRules::LeastAcross(live.target);
    return live;
}

float EyeOnFoot(Unit const* unit) { return CollisionHeightOf(unit->GetNativeDisplayId(), unit->GetObjectScale()); }

float CollisionHeightOf(uint32 displayId, float scale)
{
    CreatureDisplayInfoEntry const* const display = sCreatureDisplayInfoStore.LookupEntry(displayId);
    CreatureModelDataEntry const* const model =
        display ? sCreatureModelDataStore.LookupEntry(display->ModelId) : nullptr;
    float const height = model ? scale * model->CollisionHeight * model->Scale * display->scale : 0.0f;
    return height == 0.0f ? DEFAULT_COLLISION_HEIGHT * scale : height;
}

bool Sees(Map* map, uint32 phaseMask, StandRules::Target const& target, Body const& body, float eye,
          std::array<float, 3> const& place)
{
    if (!map)
        return false;
    std::array<float, 3> const feet{target.x, target.y, target.z};
    std::array<float, 3> const from{place[0], place[1], place[2] + eye};
    if (body.creature)
    {
        std::array<float, 3> const aim = StandRules::CreatureAim(feet, body.height, body.reach, from);
        return map->isInLineOfSight(from[0], from[1], from[2], aim[0], aim[1], aim[2], phaseMask,
                                    LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::M2);
    }
    std::array<float, 3> const aim =
        StandRules::ObjectAim(feet, StandRules::FloorZ(target), &body.box, body.rotation, body.radius, from);
    return map->isInLineOfSight(from[0], from[1], from[2], aim[0], aim[1], aim[2], phaseMask, LINEOFSIGHT_CHECK_VMAP,
                                VMAP::ModelIgnoreFlags::M2);
}

Floor Build(Map* map, uint32 phaseMask, StandRules::Target const& target, Body const& body,
            StandRules::Ring const& ring, float eye, std::array<float, 3> const* own, float offsetX, float offsetY,
            std::vector<PathRegion::Point>* blind)
{
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "sight_floor") : nullptr);
    Floor floor;
    if (!map)
        return floor;
    std::vector<PathRegion::Point> const grid = PathGenerator::FloorPoints(
        map, NavMeshSnap::RegionOf(target, ring, {}), StandRules::SIGHT_GRID_YARDS, offsetX, offsetY);
    auto const sees = [&](std::array<float, 3> const& place) { return Sees(map, phaseMask, target, body, eye, place); };
    PathRegion::Point ownPoint;
    if (own)
        ownPoint.at = G3D::Vector3((*own)[0], (*own)[1], (*own)[2]);
    floor.seen =
        StandRules::SightedFloor(grid, own ? &ownPoint : nullptr, target, ring, PlaceOf, sees, floor.asked, blind);
    return floor;
}

void Probe(Player* bot, uint32 entry, bool object)
{
    std::string const name = bot->GetName();
    WorldObject* const found = object ? static_cast<WorldObject*>(bot->FindNearestGameObject(entry, PROBE_YARDS))
                                      : static_cast<WorldObject*>(bot->FindNearestCreature(entry, PROBE_YARDS));
    if (!found)
    {
        LOG_INFO("playerbots", "[Route] {} sight done: refused, no {} {} within {:.0f} yd", name, object ? "go" : "npc",
                 entry, PROBE_YARDS);
        return;
    }
    GameObject const* const go = found->ToGameObject();
    bool const focus = go && go->GetGOInfo()->type == GAMEOBJECT_TYPE_SPELL_FOCUS;
    Live live = Of(found, bot->GetObjectSize(), focus ? StandRules::FOCUS_YARDS : INTERACTION_DISTANCE);
    if (go)
        live.target.lift = NavMeshSnap::ObjectLift(bot->GetMap(), live.target);
    StandRules::Ring const ring = StandRules::WholeRing(live.target);
    float const eye = EyeOnFoot(bot);
    std::array<float, 3> const own{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    std::vector<PathRegion::Point> blind;
    auto const started = std::chrono::steady_clock::now();
    Floor const floor =
        Build(bot->GetMap(), bot->GetPhaseMask(), live.target, live.body, ring, eye, &own, 0.0f, 0.0f, &blind);
    double const us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
    LogPoints(name, "seen", floor.seen);
    LogPoints(name, "blind", blind);
    auto const isOwn = [](PathRegion::Point const& point) { return !point.ref; };
    char const* const ownWord = std::any_of(floor.seen.begin(), floor.seen.end(), isOwn) ? "seen"
                                : std::any_of(blind.begin(), blind.end(), isOwn)         ? "blind"
                                                                                         : "outside";
    char const* const body = live.body.creature ? "creature" : StandRules::UsableBox(live.body.box) ? "box" : "sphere";
    char const* const verdict = !floor.seen.empty() ? "" : (live.body.forge ? ", forge: ring kept" : ", not used");
    uint32 const spawn = go ? go->GetSpawnId() : found->ToCreature()->GetSpawnId();
    LOG_INFO("playerbots",
             "[Route] {} sight done: {} {} spawn {} at ({:.2f}, {:.2f}, {:.2f}) floor {:.2f}, body {}, ring "
             "{:.2f}-{:.2f}, band {:.2f}, bot size {:.2f}; asked {}, seen {}, own {}, eye {:.2f}, collision {:.2f}, "
             "mounted {}, {:.1f} us{}",
             name, object ? "go" : "npc", entry, spawn, live.target.x, live.target.y, live.target.z,
             StandRules::FloorZ(live.target), body, ring.least, ring.greatest, StandRules::BandYards(live.target),
             bot->GetObjectSize(), floor.asked, floor.seen.size(), ownWord, eye, bot->GetCollisionHeight(),
             bot->IsMounted() ? 1 : 0, us, verdict);
}
}  // namespace SightFloor
