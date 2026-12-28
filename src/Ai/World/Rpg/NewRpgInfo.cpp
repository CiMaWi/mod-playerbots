/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgInfo.h"

#include <algorithm>
#include <cmath>

#include "ErrandTypes.h"
#include "HeldTrip.h"
#include "ObjectiveTable.h"

bool NewRpgInfo::CanChangeTo(NewRpgStatus) { return true; }

NewRpgStatus NewRpgInfo::StatusFromString(std::string const& name)
{
    if (name == "idle")
        return RPG_IDLE;
    if (name == "rest")
        return RPG_REST;
    if (name == "wander random")
        return RPG_WANDER_RANDOM;
    if (name == "wander npc")
        return RPG_WANDER_NPC;
    if (name == "go grind")
        return RPG_GO_GRIND;
    if (name == "go camp")
        return RPG_GO_CAMP;
    if (name == "do quest")
        return RPG_DO_QUEST;
    if (name == "travel flight")
        return RPG_TRAVEL_FLIGHT;
    if (name == "outdoor pvp")
        return RPG_OUTDOOR_PVP;
    if (name == "do gather")
        return RPG_DO_GATHER;
    if (name == "travel")
        return RPG_TRAVEL;
    if (name == "errands")
        return RPG_ERRANDS;
    if (name == "do fish")
        return RPG_DO_FISH;
    if (name == "do join")
        return RPG_DO_JOIN;
    return RPG_STATUS_END;
}

NewRpgStatus NewRpgInfo::GetStatus()
{
    return std::visit(
        [](auto&& arg) -> NewRpgStatus
        {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, Idle>)
                return RPG_IDLE;
            if constexpr (std::is_same_v<T, GoGrind>)
                return RPG_GO_GRIND;
            if constexpr (std::is_same_v<T, GoCamp>)
                return RPG_GO_CAMP;
            if constexpr (std::is_same_v<T, WanderNpc>)
                return RPG_WANDER_NPC;
            if constexpr (std::is_same_v<T, WanderRandom>)
                return RPG_WANDER_RANDOM;
            if constexpr (std::is_same_v<T, Rest>)
                return RPG_REST;
            if constexpr (std::is_same_v<T, DoQuest>)
                return RPG_DO_QUEST;
            if constexpr (std::is_same_v<T, TravelFlight>)
                return RPG_TRAVEL_FLIGHT;
            if constexpr (std::is_same_v<T, OutdoorPvP>)
                return RPG_OUTDOOR_PVP;
            if constexpr (std::is_same_v<T, DoGather>)
                return RPG_DO_GATHER;
            if constexpr (std::is_same_v<T, Travel>)
                return RPG_TRAVEL;
            if constexpr (std::is_same_v<T, Errands>)
                return RPG_ERRANDS;
            if constexpr (std::is_same_v<T, DoFish>)
                return RPG_DO_FISH;
            if constexpr (std::is_same_v<T, DoJoin>)
                return RPG_DO_JOIN;
            return RPG_IDLE;
        },
        data);
}

WorldTravel::ErrandTask* NewRpgInfo::RunningErrandTask()
{
    auto* const errands = std::get_if<Errands>(&data);
    if (!errands || errands->stop >= errands->stops.size())
        return nullptr;
    std::vector<WorldTravel::ErrandTask>& tasks = errands->stops[errands->stop].tasks;
    auto const running = std::find_if(tasks.begin(), tasks.end(), [](WorldTravel::ErrandTask const& task)
                                      { return task.State == WorldTravel::TaskState::Running; });
    return running == tasks.end() ? nullptr : &*running;
}

