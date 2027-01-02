/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RouteService.h"

#include <algorithm>
#include <chrono>

#include "BattlefieldMgr.h"
#include "BotMotion.h"
#include "BotTraitMgr.h"
#include "CheckMountStateAction.h"
#include "DBCStructure.h"
#include "FlightMap.h"
#include "GameObjectData.h"
#include "Group.h"
#include "Log.h"
#include "NewRpgOutdoorPvP.h"
#include "ObjectMgr.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "SpellHistory.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "StartingHistoryRules.h"
#include "StringFormat.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "World.h"
#include "WorldConfig.h"
#include "WorldTravelConfig.h"

namespace TravelRoute
{
namespace
{
constexpr uint32 SPELL_HEARTHSTONE = 8690;
constexpr float FLY_BASE_SPEED = 7.0f;  // yd/s: the core's base flight speed, a flying mount's bonus on top

static_assert(TAXI_MASK_SIZE == TaxiMaskSize, "the snapshot's taxi mask has PlayerTaxi's layout");

// On a worker: PerfMonitor rows record from any thread (one shard per thread)
void RecordPerf(std::uint64_t searchUs, std::uint64_t waitUs, std::uint32_t flightSearches, float flightMicros)
{
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "route search"))
        row->Record(searchUs);
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "route queue wait"))
        row->Record(waitUs);
    // One sample per flight search at the route's mean (the route keeps only their sum): its max is a route's mean
    if (flightSearches)
        if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, "flight search"))
            for (std::uint32_t i = 0; i < flightSearches; ++i)
                row->Record(static_cast<std::uint64_t>(flightMicros / static_cast<float>(flightSearches)));
}
}  // namespace

RouteService& RouteService::Instance()
{
    static RouteService service(TravelGraph::Instance(), StuckBook::Instance());
    return service;
}

