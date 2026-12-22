/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_CATCHUPRULES_H
#define _PLAYERBOT_CATCHUPRULES_H

// A gatherer behind its zone goes where it can gather (economy EC6a, DECISIONS EC.11). Pure rules, std only: a
// lagging gathering line (SessionRules::Lags) gets a trip to the nearest place where its skill takes something, in
// tiers, the first that has such a place winning: (1) the bot's zone, all of it (the lap's CIRCUIT_YARDS lifted);
// (2) the zones the bot plays (its quest zones, SkillPath::PathBot::zones); (3) the nearest other zone of the bot's
// map. A place is a spot: a node kind (or a skinnable creature) of a zone at its required skill, at a point; the live
// fill reads them from the gather spawns (GatherNodeMgr::Spawns, immutable after Load) and the path's skinnables, so
// no query runs. The travel is the caller's route cost in minutes (the job's travel graph, as Goals::WayMinutes), else
// the straight yards at the run speed, and never beyond SessionRules::TRIP_TRAVEL_MINUTES. Only the bot's map: the
// gather status walks a far stop by the status's trip (GoTo's fifth step, RpgStatus::BeginTrip), and ends
// `map_changed` when that trip changes map, so another continent is no trip. The trip's working time is
// TRIP_STAY_MINUTES and its points end at the reference (the common node of the quest zones: the session closes
// there). A line with no such place is NoZone. The caller asks only for a line the lap where the bot stands
// (Gather::BuildCircuit within CIRCUIT_YARDS) gave no stop: tier (1) would otherwise repeat that lap, and the lap
// needs no travel. tests/gather-rules-selftest.cpp drives every rule; `--trips` prints them over a zone table
// (scratchpad/economy/ec6/zones.py in the hub writes it).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

#include "GatherRules.h"
#include "SessionRules.h"

