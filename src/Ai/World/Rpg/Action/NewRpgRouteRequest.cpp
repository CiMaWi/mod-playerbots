/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "BotMotion.h"
#include "BotTravel.h"
#include "EventLog.h"
#include "FailedAttemptRules.h"
#include "G3D/Vector3.h"
#include "GoToRules.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "NewRpgAction.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "RouteRules.h"
#include "RouteService.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelProgress.h"
#include "WorldLog.h"
#include "WorldLogFormat.h"

// The route's request and answer of NewRpgTravelAction (split from NewRpgRoute.cpp by concern, pathing PA129)
using namespace NewRpgInternal;

namespace
{
// The route decision's second row (trip `way`), its first has no room left: the chosen route's yards on foot, the
// swum ones of them and the goal, which no other row holds. Without a route the yards are 0
void LogPlannedWay(Player* bot, HeldTrip const& data, TravelRoute::Result const& route, std::string_view reason)
{
    TravelRoute::FootYards const foot = TravelRoute::FootYardsOf(TravelGraph::Instance(), route.legs);
    WorldLogFormat::Alternatives alternatives{{"swum", foot.swum},
                                              {"goal_map", static_cast<float>(data.dest.GetMapId())},
                                              {"goal_x", data.dest.GetPositionX()},
                                              {"goal_y", data.dest.GetPositionY()}};
    if (bot->GetMapId() == data.dest.GetMapId())
        alternatives.Add({"direct", bot->GetExactDist(data.dest.GetPositionX(), data.dest.GetPositionY(),
                                                      data.dest.GetPositionZ())});
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "way", reason, foot.yards, alternatives, data.tripId);
}

// The world log's route decision (only when it is on): the leg chain without no-op walks (an air link's leg is
// air:<from node id>-<to node id>), why it was searched, its seconds; weighed against a straight walk at run speed
// (when the chain is not one walk on the same map) and its leg count. The route service returns one route, so no
// other route is searched for the row.
void LogRouteDecision(Player* bot, HeldTrip const& data, TravelRoute::Result const& route)
{
    WorldLogFormat::WordChain chain;
    uint32 legs = 0;
    bool walksOnly = true;
    for (TravelRoute::Leg const& leg : route.legs)
    {
        if (TravelLegs::IsNoOp(leg))
            continue;
        if (leg.air && leg.nodes.size() == 2)
            chain.Add("air:" + std::to_string(TravelGraph::Instance().GetNode(leg.nodes.front()).id) + "-" +
                      std::to_string(TravelGraph::Instance().GetNode(leg.nodes.back()).id));
        else
            chain.Add(TravelRoute::LegTypeWord(leg.type));
        ++legs;
        walksOnly = walksOnly && leg.type == TravelRoute::LegType::Walk;
    }
    WorldLogFormat::Alternatives alternatives;
    if (!(legs == 1 && walksOnly) && bot->GetMapId() == data.dest.GetMapId())
    {
        float const yards =
            bot->GetExactDist(data.dest.GetPositionX(), data.dest.GetPositionY(), data.dest.GetPositionZ());
        alternatives.Add({"walk_direct", WorldLogFormat::WalkSeconds(yards, bot->GetSpeed(MOVE_RUN))});
    }
    alternatives.Add({"legs", static_cast<float>(legs)});
    if (route.roundabout > 0.0f)
        alternatives.Add({"stone", route.roundabout});
    char const* const reason = route.roundabout > 0.0f                    ? "no_roundabout"
                               : data.trip.replans || data.trip.spotFails ? "replan"
                                                                          : "search";
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Route, legs ? chain.View() : "here", reason,
                       route.totalSeconds, alternatives, data.tripId);
    LogPlannedWay(bot, data, route, reason);
}

// The Travel row of a start's rescue (PA160): the off-mesh recovery it took
char const* StartRescueSource(WorldTravel::OffMeshRecovery recovery)
{
    switch (recovery)
    {
        case WorldTravel::OffMeshRecovery::Jump:
            return "start_rescue:jump";
        case WorldTravel::OffMeshRecovery::Hearth:
            return "start_rescue:hearth";
        case WorldTravel::OffMeshRecovery::Snap:
            return "start_rescue:snap";
        case WorldTravel::OffMeshRecovery::Seen:
            return "start_rescue:seen";
        default:
            return "start_rescue:no_poly";
    }
}
}  // namespace