Snapshot FillSnapshot(Player const* bot, std::uint32_t requestId)
{
    Snapshot snapshot;
    snapshot.requestId = requestId;
    snapshot.takenMs = getMSTime();
    snapshot.position = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    snapshot.team = bot->GetTeamId() == TEAM_HORDE ? 1 : 0;
    snapshot.level = bot->GetLevel();
    snapshot.raidGroup = bot->GetGroup() && bot->GetGroup()->isRaidGroup();
    snapshot.money = bot->GetMoney();
    snapshot.diveYards = BotMotion::DiveYardsOf(*bot).value_or(ANY_DIVE);
    // A flight, a teleport and a mount each cost an objective's load (outdoor-pvp-objectives WOP17): its carrier walks
    if (NewRpgOutdoorPvpAction::Carries(bot))
    {
        snapshot.runSpeed = bot->GetSpeed(MOVE_RUN);
        snapshot.swimSpeed = bot->GetSpeed(MOVE_SWIM);
        return snapshot;
    }
    for (uint32 node = 1; node <= TAXI_MASK_SIZE * 32; ++node)
        if (bot->m_taxi.IsTaximaskNodeKnown(node))
            snapshot.LearnTaxiNode(node);
    snapshot.talkFlight = TalkFlightOf(bot->getClass(), snapshot.team);
    snapshot.hasHearthstone = bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1);
    snapshot.hearth = {bot->m_homebindMapId, bot->m_homebindX, bot->m_homebindY, bot->m_homebindZ};
    snapshot.hearthCooldownMs = bot->GetSpellHistory()->GetRemainingCooldown(SPELL_HEARTHSTONE);
    for (Teleport& teleport : WithReagents(ClassTeleports(bot->getClass()), [bot](uint32 spell)
                                           { return bot->HasSpell(spell) && HasReagents(bot, spell); }))
    {
        teleport.cooldownMs = bot->GetSpellHistory()->GetRemainingCooldown(teleport.spell);
        snapshot.teleports.push_back(teleport);
    }
    snapshot.mounted = bot->IsMounted();
    // The bot's speed as it is (WT.23): a mounted bot's run speed has its mount in it; one on foot is planned on foot,
    // because travel walks are not proven to mount (the trip's walk_leg rows log mounted per leg)
    snapshot.runSpeed = bot->GetSpeed(MOVE_RUN);
    snapshot.swimSpeed = bot->GetSpeed(MOVE_SWIM);
    // Own flying (WU10): a flying mount and riding 225, on Northrend with Cold Weather Flying; never in an instance
    // or a battleground, nor in a battlefield's zone while its battle is on (Wintergrasp: not in the flight map)
    int32 const mountSpeed = CheckMountStateAction::FlyingMountSpeed(bot);
    if (mountSpeed > 0 && !bot->InBattleground() && !bot->GetMap()->Instanceable())
    {
        snapshot.flyOutland = CheckMountStateAction::RidingAllowsFlying(bot, FLY_MAP_OUTLAND);
        snapshot.flyNorthrend = CheckMountStateAction::RidingAllowsFlying(bot, FLY_MAP_NORTHREND);
        if (Battlefield const* battlefield = sBattlefieldMgr->GetBattlefieldToZoneId(bot->GetZoneId()))
            if (!battlefield->CanFlyIn())
                snapshot.flyOutland = snapshot.flyNorthrend = false;
        // Indoors, in water or in a WMO no-fly area (Dalaran's lie over flyable terrain): no fly leg from here
        snapshot.takeoffHere = !CheckMountStateAction::NoTakeoffHere(bot);
        bool const onFlyingMount = bot->IsMounted() && bot->HasIncreaseMountedFlightSpeedAura();
        snapshot.flySpeed = onFlyingMount ? bot->GetSpeed(MOVE_FLIGHT)
                                          : FLY_BASE_SPEED * (1.0f + static_cast<float>(mountSpeed) / 100.0f);
        std::shared_ptr<FlightRules::FlightMapSet const> const maps = Planner::FlightMaps();
        uint32 const guid = bot->GetGUID().GetCounter();
        snapshot.flightStyle =
            FlightRules::BotFlightStyle(BotTraitMgr::instance().Trait(guid, TraitRules::Trait::Caution), guid,
                                        maps ? maps->params : FlightRules::FlightParams{});
    }
    return snapshot;
}

bool HasReagents(Player const* bot, std::uint32_t spell)
{
    SpellInfo const* info = sSpellMgr->GetSpellInfo(spell);
    if (!info)
        return false;
    for (uint8 i = 0; i < MAX_SPELL_REAGENTS; ++i)
        if (info->Reagent[i] > 0 && !bot->HasItemCount(static_cast<uint32>(info->Reagent[i]), info->ReagentCount[i]))
            return false;
    return true;
}

std::uint32_t TeleportGate(std::uint32_t spell)
{
    if (SpellInfo const* info = sSpellMgr->GetSpellInfo(spell))
        for (SpellEffectInfo const& effect : info->Effects)
            if (effect.Effect == SPELL_EFFECT_TRANS_DOOR)
                return static_cast<std::uint32_t>(std::max(0, effect.MiscValue));
    return 0;
}

namespace
{
// The spell that carries the bot: the teleport itself, or for one that opens a gate what a click on the gate casts. The
// gate's spell is a script effect whose value names the teleport (the core's spell_dk_death_gate)
std::uint32_t CarryingSpell(std::uint32_t spell)
{
    std::uint32_t const gate = TeleportGate(spell);
    if (!gate)
        return spell;
    GameObjectTemplate const* object = sObjectMgr->GetGameObjectTemplate(gate);
    SpellInfo const* click = object && object->type == GAMEOBJECT_TYPE_SPELLCASTER
                                 ? sSpellMgr->GetSpellInfo(object->spellcaster.spellId)
                                 : nullptr;
    if (!click)
        return 0;
    for (SpellEffectInfo const& effect : click->Effects)
        if (effect.Effect == SPELL_EFFECT_SCRIPT_EFFECT)
            return static_cast<std::uint32_t>(std::max(0, effect.CalcValue()));
    return click->Id;
}
}  // namespace

