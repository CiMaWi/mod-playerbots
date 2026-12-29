/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALTRIP_H
#define _PLAYERBOT_GOALTRIP_H

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

#include "ErrandTrip.h"
#include "GoalOptions.h"

// What a planned errand trip gives the goal it was made for (Goals::TripOffer): whether it serves the goal's purpose,
// at which stop, and what the whole tour costs. Pure: the planner's job calls it, and the selftests
namespace Planner
{
namespace Goals
{
// The purposes a vendor serves: the trip is built around that vendor (TripOrderOf)
inline bool VendorErrand(ErrandPurpose purpose)
{
    return purpose == ErrandPurpose::BagsFull || purpose == ErrandPurpose::Repair || purpose == ErrandPurpose::Stock ||
           purpose == ErrandPurpose::Bag;
}

inline bool ServesPurpose(WorldTravel::ErrandTask const& task, Goal const& goal, std::uint32_t vendor)
{
    using WorldTravel::ErrandKind;
    using WorldTravel::ErrandStep;
    switch (goal.errand)
    {
        case ErrandPurpose::Training:
            return task.Kind == ErrandKind::Train && (!goal.trainerEntry || task.Entry == goal.trainerEntry);
        case ErrandPurpose::Riding:
            return task.Kind == ErrandKind::Ride;
        case ErrandPurpose::Pet:
            return task.Kind == ErrandKind::Tame || task.Kind == ErrandKind::Stable;
        case ErrandPurpose::Rune:
            return task.Step == ErrandStep::Rune;
        case ErrandPurpose::Charter:
            return task.Step == ErrandStep::GuildMaster;
        case ErrandPurpose::Craft:
            return task.Step == ErrandStep::Craft;
        case ErrandPurpose::OrderMail:
            return task.Step == ErrandStep::Mail;
        case ErrandPurpose::GuildBank:
            return task.Step == ErrandStep::GuildBank;
        case ErrandPurpose::StrengthGear:
            return task.Step == ErrandStep::Auction;
        default:
            return VendorErrand(goal.errand) && vendor && task.Step == ErrandStep::Vendor && task.Entry == vendor;
    }
}

// The kind whose refusal says why the trip leaves the purpose out; none: a vendor's, whose road says it
inline std::optional<WorldTravel::ErrandKind> KindOfPurpose(ErrandPurpose purpose)
{
    using WorldTravel::ErrandKind;
    switch (purpose)
    {
        case ErrandPurpose::Training:
            return ErrandKind::Train;
        case ErrandPurpose::Riding:
            return ErrandKind::Ride;
        case ErrandPurpose::Pet:
            return ErrandKind::Tame;
        case ErrandPurpose::Charter:
            return ErrandKind::Charter;
        case ErrandPurpose::Craft:
            return ErrandKind::Craft;
        case ErrandPurpose::OrderMail:
            return ErrandKind::Mail;
        case ErrandPurpose::GuildBank:
            return ErrandKind::GuildBank;
        case ErrandPurpose::StrengthGear:
            return ErrandKind::Auction;
        default:
            return std::nullopt;
    }
}

inline char const* WhyUnserved(Goal const& goal, WorldTravel::PlannedErrands const& trip)
{
    std::uint32_t const vendor = VendorErrand(goal.errand) ? trip.Request.OrderedEntry : 0;
    if (std::any_of(trip.Waiting.begin(), trip.Waiting.end(),
                    [&](WorldTravel::ErrandTask const& task) { return ServesPurpose(task, goal, vendor); }))
        return "waits";
    if (VendorErrand(goal.errand) && !trip.Dropped.empty())
        return trip.Dropped.front().Reason;
    if (std::optional<WorldTravel::ErrandKind> const kind = KindOfPurpose(goal.errand))
        for (std::vector<WorldTravel::Refusal> const* refusals : {&trip.PlaceRefused, &trip.Plan.Refused})
            for (WorldTravel::Refusal const& refusal : *refusals)
                if (refusal.Offer.Kind == *kind)
                    return refusal.Reason;
    return trip.NoTrip ? trip.NoTrip : "no_stop";
}

// goal.minutes: the walk to the purpose's stop and a visit, as the options price a stop; a far trainer's or
// runeforge's is its journey
inline TripOffer OfferOf(Goal const& goal, WorldTravel::PlannedErrands trip, float runSpeed)
{
    TripOffer offer;
    std::uint32_t const vendor = VendorErrand(goal.errand) ? trip.Request.OrderedEntry : 0;
    auto const serves = [&goal, vendor](WorldTravel::PlannedStop const& stop)
    {
        return std::any_of(stop.tasks.begin(), stop.tasks.end(),
                           [&](WorldTravel::ErrandTask const& task) { return ServesPurpose(task, goal, vendor); });
    };
    auto const stop = trip.NoTrip ? trip.Stops.end() : std::find_if(trip.Stops.begin(), trip.Stops.end(), serves);
    if (stop == trip.Stops.end())
    {
        offer.refused = WhyUnserved(goal, trip);
        return offer;
    }
    offer.vendor = vendor;
    offer.place = {stop->Place.MapId, stop->Place.X, stop->Place.Y, stop->Place.Z};
    offer.needMinutes = WorldTravel::WalkMinutes(WorldTravel::Yards(trip.Request.Start, stop->Place), runSpeed);
    trip.Minutes = WorldTravel::TripMinutes(trip, runSpeed, TripOrderOf(goal), goal.minutes - VISIT_MINUTES);
    offer.minutes = trip.Minutes;
    offer.trip = std::make_shared<WorldTravel::PlannedErrands const>(std::move(trip));
    return offer;
}
}  // namespace Goals
}  // namespace Planner

#endif