std::string NewRpgInfo::ToString(HeldTrip const* trip)
{
    std::stringstream out;
    out << "Status: ";
    std::visit(
        [&out, this, trip](auto&& arg)
        {
            using T = std::decay_t<decltype(arg)>;
            if constexpr (std::is_same_v<T, GoGrind>)
            {
                out << "GO_GRIND";
                out << "\nGrindPos: " << arg.pos.GetMapId() << " " << arg.pos.GetPositionX() << " "
                    << arg.pos.GetPositionY() << " " << arg.pos.GetPositionZ();
                out << "\nlastGoGrind: " << startT;
            }
            else if constexpr (std::is_same_v<T, GoCamp>)
            {
                out << "GO_CAMP";
                out << "\nCampPos: " << arg.pos.GetMapId() << " " << arg.pos.GetPositionX() << " "
                    << arg.pos.GetPositionY() << " " << arg.pos.GetPositionZ();
                out << "\nlastGoCamp: " << startT;
            }
            else if constexpr (std::is_same_v<T, WanderNpc>)
            {
                out << "WANDER_NPC";
                out << "\nnpcOrGo: entry " << arg.npcOrGo.GetEntry() << " (guid " << arg.npcOrGo.GetCounter() << ")";
                out << "\nlastWanderNpc: " << startT;
                out << "\nlastReachNpcOrGo: " << arg.lastReach;
            }
            else if constexpr (std::is_same_v<T, WanderRandom>)
            {
                out << "WANDER_RANDOM";
                out << "\nlastWanderRandom: " << startT;
            }
            else if constexpr (std::is_same_v<T, Idle>)
            {
                out << "IDLE";
            }
            else if constexpr (std::is_same_v<T, Rest>)
            {
                out << "REST";
                out << "\nlastRest: " << startT;
            }
            else if constexpr (std::is_same_v<T, DoQuest>)
            {
                out << "DO_QUEST";
                out << "\nquestId: " << arg.questId;
                out << "\nobjectiveIdx: " << arg.objectiveIdx;
                out << "\npoiPos: " << arg.pos.GetMapId() << " " << arg.pos.GetPositionX() << " "
                    << arg.pos.GetPositionY() << " " << arg.pos.GetPositionZ();
                out << "\narrivedAt: " << (arg.order.arrivedAt ? GetMSTimeDiffToNow(arg.order.arrivedAt) : 0);
            }
            else if constexpr (std::is_same_v<T, TravelFlight>)
            {
                out << "TRAVEL_FLIGHT";
                out << "\nflightMasterEntry: " << arg.flightMasterEntry;
                out << "\nfromNode: " << arg.path[0];
                out << "\ntoNode: " << arg.path[arg.path.size() - 1];
                out << "\ninFlight: " << arg.inFlight;
            }
            else if constexpr (std::is_same_v<T, OutdoorPvP>)
            {
                out << "OUTDOOR_PVP";
                if (arg.area < Objectives::Area::Count)
                {
                    Objectives::AreaRow const& row = Objectives::RowOf(arg.area);
                    out << "\narea: " << row.word;
                    if (arg.point < row.points.size())
                        out << "\npoint: " << row.points[arg.point].word
                            << (arg.inside ? " (inside)" : " (on the way)");
                }
                out << "\ntaken: " << uint32(arg.taken) << ", deaths: " << uint32(arg.deaths);
            }
            else if constexpr (std::is_same_v<T, DoGather>)
            {
                out << "DO_GATHER";
                out << "\nnodeSpawnId: " << arg.nodeSpawnId;
                out << "\nnodePos: " << arg.nodePos.GetMapId() << " " << arg.nodePos.GetPositionX() << " "
                    << arg.nodePos.GetPositionY() << " " << arg.nodePos.GetPositionZ();
                out << "\nvisited: " << arg.visited.size();
                out << "\nlastReach: " << (arg.lastReach ? GetMSTimeDiffToNow(arg.lastReach) : 0);
            }
            else if constexpr (std::is_same_v<T, DoFish>)
            {
                out << "DO_FISH";
                out << "\nstand: " << arg.stand.GetMapId() << " " << arg.stand.GetPositionX() << " "
                    << arg.stand.GetPositionY() << " " << arg.stand.GetPositionZ();
                out << "\ncasts: " << arg.casts << "\ncatches: " << arg.catches << "\npool: " << !arg.pool.IsEmpty();
            }
            else if constexpr (std::is_same_v<T, DoJoin>)
            {
                out << "DO_JOIN";
                out << "\nasker: " << arg.asker << "\ndeadline: " << arg.deadline << "\njoined: " << arg.joined;
                if (arg.meet)
                    out << "\nguild meeting: " << arg.meet->guild << " at " << arg.meet->start
                        << (arg.meet->arrived ? ", there" : ", on the way");
            }
            else if constexpr (std::is_same_v<T, Travel>)
            {
                out << "TRAVEL";
                out << "\ndest: " << arg.dest.GetMapId() << " " << arg.dest.GetPositionX() << " "
                    << arg.dest.GetPositionY() << " " << arg.dest.GetPositionZ();
                if (trip)
                {
                    out << "\nleg: " << trip->trip.legIdx << "/" << trip->trip.legs.size();
                    out << "\nwaitingForRoute: " << trip->route.waiting;
                    out << "\nreplans: " << static_cast<uint32>(trip->trip.replans);
                    out << "\nestimate: " << trip->estimateSeconds;
                    out << "\nelapsed: " << GetMSTimeDiffToNow(trip->tripStartMs) / IN_MILLISECONDS;
                }
            }
            else if constexpr (std::is_same_v<T, Errands>)
            {
                out << "ERRANDS";
                out << "\nstop: " << static_cast<uint32>(arg.stop) << "/" << arg.stops.size();
                if (arg.stop < arg.stops.size())
                {
                    ErrandStop const& stop = arg.stops[arg.stop];
                    WorldTravel::ErrandTask const* const vendor =
                        WorldTravel::FindTask(stop.tasks, WorldTravel::ErrandStep::Vendor);
                    out << "\nvendorEntry: " << (vendor ? vendor->Entry : 0);
                    out << "\nstopPos: " << stop.pos.GetMapId() << " " << stop.pos.GetPositionX() << " "
                        << stop.pos.GetPositionY() << " " << stop.pos.GetPositionZ();
                    out << "\nturnIns: "
                        << std::count_if(stop.tasks.begin(), stop.tasks.end(),
                                         [](WorldTravel::ErrandTask const& task)
                                         {
                                             return task.Step == WorldTravel::ErrandStep::TurnIn &&
                                                    task.State == WorldTravel::TaskState::ToDo;
                                         });
                }
                out << "\nlastErrands: " << startT;
            }
            else
                out << "UNKNOWN";
        },
        data);
    return out.str();
}
