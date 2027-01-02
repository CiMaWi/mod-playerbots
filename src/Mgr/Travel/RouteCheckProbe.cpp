/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "RouteCheckProbe.h"

#include <algorithm>
#include <chrono>

#include "BreathRules.h"
#include "GoToRules.h"
#include "Map.h"
#include "MapDefines.h"
#include "Object.h"
#include "PathGenerator.h"
#include "PricedEnds.h"
#include "StringFormat.h"
#include "TravelLegRules.h"
#include "TravelWalkRules.h"
#include "Unit.h"
#include "World.h"
#include "WorldConfig.h"

namespace
{
// The probe's one search, as NewRpgTravelWalk.cpp's AskTravelPath asks it for a bot (forceDest off), with the check's
// filter on the check's path owner; query: the caller's own Detour query, else the map's
TravelWalk::StepAnswer AskPath(WorldObject const* owner, RouteCheckProbe::Filter const& filter,
                               TravelWalk::ProbePoint const& start, TravelWalk::ProbePoint const& end,
                               dtNavMeshQuery const* query)
{
    PathGenerator path(owner);
    if (query)
        path.SetNavMeshQuery(query);
    path.SetExcludeFlags(filter.exclude);
    path.SetBotRules();
    path.SetSwimLimits(RouteCheckProbe::SwimYards(), RouteCheckProbe::SwimYards());
    TravelWalk::StepAnswer answer;
    answer.result = path.CalculatePath(start.x, start.y, start.z, end.x, end.y, end.z, false);
    answer.type = path.GetPathType();
    for (G3D::Vector3 const& point : path.GetPath())
        answer.points.push_back({point.x, point.y, point.z});
    answer.why = TravelWalk::SearchWhy(answer.type, path.GetSearchStatus());
    return answer;
}
}  // namespace

float RouteCheckProbe::SwimYards()
{
    std::uint32_t const fullMs = sWorld->getIntConfig(CONFIG_WATER_BREATH_TIMER);
    return std::min(Breath::DiveYards(fullMs, playerBaseMoveSpeed[MOVE_SWIM]),
                    static_cast<float>(Acore::PricedEnds::FARTHEST));
}

float RouteCheckProbe::ArriveYards(std::string const& label)
{
    std::size_t const at = label.rfind('@');
    if (at != std::string::npos)
    {
        try
        {
            float const yards = std::stof(label.substr(at + 1));
            if (yards > 0.0f)
                return yards;
        }
        catch (...)
        {
        }
    }
    return TravelLegs::WAYPOINT_YARDS;
}

std::string RouteCheckProbe::PairValue(WorldObject const* owner, TravelWalk::ProbePoint const& from,
                                       TravelWalk::ProbePoint const& to, Filter const& filter, float arriveYards,
                                       dtNavMeshQuery const* query)
{
    TravelWalk::StepAnswer last;
    auto const step = [&](TravelWalk::ProbePoint const& start, TravelWalk::ProbePoint const& end)
    {
        last = AskPath(owner, filter, start, end, query);
        return last;
    };
    auto const started = std::chrono::steady_clock::now();
    TravelWalk::PieceWalk const piece =
        TravelWalk::StartPiece(false, true, from, to, arriveYards, step, ::GoTo::ProbeCarried);
    long long const micros =
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
    float const endYards = last.points.empty() ? -1.0f : TravelWalk::Distance(last.points.back(), to);
    return Acore::StringFormat("{}:{}:{}:0x{:x}:{:.1f}", TravelWalk::ProbeWord(piece.probe),
                               TravelWalk::WhyWord(piece.why), micros, last.type, endYards);
}
