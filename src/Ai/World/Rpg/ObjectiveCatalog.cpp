/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
#include "ObjectiveCatalog.h"

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "Log.h"
#include "ObjectMgr.h"
#include "ObjectiveCatalogRules.h"
#include "ObjectiveStateRules.h"
#include "QuestDef.h"
#include "RaceMgr.h"
#include "RouteRules.h"
#include "RouteService.h"
#include "SharedDefines.h"
#include "SpellMgr.h"
#include "StringFormat.h"
#include "ThreadCheck.h"
#include "TravelGraph.h"
#include "TravelMgr.h"

namespace
{
using namespace Objectives;

struct AreaFacts
{
    std::optional<Flaw> flaw;
    std::array<float, MAX_POINTS> radius{};
    std::vector<Source> sources;
    std::uint32_t ways{0};     // searched
    std::uint32_t wayless{0};  // of them, without a route
};

// Written on the world thread before any bot runs (the ways: read there only)
std::array<AreaFacts, AREA_COUNT> _areas;

// A search still to run: from the side's flight master to a place of the area
struct Way
{
    Area area;
    std::uint8_t side;
    TravelRoute::Point from;
    TravelRoute::Point to;
    char const* word;
};
std::vector<Way> _ways;  // world thread only
std::size_t _nextWay = 0;
bool _loaded = false;

struct LoadedWorld
{
    float RadiusOf(std::uint32_t entry) const
    {
        GameObjectTemplate const* const object = sObjectMgr->GetGameObjectTemplate(entry);
        return object && object->type == GAMEOBJECT_TYPE_CAPTURE_POINT ? static_cast<float>(object->capturePoint.radius)
                                                                       : 0.0f;
    }

    std::optional<QuestFacts> QuestOf(std::uint32_t id) const
    {
        Quest const* const quest = sObjectMgr->GetQuestTemplate(id);
        if (!quest)
            return std::nullopt;
        std::uint32_t const races = quest->GetAllowableRaces();
        return QuestFacts{.alliance = !races || (races & sRaceMgr->GetAllianceRaceMask()),
                          .horde = !races || (races & sRaceMgr->GetHordeRaceMask()),
                          .daily = quest->IsDaily(),
                          .minLevel = quest->GetMinLevel()};
    }

    std::optional<TriggerFacts> TriggerOf(std::uint32_t id) const
    {
        AreaTrigger const* const trigger = sObjectMgr->GetAreaTrigger(id);
        return trigger ? std::optional<TriggerFacts>({trigger->map, trigger->x, trigger->y}) : std::nullopt;
    }

    bool HasObject(std::uint32_t entry) const { return sObjectMgr->GetGameObjectTemplate(entry); }
    bool HasCreature(std::uint32_t entry) const { return sObjectMgr->GetCreatureTemplate(entry); }
    bool HasSpell(std::uint32_t id) const { return sSpellMgr->GetSpellInfo(id); }
};

// The spawns of every Carry area's source object, one pass over the world's objects
void FindSources()
{
    for (auto const& [spawnId, object] : sObjectMgr->GetAllGOData())
        for (AreaRow const& row : AREAS)
            if (row.load.source && object.id == row.load.source && object.mapid == row.map)
                if (std::vector<Source>& sources = _areas[static_cast<std::size_t>(row.area)].sources;
                    sources.size() < MAX_SOURCES)
                    sources.push_back({object.posX, object.posY, object.posZ});
}

// The side's flight master in the zone nearest to the place
std::optional<TravelRoute::Point> MasterNear(std::uint32_t zone, std::uint8_t side, TravelRoute::Point const& to)
{
    std::optional<TravelRoute::Point> best;
    float bestYards = std::numeric_limits<float>::max();
    for (auto const& [entry, master] : sTravelMgr.GetFlightMasters(static_cast<TeamId>(side)))
    {
        if (master.zoneId != zone || master.pos.GetMapId() != to.mapId)
            continue;
        TravelRoute::Point const from{master.pos.GetMapId(), master.pos.GetPositionX(), master.pos.GetPositionY(),
                                      master.pos.GetPositionZ()};
        if (float const yards = TravelRoute::Distance(from, to); yards < bestYards)
        {
            best = from;
            bestYards = yards;
        }
    }
    return best;
}

void AddWay(AreaRow const& row, std::uint8_t side, float x, float y, float z, char const* word)
{
    TravelRoute::Point const to{row.map, x, y, z};
    if (std::optional<TravelRoute::Point> const from = MasterNear(row.zone, side, to))
        _ways.push_back({row.area, side, *from, to, word});
}
}  // namespace

