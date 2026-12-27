/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "ErrandTrip.h"

#include "PerfMonitor.h"
#include "PlannerRouteCost.h"
#include "TravelGraph.h"

namespace WorldTravel
{
// One search each, asked as the trip's walk asks it, with the flight maps off: the caller may be a map thread (contract
// C3: no flight search there). The limit is one of time: a deadly link's hour counts. Before the travel graph is ready
// the straight distance stands
PlannedErrands PlanErrandTrip(TripFigures const& figures, TripOrder const& order, Planner::RouteCostInputs const& route,
                              VendorRoads* known)
{
    PerfMonitorScope const timer(sPerfMonitor.acquire(PERF_MON_TOTAL, "errand trip plan"));
    if (!figures.Route || !TravelGraph::Instance().IsReady())
        return PlanErrands(figures, order, {});

    return PlanErrands(
        figures, order,
        [&](ErrandPlace const& place)
        {
            if (known)
                for (auto const& [asked, seconds] : *known)
                    if (SamePlace(asked, place))
                        return seconds;
            PerfMonitorScope const searchTimer(sPerfMonitor.acquire(PERF_MON_TOTAL, "errand vendor route"));
            TravelRoute::Request ask(*figures.Route, {place.MapId, place.X, place.Y, place.Z});
            ask.freeRides = figures.FreeRides;
            TravelRoute::Result const found =
                TravelRoute::Search(TravelGraph::Instance(), ask, *route.stuck, route.params);
            float const seconds = found.ok ? found.totalSeconds : -1.0f;
            if (known)
                known->emplace_back(place, seconds);
            return seconds;
        });
}
}  // namespace WorldTravel