// A route's end nodes by walked yards (pathing PA115b; PA.23 item 4): of each end's scanned nodes (TravelRoute::
// EndCandidates) those one corner search over the bots' floor reaches first: outward from the start, and from the
// goal asked backwards, which finds the nodes that lead to it (PathGenerator::NearestByWalk: at most END_NODES
// within END_REACH_YARDS of walk, or the nearest alone). So a node a floor away is not taken and a node's walk is
// priced as walked. Asked here, on the bot's map thread, of the bot's map or of the goal's continent (a continent's
// mesh never changes and the call takes no query of that map); the route worker reads the answer from the request. An
// end the mesh says nothing of (no mesh tables, a place off the floor as on a deck or in deep water, an instance that
// is not the bot's) keeps the straight scan (NodeEnds::Pick)
static void EndsByWalk(Player* bot, TravelRoute::Request& request)
{
    TravelGraph const& graph = TravelGraph::Instance();
    if (!graph.IsReady())
        return;
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Travel::EndNodes")
                                                    : nullptr);
    for (bool const isStart : {true, false})
    {
        TravelRoute::Point const& end = isStart ? request.snapshot.position : request.goal;
        Map const* map = nullptr;
        if (end.mapId == bot->GetMapId())
            map = isStart && bot->GetTransport() ? nullptr : bot->GetMap();
        else if (Map const* other = sMapMgr->FindBaseMap(end.mapId); other && !other->Instanceable())
            map = other;
        if (!map)
            continue;
        std::vector<std::uint32_t> const nodes = TravelRoute::EndCandidates(graph, request, isStart);
        if (nodes.empty())
            continue;
        auto const ask = [&](float z, std::vector<std::uint32_t> const& asked)
        {
            std::vector<G3D::Vector3> points;
            points.reserve(asked.size());
            for (std::uint32_t const node : asked)
            {
                TravelGraphNode const& at = graph.GetNode(node);
                points.emplace_back(at.x, at.y, at.z);
            }
            return PathGenerator::NearestByWalk(map, G3D::Vector3(end.x, end.y, z), points, TravelRoute::END_NODES,
                                                TravelRoute::END_REACH_YARDS, isStart, !isStart);
        };
        PathGenerator::WalkEnds walked = ask(end.z, nodes);
        float swimYards = 0.0f;
        // Under water on a floor that joins no node: once more from the surface (an unknown answer keeps the first)
        float const surface = bot->GetLiquidData().Level;
        if (std::optional<float> const up = TravelRoute::SwimUpYards(isStart, walked.known && walked.ends.empty(),
                                                                     bot->IsInWater(), end.z, surface))
            if (PathGenerator::WalkEnds above = ask(surface, nodes); above.known && !above.ends.empty())
            {
                walked = std::move(above);
                swimYards = *up;
                LOG_DEBUG("playerbots", "[Route] {} start nodes asked from the surface, {:.0f} yd up", bot->GetName(),
                          swimYards);
            }
        if (!walked.known)
            continue;
        TravelRoute::EndChoice& choice = isStart ? request.startEnd : request.goalEnd;
        choice.known = true;
        std::string told;
        auto const take = [&](PathGenerator::WalkEnds const& ends, std::vector<std::uint32_t> const& asked)
        {
            for (PathGenerator::WalkEnd const& reached : ends.ends)
            {
                float const yards = reached.mapYards + swimYards;
                choice.nodes.push_back({asked[reached.index], yards});
                told += " " + std::to_string(graph.GetNode(asked[reached.index]).id) + ":" +
                        std::to_string(static_cast<int>(yards));
            }
        };
        take(walked, nodes);
        // Awareness-9 BE5: behind them those only a note keeps the bot from
        if (std::vector<std::uint32_t> const noted = TravelRoute::NotedEnds(graph, request, isStart); !noted.empty())
            take(ask(swimYards > 0.0f ? surface : end.z, noted), noted);
        TravelGraphNode const& nearest = graph.GetNode(nodes.front());
        LOG_DEBUG("playerbots",
                  "[Route] {} {} nodes by walk (id:yd):{}; {} asked, the nearest straight {} at {:.0f} yd, {} search "
                  "nodes",
                  bot->GetName(), isStart ? "start" : "goal", told.empty() ? " none" : told, nodes.size(), nearest.id,
                  TravelRoute::Distance(end, TravelRoute::Point{nearest.mapId, nearest.x, nearest.y, nearest.z}),
                  walked.nodes);
    }
}