void ObjectiveCatalog::Load()
{
    PLAYERBOT_CHECK_WORLD_THREAD("ObjectiveCatalog::Load");
    LoadedWorld const world;
    std::uint32_t usable = 0;
    for (AreaRow const& row : AREAS)
    {
        AreaFacts& facts = _areas[static_cast<std::size_t>(row.area)];
        facts = {};
        for (std::size_t at = 0; at < row.points.size() && at < MAX_POINTS; ++at)
            facts.radius[at] = world.RadiusOf(row.points[at].entry);
        facts.flaw = FlawOf(row, world);
        if (facts.flaw)
        {
            LOG_ERROR("playerbots", "Outdoor PvP objectives: {} is not usable, its {} {} does not hold", row.word,
                      facts.flaw->word, facts.flaw->id);
            continue;
        }
        ++usable;
        for (std::uint8_t side : {SIDE_ALLIANCE, SIDE_HORDE})
        {
            for (Point const& point : row.points)
                AddWay(row, side, point.FootX(), point.FootY(), point.FootZ(), point.word);
            if (Depot const& depot = row.depots[side]; depot.trigger)
                AddWay(row, side, depot.x, depot.y, depot.z, "depot");
        }
    }
    _loaded = true;
    FindSources();
    LOG_INFO("server.loading", "Outdoor PvP objectives: {} of {} areas usable", usable, AREA_COUNT);
}

void ObjectiveCatalog::TryResolve()
{
    if (_nextWay >= _ways.size() || !TravelGraph::Instance().IsReady())
        return;
    PLAYERBOT_CHECK_WORLD_THREAD("ObjectiveCatalog::TryResolve");
    Way const& way = _ways[_nextWay++];
    AreaFacts& facts = _areas[static_cast<std::size_t>(way.area)];
    // A walk: no taxi node known, no hearthstone, no flying
    TravelRoute::Snapshot traveller;
    traveller.position = way.from;
    traveller.team = way.side;
    traveller.level = RowOf(way.area).minLevel;
    TravelRoute::Result const result =
        TravelRoute::Search(TravelGraph::Instance(), TravelRoute::Request(traveller, way.to), TravelRoute::StuckEdges(),
                            TravelRoute::ConfiguredParams());
    ++facts.ways;
    if (!result.ok)
    {
        ++facts.wayless;
        LOG_ERROR("playerbots", "Outdoor PvP objectives: no way to {} {} from the {} flight master",
                  RowOf(way.area).word, way.word, way.side == SIDE_ALLIANCE ? "alliance" : "horde");
    }
    if (_nextWay == _ways.size())
        for (AreaRow const& row : AREAS)
            LOG_INFO("playerbots", "Outdoor PvP objectives: {}", Text(row.area));
}

bool ObjectiveCatalog::Usable(Area area)
{
    return _loaded && area < Area::Count && !_areas[static_cast<std::size_t>(area)].flaw;
}

float ObjectiveCatalog::RadiusOf(Area area, std::size_t point)
{
    return area < Area::Count && point < MAX_POINTS ? _areas[static_cast<std::size_t>(area)].radius[point] : 0.0f;
}

std::vector<Source> const& ObjectiveCatalog::SourcesOf(Area area)
{
    static std::vector<Source> const none;
    return area < Area::Count ? _areas[static_cast<std::size_t>(area)].sources : none;
}

std::string ObjectiveCatalog::Text(Area area)
{
    AreaFacts const& facts = _areas[static_cast<std::size_t>(area)];
    if (facts.flaw)
        return Acore::StringFormat("{} not usable ({} {})", RowOf(area).word, facts.flaw->word, facts.flaw->id);
    return Acore::StringFormat("{} {}, {} of {} ways found", RowOf(area).word, _loaded ? "usable" : "not loaded",
                               facts.ways - facts.wayless, facts.ways);
}