namespace CatchUp
{
// [E] the route costs a line's search prices at most (each a travel graph search in the live fill)
constexpr std::size_t TRIP_SEARCHES = 3;

enum class Tier : std::uint8_t
{
    None,
    Zone,    // the bot's zone, all of it
    Played,  // a zone the bot plays
    Nearest  // the nearest other zone of its map
};

constexpr char const* TierWord(Tier tier)
{
    constexpr char const* WORDS[] = {"none", "zone", "played", "nearest"};
    return WORDS[static_cast<std::size_t>(tier)];
}

// A node kind, or a skinnable creature, of a zone at the skill a take asks
struct Spot
{
    std::uint16_t skill{0};
    std::uint32_t required{0};
    std::uint32_t zone{0};
    std::uint32_t map{0};
    Planner::QuestPlan::Point at;
    std::uint32_t count{1};  // the spawns it stands for
};

struct Input
{
    std::uint32_t map{0};
    std::uint32_t zone{0};
    Planner::QuestPlan::Point here;
    std::vector<std::uint32_t> played;            // the zones the bot plays
    std::vector<SessionRules::SkillState> lines;  // the held professions and their references
    float runSpeed{Gather::MIN_RUN_SPEED};        // yards per second
    double minutesPerTake{1.0};                   // a lap's minutes per take (the circuit's estimate)
    Recipes::ServerRates server;
    std::vector<Spot> spots;
    // The route's minutes to a spot; negative: no way. Empty: straight yards at the run speed
    std::function<double(Spot const&)> travel;
};

// A lagging line's trip, or why it has none (cause NoZone)
struct Plan
{
    std::uint16_t skill{0};
    SessionRules::Cause cause{SessionRules::Cause::None};  // None: a trip
    Tier tier{Tier::None};
    std::uint32_t zone{0};
    std::uint32_t required{0};
    Planner::QuestPlan::Point at;
    double travelMinutes{0.0};
    double expectedPoints{0.0};  // over the trip's working time, at most to the reference and the cap
};

constexpr bool Gathers(std::uint16_t skill)
{
    return skill == Gather::HERBALISM || skill == Gather::MINING || skill == Gather::SKINNING;
}

inline double StraightMinutes(Planner::QuestPlan::Point const& from, Planner::QuestPlan::Point const& to,
                              float runSpeed)
{
    return std::hypot(to.x - from.x, to.y - from.y) / std::max(runSpeed, Gather::MIN_RUN_SPEED) /
           Planner::Goals::SECONDS_PER_MINUTE;
}

// The points the trip's working time is expected to give at the spot's colour, at most the lag (the session closes at
// the reference) and the skill's room
inline double TripPoints(SessionRules::SkillState const& line, std::uint32_t required, Input const& in)
{
    Gather::SkillValue const value{line.skill, line.value, line.max};
    double const takes = SessionRules::TRIP_STAY_MINUTES / std::max(in.minutesPerTake, 1e-3);
    double const room = static_cast<double>(
        std::min(SessionRules::Lag(line.reference, line.value), line.max > line.value ? line.max - line.value : 0u));
    return std::min(Gather::ExpectedPoints(value, required, in.server) * takes, room);
}

// One plan per lagging gathering line, in the input's line order; a line that does not lag has none
inline std::vector<Plan> Plans(Input const& in)
{
    std::vector<Plan> plans;
    for (SessionRules::SkillState const& line : in.lines)
    {
        if (!Gathers(line.skill) || line.crafter || !SessionRules::Lags(line))
            continue;
        Gather::SkillValue const value{line.skill, line.value, line.max};
        auto const usable = [&](Spot const& spot)
        {
            return spot.skill == line.skill && spot.map == in.map && spot.count && spot.required <= line.value &&
                   Gather::ExpectedPoints(value, spot.required, in.server) > 0.0;
        };
        auto const tierOf = [&](Spot const& spot)
        {
            if (spot.zone == in.zone)
                return Tier::Zone;
            return std::find(in.played.begin(), in.played.end(), spot.zone) != in.played.end() ? Tier::Played
                                                                                               : Tier::Nearest;
        };
        // each usable spot's key computed once (the live fill passes one spot per zone and node kind)
        struct Ranked
        {
            Tier tier;
            float yards;
            Spot const* spot;
        };
        std::vector<Ranked> ranked;
        for (Spot const& spot : in.spots)
            if (usable(spot))
                ranked.push_back({tierOf(spot), Planner::QuestPlan::Yards(in.here, spot.at), &spot});
        // the tier first, then the straight yards, then the zone and the requirement: the same input, the same trip
        std::sort(ranked.begin(), ranked.end(),
                  [](Ranked const& a, Ranked const& b)
                  {
                      if (a.tier != b.tier)
                          return a.tier < b.tier;
                      if (a.yards != b.yards)
                          return a.yards < b.yards;
                      return a.spot->zone != b.spot->zone ? a.spot->zone < b.spot->zone
                                                          : a.spot->required > b.spot->required;
                  });
        Plan plan;
        plan.skill = line.skill;
        plan.cause = SessionRules::Cause::NoZone;
        std::size_t searches = 0;
        for (Ranked const& entry : ranked)
        {
            Spot const* spot = entry.spot;
            double const straight = StraightMinutes(in.here, spot->at, in.runSpeed);
            // no route is shorter than the straight line: a spot past the bound by it asks no search
            if (straight > SessionRules::TRIP_TRAVEL_MINUTES)
                continue;
            double minutes = straight;
            if (in.travel)
            {
                if (searches >= TRIP_SEARCHES)
                    break;
                ++searches;
                minutes = in.travel(*spot);
            }
            if (!(minutes >= 0.0) || minutes > SessionRules::TRIP_TRAVEL_MINUTES)
                continue;
            plan.cause = SessionRules::Cause::None;
            plan.tier = entry.tier;
            plan.zone = spot->zone;
            plan.required = spot->required;
            plan.at = spot->at;
            plan.travelMinutes = minutes;
            plan.expectedPoints = TripPoints(line, spot->required, in);
            break;
        }
        plans.push_back(plan);
    }
    return plans;
}

// The session's candidate of a trip (GoalModel's AddNodes makes it from the fill's GatherNode the same way): its
// working time, its travel as the walk, its points and its zone
inline SessionRules::Candidate CandidateOf(Plan const& plan)
{
    SessionRules::Candidate candidate;
    candidate.kind = SessionRules::SessionKind::Lap;
    candidate.skill = plan.skill;
    candidate.minutes = SessionRules::TRIP_STAY_MINUTES;
    candidate.walkMinutes = plan.travelMinutes;
    candidate.expectedPoints = plan.expectedPoints;
    candidate.possible = plan.cause == SessionRules::Cause::None;
    candidate.zone = plan.zone;
    return candidate;
}
}  // namespace CatchUp

#endif