// The direct walk's word (pathing PA.26 item 2; the user, 2026-12-07): a goal within DIRECT_YARDS straight of the bot
// on its map is walked directly only where one corner search from the bot reaches it within GoTo::ApproachBound of the
// straight line (an approach's bound and cost limit), priced by that way's walked yards; without such a way the graph
// decides. Asked here, on the bot's map thread; off the bot's map, aboard or farther: no direct walk
static void DirectWalkOf(Player* bot, TravelRoute::Request& request)
{
    request.direct.known = true;
    TravelRoute::Point const& from = request.snapshot.position;
    TravelRoute::Point const& to = request.goal;
    float const straight = TravelRoute::Distance(from, to);
    if (from.mapId != bot->GetMapId() || to.mapId != from.mapId || bot->GetTransport() ||
        (straight > TravelRoute::DIRECT_YARDS && !request.straight))
        return;

    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Travel::DirectWalk")
                                                    : nullptr);
    request.direct.yards =
        NewRpgInternal::BoundedWalk(bot, {from.x, from.y, from.z}, {to.x, to.y, to.z}, ::GoTo::ApproachBound(straight));
    LOG_DEBUG("playerbots", "[Route] {} direct walk to ({:.1f}, {:.1f}, {:.1f}), {:.0f} yd straight: {:.0f} yd walked",
              bot->GetName(), to.x, to.y, to.z, straight, request.direct.yards.value_or(-1.0f));
}

// From its ask the trip owns the bot's move (pathing G541): a move it did not order stops before the snapshot
static bool AskMustStop(Player* bot, HeldTrip const& data)
{
    bool const carried = bot->IsInFlight() || bot->GetTransport() ||
                         bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR) ||
                         bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == EFFECT_MOTION_TYPE;
    return TravelLegs::AskStopsMove(!bot->movespline->Finalized(), data.progress.Owns(bot->movespline->GetId()),
                                    carried);
}

bool NewRpgTravelAction::RequestRoute(HeldTrip& data)
{
    // While the steering layer holds the bot its move goes on, and the trip asks at a later update
    if (AskMustStop(bot, data) && !BotMotion::Stop(botAI, *bot, BotMotion::Clearing::All))
        return true;
    TravelRoute::Snapshot snapshot = TravelRoute::FillSnapshot(bot, botAI->GetTravel().NextRouteRequest());
    // Transports run (WT19; a failed ride's link is the record's, left out through the request). Flights only to
    // discovered nodes (the snapshot's taxi mask), their fares within the purse (the search's fare budget). The
    // hearthstone is a leg while its stone is in the bags and it is ready or cooling for at most the wait cap (the
    // search); not while the record refuses it (a hearth leg failed). A class teleport the bot knows likewise
    // GR26a (GR.27): a walk to the group's spot on the bot's own map uses no stone and no class teleport
    auto const* const quest = std::get_if<NewRpgInfo::DoQuest>(&botAI->rpgInfo.data);
    bool const toGroup = quest && data.dest.GetMapId() == bot->GetMapId() && data.dest == quest->spotWalk;
    if (toGroup || !TestConstraints::HearthAllowed(botAI->testConstraints))
    {
        snapshot.hasHearthstone = false;
        snapshot.teleports.clear();
    }
    snapshot.allowTransport = true;
    if (!TestConstraints::TaxiAllowed(botAI->testConstraints))
        snapshot.NoTaxi();
    if (!TestConstraints::OwnFlyingAllowed(botAI->testConstraints))  // nofly: a taxi is the bot's only flying
        snapshot.flyOutland = snapshot.flyNorthrend = false;
    // PA.53: a follower goes after a flying master below, as one that cannot fly
    if (botAI->GetTravel().TripHolder() == RpgStatus::FOLLOW_HOLDER)
        snapshot.flyOutland = snapshot.flyNorthrend = false;
    if (botAI->GetTravel().HoldsGhostTrip())
        snapshot.AsGhost();
    // With the plain copy of what the record of failed attempts refuses now (TravelLegs::NextRequest, CONTRACT C3)
    TravelRoute::Request request = TravelLegs::NextRequest(
        snapshot, {data.dest.GetMapId(), data.dest.GetPositionX(), data.dest.GetPositionY(), data.dest.GetPositionZ()},
        FailedAttempts::LiveEntries(botAI->GetTravel().Failures(), getMSTime()));
    request.freeRides = TestConstraints::RidesFree(botAI->testConstraints);     // a test's case that must ride
    request.straight = TestConstraints::WalksStraight(botAI->testConstraints);  // and one that must pass a place
    request.blocked = botAI->GetTravel().BlockedSpots();
    request.pastNotes = TravelLegs::MayPassNotes(data.trip);
    EndsByWalk(bot, request);
    DirectWalkOf(bot, request);
    data.goalWalks.clear();  // a leave's rest (TakeShortcut)
    for (TravelRoute::EndNode const& node : request.goalEnd.nodes)
        data.goalWalks.emplace_back(node.node, node.yards);
    data.startJoinsNone = TravelRoute::NodeEnds::JoinsNone(request.startEnd);
    TravelLegs::RouteWait const waiting{snapshot.requestId, snapshot.position.mapId, snapshot.takenMs, true,
                                        snapshot.position};
    auto const submit = [&]
    {
        return TravelRoute::RouteService::Instance().Submit(bot->GetGUID().GetRawValue(), request,
                                                            TravelRoute::ConfiguredParams());
    };
    if (!TravelProgress::SubmitRoute(data.route, waiting, submit))
    {
        // The graph is not loaded yet: never wait
        EndTrip(data, StatusEnd::Outcome::Abandoned, "no route service", "abort:no_service");
        return true;
    }
    botAI->GetTravel().TraceTravelInteraction("route_request", "issued");
    return true;
}

