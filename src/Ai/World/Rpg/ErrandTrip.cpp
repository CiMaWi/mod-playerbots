/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ErrandTrip.h"

#include <memory>
#include <optional>

#include "PerfMonitor.h"
#include "RouteService.h"
#include "TravelGraph.h"

namespace WorldTravel
{
// One search each, asked as the trip's walk asks it, with the flight maps off: the caller may be a map thread (contract
// C3: no flight search there). The limit is one of time: a deadly link's hour counts. Before the travel graph is ready
// the straight distance stands
PlannedErrands PlanErrandTrip(TripFigures const& figures, TripOrder const& order)
{
    PerfMonitorScope const timer(sPerfMonitor.acquire(PERF_MON_TOTAL, "errand trip plan"));
    if (!figures.Route || !TravelGraph::Instance().IsReady())
        return PlanErrands(figures, order, {});

    std::shared_ptr<TravelRoute::StuckEdges const> const stuck = TravelRoute::StuckBook::Instance().Current();
    TravelRoute::Params params = TravelRoute::ConfiguredParams();
    params.flightMaps = nullptr;
    return PlanErrands(
        figures, order,
        [&](ErrandPlace const& place)
        {
            PerfMonitorScope const searchTimer(sPerfMonitor.acquire(PERF_MON_TOTAL, "errand vendor route"));
            TravelRoute::Request ask(*figures.Route, {place.MapId, place.X, place.Y, place.Z});
            ask.freeRides = figures.FreeRides;
            TravelRoute::Result const route = TravelRoute::Search(TravelGraph::Instance(), ask, *stuck, params);
            return route.ok ? route.totalSeconds : -1.0f;
        });
}
}  // namespace WorldTravel
