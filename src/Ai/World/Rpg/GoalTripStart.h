/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_GOALTRIPSTART_H
#define _PLAYERBOT_GOALTRIPSTART_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#include "ErrandTrip.h"
#include "GoalOptions.h"
#include "GoalTrip.h"

// The start of an errand goal's planned trip (CN.87): it holds and is walked, without the tasks whose need is gone, or
// the bot has changed and a new plan is due. Nothing is added or exchanged. Pure: the errand start calls it, and the
// selftests
namespace Planner
{
namespace Goals
{
constexpr float TRIP_HOLDS_YARDS = 100.0f;  // from where the trip was planned to where it may start

// The selftest's wrong rules; outside its build StartRuleBroken is false at compile time
enum class StartMutant : std::uint8_t
{
    None,
    TaskAdded,
    GonePurposeStarts,
    GoneTaskKept,
    FarStart,
    Count
};

#ifdef ERRAND_TASK_MUTANTS
inline StartMutant startMutant = StartMutant::None;
inline bool StartRuleBroken(StartMutant which) { return startMutant == which; }
#else
constexpr bool StartRuleBroken(StartMutant) { return false; }
#endif

// The bot at the start
struct BotAtStart
{
    WorldTravel::ErrandPlace Here;
    bool Sick = false;
    std::function<bool(WorldTravel::ErrandTask const&)> Gone;  // the task's need is gone, as far as a cheap look tells
};

struct TripAtStart
{
    // Why the trip does not hold: no_trip, other_map, moved, sick (it was planned for a healthy bot), purpose_gone;
    // null: Trip starts
    char const* Changed = nullptr;
    WorldTravel::PlannedErrands Trip;              // the plan's, without the dropped tasks and the stops they emptied
    std::vector<WorldTravel::ErrandTask> Dropped;  // their need is gone
};

// The need of a purpose a vendor serves, as a task; none: another purpose, which has tasks of its own
inline std::optional<WorldTravel::ErrandTask> VendorNeedOf(Goal const& goal)
{
    using WorldTravel::ErrandKind;
    if (!VendorErrand(goal.errand))
        return std::nullopt;
    WorldTravel::ErrandTask need;
    need.Kind = goal.errand == ErrandPurpose::BagsFull ? ErrandKind::Sell
                : goal.errand == ErrandPurpose::Repair ? ErrandKind::Repair
                : goal.errand == ErrandPurpose::Bag    ? ErrandKind::BuyBag
                                                       : ErrandKind::Shop;
    need.Id = goal.errand == ErrandPurpose::Bag ? goal.target : 0;
    return need;
}

inline TripAtStart StartOf(Goal const& goal, BotAtStart const& bot)
{
    using WorldTravel::ErrandStep;
    using WorldTravel::ErrandTask;
    using WorldTravel::PlannedStop;
    TripAtStart start;
    if (!goal.trip || !goal.trip->Read || goal.trip->Stops.empty())
    {
        start.Changed = "no_trip";
        return start;
    }
    WorldTravel::TripFigures const& read = *goal.trip->Read;
    std::optional<ErrandTask> const vendorNeed = VendorNeedOf(goal);
    if (bot.Here.MapId != read.Places.Here.MapId)
        start.Changed = "other_map";
    else if (WorldTravel::Yards(bot.Here, read.Places.Here) > TRIP_HOLDS_YARDS &&
             !StartRuleBroken(StartMutant::FarStart))
        start.Changed = "moved";
    else if (bot.Sick && !read.Sick)
        start.Changed = "sick";
    else if (vendorNeed && bot.Gone(*vendorNeed) && !StartRuleBroken(StartMutant::GonePurposeStarts))
        start.Changed = "purpose_gone";
    if (start.Changed)
        return start;

    start.Trip = *goal.trip;
    auto const serves = [&goal, vendor = goal.trip->Request.OrderedEntry](ErrandTask const& task)
    { return ServesPurpose(task, goal, vendor); };
    auto const stays = [&](ErrandTask const& task)
    { return StartRuleBroken(StartMutant::GoneTaskKept) || !bot.Gone(task); };
    // A purpose's vendor may be on the trip by another need's task alone: with the purpose still there its visit stays
    bool visitHeld = vendorNeed.has_value();
    for (PlannedStop const& stop : goal.trip->Stops)
        visitHeld = visitHeld && std::none_of(stop.tasks.begin(), stop.tasks.end(),
                                              [&](ErrandTask const& task) { return serves(task) && stays(task); });
    bool served = false;
    std::vector<PlannedStop> stops;
    for (std::size_t i = 0; i < goal.trip->Stops.size(); ++i)
    {
        PlannedStop stop{goal.trip->Stops[i].Place, {}};
        for (ErrandTask const& task : goal.trip->Stops[i].tasks)
        {
            bool const held = visitHeld && serves(task);
            if (!held && !stays(task))
            {
                start.Dropped.push_back(task);
                continue;
            }
            visitHeld = visitHeld && !held;
            served = served || serves(task);
            stop.tasks.push_back(task);
        }
        if (!stop.tasks.empty())
            stops.push_back(std::move(stop));
        else if (i < goal.trip->Plan.BeforeOrdered)
            --start.Trip.Plan.BeforeOrdered;
    }
    if (!served && !StartRuleBroken(StartMutant::GonePurposeStarts))
        start.Changed = "purpose_gone";
    if (StartRuleBroken(StartMutant::TaskAdded) && !start.Dropped.empty() && !stops.empty())
        stops.back().tasks.push_back(
            {.Step = ErrandStep::Mail, .Kind = WorldTravel::ErrandKind::Mail, .Id = UINT32_MAX});
    auto const visits = [&stops](ErrandStep step)
    {
        return std::any_of(stops.begin(), stops.end(),
                           [step](PlannedStop const& stop) { return WorldTravel::FindTask(stop.tasks, step); });
    };
    start.Trip.Sells = start.Trip.Sells && visits(ErrandStep::Vendor);
    start.Trip.Learns = start.Trip.Learns && visits(ErrandStep::Trainer);
    start.Trip.Stops = std::move(stops);
    return start;
}
}  // namespace Goals
}  // namespace Planner

#endif