std::vector<Teleport> ClassTeleports(std::uint8_t classId)
{
    std::vector<Teleport> teleports;
    for (ClassTeleportSpell const& entry : CLASS_TELEPORTS)
    {
        if (entry.classId != classId)
            continue;
        SpellInfo const* info = sSpellMgr->GetSpellInfo(entry.spell);
        std::uint32_t const carrying = CarryingSpell(entry.spell);
        SpellInfo const* carrier = sSpellMgr->GetSpellInfo(carrying);
        if (!info || !carrier)
            continue;
        for (uint8 effect = 0; effect < MAX_SPELL_EFFECTS; ++effect)
        {
            if (carrier->Effects[effect].Effect != SPELL_EFFECT_TELEPORT_UNITS)
                continue;
            SpellTargetPosition const* at =
                sSpellMgr->GetSpellTargetPosition(carrying, static_cast<SpellEffIndex>(effect));
            if (at)
                teleports.push_back({entry.spell,
                                     {at->target_mapId, at->target_X, at->target_Y, at->target_Z},
                                     static_cast<float>(info->CalcCastTime()) / 1000.0f,
                                     0});
            break;
        }
    }
    return teleports;
}

Params ConfiguredParams()
{
    Params params;
    params.stuckPenalty = static_cast<float>(sPlayerbotAIConfig.WorldTravel.StuckPenalty);
    float const flightSpeed = sWorld->getFloatConfig(CONFIG_TAXI_FLIGHT_SPEED);
    params.flightSpeed = flightSpeed > 0.0f ? flightSpeed : TravelGraph::FLIGHT_SPEED;
    // Null until the flight maps are built: no fly legs meanwhile
    params.flightMaps = Planner::FlightMapsReady() ? Planner::FlightMaps() : nullptr;
    return params;
}

Result SearchNow(Player const* bot, Point const& goal, char const* perfRow)
{
    auto const started = std::chrono::steady_clock::now();
    Request const request(FillSnapshot(bot, 0), goal);
    std::shared_ptr<StuckEdges const> const stuck = StuckBook::Instance().Current();
    Params params = ConfiguredParams();
    params.flightMaps = nullptr;
    Result result = Search(TravelGraph::Instance(), request, *stuck, params);
    auto const us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
    if (PerformanceData* row = sPerfMonitor.acquire(PERF_MON_TOTAL, perfRow))
        row->Record(static_cast<uint64>(std::max<long long>(us.count(), 0)));
    return result;
}

void StartRouteService()
{
    RouteService::Instance().Start(sPlayerbotAIConfig.WorldTravel.RouteThreads, RecordPerf);
    LOG_INFO("server.loading", "Route service started: {} worker thread(s)", RouteService::Instance().Stats().threads);
}

std::string RouteServiceStatus()
{
    ServiceStats const stats = RouteService::Instance().Stats();
    std::size_t const flagged = StuckBook::Instance().Current()->flags.size();
    double const expanded =
        stats.searches ? static_cast<double>(stats.expanded) / static_cast<double>(stats.searches) : 0.0;
    return Acore::StringFormat(
        "ROUTE service: {} worker(s), {} requests ({} replaced, {} dropped, {} superseded), {} searches, {:.0f} "
        "expanded per search, search p50/p95 {}/{} us, queue wait p50/p95 {}/{} us, {} waiting, {} expired; {} stuck "
        "edges flagged",
        stats.threads, stats.requests, stats.replaced, stats.dropped, stats.superseded, stats.searches, expanded,
        stats.searchP50Us, stats.searchP95Us, stats.waitP50Us, stats.waitP95Us, stats.waiting, stats.expired, flagged);
}
}  // namespace TravelRoute