// A start that reaches no graph node (pathing PA160) is the record's entry at the bot's spot, not at its goal: no trip
// starts within PLACE_YARDS of it while the entry lives (the pickers' Offered, GoTo's step 2), so the bot no longer
// asks for goal after goal from there. On a floor that joined none of its scanned nodes and not aboard
// (FailedAttempts::Rules::RescueOf) a bot that stands still on solid ground, or floats still at the water's surface,
// jumps or is moved onto the nearest joined floor at once (pathing-2 PB.10), which clears the entry; refused there
// again once the entry expired, it gets the whole off-mesh recovery, its hearthstone before the short move. One left
// where it stands waits for the next repeat (10, 20, 40, 80 min). The trip whose bot the rescue moved onto joined floor
// asks its route once more from there (PD.5, AskAfterRescue); every other one, and a second refusal, ends no_route (its
// leg's reason, GoTo's word). A walk off the graph that finds no polygon under the bot is the same start refused
// (pathing G546), with joinsNone set
bool NewRpgTravelAction::StartRefused(HeldTrip& data, bool joinsNone)
{
    FailedAttempts::Failure failure;
    failure.spot = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    failure.goal = {data.dest.GetMapId(), data.dest.GetPositionX(), data.dest.GetPositionY(), data.dest.GetPositionZ()};
    std::optional<FailedAttempts::Noted> const noted =
        botAI->GetTravel().NoteFailure(FailedAttempts::NO_START_WORD, failure, data.tripId);
    // The booked refusals (amount 1: a repeat), not those told again while the entry lives (a replan's)
    if (noted && *noted != FailedAttempts::Noted::AlreadyLive)
        EventLog::Emit(bot, EventLog::EventType::Travel, "no_start", data.tripId,
                       *noted == FailedAttempts::Noted::Repeated ? 1 : 0);
    bool const rider = bot->GetTransport() || bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT);
    // A swimmer at the surface stays where it is as one on solid ground does (water-movement WM16): the main line's
    // bots, which do not swim, stood there and were helped
    bool const stays =
        StandsOnSolidGround() || (bot->IsInWater() && !Steering::UnderSurface(bot) && bot->movespline->Finalized());
    FailedAttempts::Rescue const rescue =
        noted ? FailedAttempts::Rules::RescueOf(*noted, joinsNone, rider, stays) : FailedAttempts::Rescue::None;
    TravelLegs::RescueMove move;
    if (rescue != FailedAttempts::Rescue::None)
        EventLog::Emit(bot, EventLog::EventType::Travel,
                       StartRescueSource(RecoverOffMesh(rescue == FailedAttempts::Rescue::Snap, &move)), data.tripId);
    if (TravelLegs::AskAfterRescue(data.trip, move))
    {
        AskRouteAgain(data);
        return true;
    }
    return LegFailed(data, TravelLegs::FailReason::NoRoute, FailedAttempts::NO_START_WORD.data());
}

// Planner-8 PQ14 (PQ.10): the links around the bot's spot are refused, so the search failed before it could try the
// goal. The spot gets the one entry, until the first of those links opens again, and the goal none: no trip is asked
// from here meanwhile, and what the bot does on the spot goes on. No rescue: the bot stands well
bool NewRpgTravelAction::SpotShutIn(HeldTrip& data, uint32 opensMs)
{
    WorldTravel::SightPoint const spot{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (botAI->GetTravel().NoteShutIn(spot, opensMs))
        EventLog::Emit(bot, EventLog::EventType::Travel, FailedAttempts::SHUT_IN_WORD.data(), data.tripId,
                       FailedAttempts::Rules::ShutInMs(opensMs, getMSTime()) / IN_MILLISECONDS);
    return LegFailed(data, TravelLegs::FailReason::NoRoute, FailedAttempts::SHUT_IN_WORD.data());
}

bool NewRpgTravelAction::TakeRoute(HeldTrip& data)
{
    uint32 const now = getMSTime();
    std::optional<TravelRoute::Answer> answer =
        TravelRoute::RouteService::Instance().TryTake(bot->GetGUID().GetRawValue());
    TravelRoute::Point const current{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    // A late or lost answer asks again from here, a few times per trip, before it fails the leg; the failing ask's why
    // goes into the trip row no_answer beside the leg's leg_failed:no_answer (WT64f)
    auto const askAgain = [&](std::optional<uint32> answerId)
    {
        char const* const why = TravelLegs::AskWhyWord(TravelLegs::WhyAskAgain(data.route, answerId, current, now));
        uint32 const waitedMs = now - data.route.requestedMs;
        // Held by the steering layer it cannot ask now: it asks as at its start once the bot is free. Counted here,
        // each update of the hold would spend one of its few asks
        if (AskMustStop(bot, data) && Steering::Refuses(botAI))
        {
            data.route.waiting = false;
            return true;
        }
        if (!TravelLegs::Resubmit(data.trip))
        {
            // With the move the bot has as the ask fails: its generator and the status it runs under
            WorldLog::Decision(
                bot, WorldLogFormat::DecisionKind::Trip, "no_answer", why, waitedMs / 1000.0f,
                {{"replans", static_cast<float>(data.trip.replans)},
                 {"generator", static_cast<float>(bot->GetMotionMaster()->GetCurrentMovementGeneratorType())},
                 {"status", static_cast<float>(botAI->rpgInfo.GetStatus())}},
                data.tripId);
            return LegFailed(data, TravelLegs::FailReason::NoAnswer);
        }
        botAI->GetTravel().TraceTravelInteraction("route_recovery", "resubmit");
        LOG_DEBUG("playerbots", "[Route] {} asked again: {} ({} ms since the request)", bot->GetName(), why, waitedMs);
        return RequestRoute(data);
    };
    auto const answerLate = [&] { return TravelLegs::NextDeadlineMs(data.trip, now, 0, &data.route) < 0; };
    if (!answer)
        return answerLate() ? askAgain(std::nullopt) : true;
    switch (TravelLegs::Judge(data.route, answer->requestId, current, now))
    {
        case TravelLegs::Verdict::Drop:
            return answerLate() ? askAgain(answer->requestId) : true;
        case TravelLegs::Verdict::Refresh:
            return askAgain(answer->requestId);
        case TravelLegs::Verdict::Apply:
            break;
    }

    data.route.waiting = false;
    TravelRoute::Result& route = answer->result;
    if (!route.ok)
    {
        // Why (PA56): the search's ends and the refusals it read (TravelRoute::SearchCounts)
        TravelRoute::SearchCounts const& counts = route.counts;
        LOG_DEBUG("playerbots",
                  "[Route] {} has no route: {} from ({}, {:.0f}, {:.0f}, {:.0f}) to ({}, {:.0f}, {:.0f}, {:.0f}), "
                  "replans {}; start nodes {}, goal nodes {}, expanded {}, refused walks {}, places {}, links {}, "
                  "takeoffs {}, flying {}, hearth {}, teleport {}, talk flight {}, no takeoff here {}",
                  bot->GetName(), TravelRoute::FailureWord(route.failure), bot->GetMapId(), bot->GetPositionX(),
                  bot->GetPositionY(), bot->GetPositionZ(), data.dest.GetMapId(), data.dest.GetPositionX(),
                  data.dest.GetPositionY(), data.dest.GetPositionZ(), data.trip.replans, counts.startNodes,
                  counts.goalNodes, route.expandedNodes, counts.refusedWalks, counts.refusedPlaces, counts.refusedLinks,
                  counts.refusedTakeoffs, counts.flyingRefused, counts.hearthRefused, counts.teleportRefused,
                  counts.talkFlightRefused, counts.noTakeoffHere);
        // Seconds until the first of the refused links the search met opens; 0: it met none (planner-8 PQ14)
        float const opensS =
            route.linkOpensMs
                ? static_cast<float>(FailedAttempts::Rules::ShutInMs(*route.linkOpensMs, now)) / IN_MILLISECONDS
                : 0.0f;
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Route, "none", TravelRoute::FailureWord(route.failure),
                           static_cast<float>(route.expandedNodes),
                           {{"start_nodes", static_cast<float>(counts.startNodes)},
                            {"goal_nodes", static_cast<float>(counts.goalNodes)},
                            {"refused", static_cast<float>(TravelRoute::RefusedCount(counts))},
                            {"opens_s", opensS}},
                           data.tripId);
        if (WorldLog::Active())
            LogPlannedWay(bot, data, route, "none");
        // AV5a: where creatures shut the way, a start without a walk or a way out is theirs, not a spot the bot is
        // stuck at: a spot's entry would refuse the next trip's start
        if (route.failure == TravelRoute::Failure::NoStartNode && !data.trip.wayBlocked)
            return StartRefused(data, data.startJoinsNone);
        if (TravelRoute::ShutIn(route) && !data.trip.wayBlocked)
            return SpotShutIn(data, *route.linkOpensMs);
        return LegFailed(data, TravelLegs::FailReason::NoRoute);
    }
    // Each start row once per trip (PA56: a first route of 0 s no longer writes them again at the replan)
    TravelLegs::StartRows const startRows = TravelLegs::TakeStartRows(data.trip, true);
    if (startRows.goal)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "start", RpgStatus::TripGoal(botAI, data.bindInn),
                           route.totalSeconds,
                           RpgStatus::StartStop(botAI, data.dest, static_cast<uint32>(route.legs.size())), data.tripId);
    if (startRows.event)
    {
        // The trip's clock starts at its start row, so the ends' seconds span the logged trip (the wait for the
        // first route is not counted; a trip that ends before this row counts from its pick)
        data.tripStartMs = now;
        data.estimateSeconds = route.totalSeconds;
        EventLog::Emit(bot, EventLog::EventType::Travel, "start", data.tripId, static_cast<int64>(route.totalSeconds));
        if (!data.place.empty())
            LOG_INFO("playerbots", "[Route] {} travel to {}: {} legs, {:.0f} s", bot->GetName(), data.place,
                     route.legs.size(), route.totalSeconds);
    }
    if (WorldLog::Active())
        LogRouteDecision(bot, data, route);
    if (route.pastNotes)
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "past_note", "only_way", route.totalSeconds,
                           {{"notes", static_cast<float>(route.pastNotes)}}, data.tripId);
    data.progress.AcceptRoute();
    data.routeSeconds = route.totalSeconds;
    LOG_DEBUG("playerbots",
              "[Route] {} to ({}, {:.0f}, {:.0f}, {:.0f}): {} legs, {:.0f} s; taken {} ms after the request (in combat "
              "{}, active {})",
              bot->GetName(), data.dest.GetMapId(), data.dest.GetPositionX(), data.dest.GetPositionY(),
              data.dest.GetPositionZ(), route.legs.size(), route.totalSeconds, now - data.route.requestedMs,
              bot->IsInCombat(), botAI->AllowActivity());
    if (route.legs.empty())
        return Arrive(data);  // already there
    data.trip.legs = std::move(route.legs);
    TravelLegs::StartLeg(data.trip, 0, now, GraphNodeAt);
    LogWalkPiece(bot, data.trip, "starts");
    // PA117c: the new route's start joins it at a node ahead, or leaves it for a goal near (TakeShortcut; a replan's
    // route too)
    TakeShortcut(botAI, bot, data);
    return true;
}
