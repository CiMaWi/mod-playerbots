/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <chrono>
#include <limits>
#include <string>
#include <utility>

#include "BotMotion.h"
#include "BotTravel.h"
#include "DetourNavMeshQuery.h"
#include "GoToRules.h"
#include "HeldTrip.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "Map.h"
#include "MapDefines.h"
#include "MeshMoveRules.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NewRpgAction.h"
#include "NewRpgInternal.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Steering.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelMgr.h"
#include "TravelProgress.h"
#include "TravelStillRules.h"
#include "TravelWalkRules.h"
#include "WalkCompare.h"
#include "WaterWay.h"
#include "WorldLog.h"

// The walk of the route follower's legs (WT64b, WT64g), for a held trip only. No status calls it: a status walks by
// GoTo (NewRpgGoTo.cpp), and its walk beyond a local piece is a trip whose legs are walked here, one judged order at a
// time (GoTo::Carried). A refused order fails the leg; no stepping stone, no straight line

namespace
{
static_assert(TravelWalk::PATH_NOPATH == PATHFIND_NOPATH &&
                  TravelWalk::PATH_NOT_USING_PATH == PATHFIND_NOT_USING_PATH &&
                  TravelWalk::PATH_FARFROMPOLY_END == PATHFIND_FARFROMPOLY_END &&
                  TravelWalk::PATH_FARFROMPOLY_START == PATHFIND_FARFROMPOLY_START,
              "TravelWalk reads the engine's PathType bits");
static_assert(TravelWalk::SEARCH_OUT_OF_NODES == DT_OUT_OF_NODES && TravelWalk::SEARCH_PARTIAL == DT_PARTIAL_RESULT,
              "TravelWalk reads Detour's status details");

// A walk probe slower than this writes its place to the debug log (pathing PA4: the place of the worst probe)
constexpr int64 SLOW_PROBE_MICROSECONDS = 5000;

// An order's engine answer as TravelWalk judges it: the type and what its end gains on dest
TravelWalk::EngineAnswer ReadWalkAnswer(Player* bot, PathGenerator const& path, bool result, WorldPosition const& dest)
{
    TravelWalk::EngineAnswer answer;
    answer.result = result;
    answer.type = path.GetPathType();
    G3D::Vector3 const& end = path.GetActualEndPosition();
    answer.gain = bot->GetExactDist(dest) - dest.GetExactDist(end.x, end.y, end.z);
    return answer;
}

// Why an order's or a judge's search fell short, the water's word first
TravelWalk::ProbeWhy WhyOf(PathGenerator const& path)
{
    return TravelWalk::WaterWhy(Acore::WaterWay::RefusalOf(path.GetCornerSearch().water),
                                TravelWalk::SearchWhy(path.GetPathType(), path.GetSearchStatus()));
}

// The piece a refused order was on (WT64i trace, debug log only): on a probed walk off the graph, the probed point it
// ordered (PieceTarget's index, from 1) or the walk's end, so that the probe's step ends can be held against it
std::string OrderWord(TravelLegs::Trip const& trip)
{
    if (trip.walk.Active())
        return "a graph link";
    TravelWalk::PieceWalk const& piece = trip.piece;
    if (!piece.For(trip.legIdx, trip.next))
        return "off the graph";
    if (piece.steps == 0)
        return "off the graph, unprobed";
    std::size_t const count = piece.orders.size();
    return piece.index < count ? Acore::StringFormat("off the graph, probed point {} of {} ({} steps)", piece.index + 1,
                                                     count, piece.steps)
                               : Acore::StringFormat("off the graph, the walk's end after {} probed points ({} steps)",
                                                     count, piece.steps);
}

// The yards a running spline has left along its own path (its time left at its speed): a committed walk is judged by
// the path it walks, not by the straight line to its end (PA69, G332)
float SplineYardsLeft(Unit const& unit)
{
    Movement::MoveSpline const& spline = *unit.movespline;
    // timeElapsed() is the core's name for the time left: Duration() - timePassed()
    return std::max(0, spline.timeElapsed()) / 1000.0f * spline.Velocity();
}

// The struck or refused order's row: its values for a time never measured and for the first order's motion
constexpr float NEVER_MS = -1.0f;
constexpr float FIRST_ORDER_YARDS = 9999.0f;

// A walk order struck as still (TravelWalk::StillOrder: refused at the second strike) or not carried, as one world-log
// row: `trip still_order` or `order_not_carried`, reason the steering layer's state word at its last step (`never`),
// value the ms since that step; strikes, yards moved since the last order and to the order's point, the walk's hold
// at that step and the ms since its last detour began. Written only on a strike or a refusal
void StillOrderRow(Player* bot, PlayerbotAI const* botAI, HeldTrip const& travel, bool carried, float moved,
                   float yards)
{
    if (!WorldLog::Active())
        return;
    Steering::LastStep const step = Steering::LastStepOf(botAI);
    uint32 const now = getMSTime();
    float const sinceStep = step.atMs ? static_cast<float>(getMSTimeDiff(step.atMs, now)) : NEVER_MS;
    float const sinceRound = step.walkBeginMs ? static_cast<float>(getMSTimeDiff(step.walkBeginMs, now)) : NEVER_MS;
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, carried ? "still_order" : "order_not_carried",
                       step.state ? step.state : "never", sinceStep,
                       {{"strikes", static_cast<float>(travel.walkStill)},
                        {"moved", std::min(moved, FIRST_ORDER_YARDS)},
                        {"yards", yards},
                        {"hold", static_cast<float>(step.hold)},
                        {"round_ms", sinceRound}},
                       travel.tripId);
}
}  // namespace

std::vector<uint8> NewRpgInternal::WayDivesOf(PathGenerator const& path, uint32 lakeEnd)
{
    auto const dived = [&path](uint32 point)
    {
        for (Acore::PathStretches::Stretch const& stretch : path.GetStretches())
            if (stretch.kind == Acore::PathStretches::StretchKind::Dive && stretch.from <= point && point <= stretch.to)
                return true;
        return false;
    };
    return TravelWalk::WayDives(path.GetPath(), lakeEnd, dived);
}

// One path call as the probe and an approach's judge read it (pathing PA4, PA5, PA115b): the call's result, the path's
// type, its points (forceDest off, as the follower's order asks it) and why it fell short (SearchWhy). For a bot on a
// map with mesh tables it is the corner search: one search, a way of any length or no way and why
TravelWalk::StepAnswer NewRpgInternal::AskTravelPath(Player* bot, TravelWalk::ProbePoint const& start,
                                                     TravelWalk::ProbePoint const& end, float costLimit)
{
    PathGenerator path(bot);
    path.SetCaller(Acore::CornerPath::Caller::TravelWalk);
    if (costLimit > 0.0f)
        path.SetPathCostLimit(costLimit);
    TravelWalk::StepAnswer answer;
    answer.result = path.CalculatePath(start.x, start.y, start.z, end.x, end.y, end.z, false);
    answer.type = path.GetPathType();
    uint32 const lakeEnd = Acore::PathStretches::LakeEnd(path.GetStretches());
    answer.lake = lakeEnd != 0;
    answer.points = TravelWalk::WayPoints(path.GetPath(), lakeEnd);
    answer.dives = WayDivesOf(path, lakeEnd);
    answer.why = WhyOf(path);
    return answer;
}

std::optional<float> NewRpgInternal::BoundedWalk(Player* bot, TravelWalk::ProbePoint const& from,
                                                 TravelWalk::ProbePoint const& to, float boundYards)
{
    return ::GoTo::WalkWithin(NewRpgInternal::AskTravelPath(bot, from, to, boundYards), to);
}

// The probe's one search (TravelWalk::ProbePiece, pathing PA115b): the order's own call to the walk's end, judged as
// the follower's order there. Its answer goes to the debug log (WT64i trace): its end, the judge's verdict and the
// search's reason
TravelWalk::PieceWalk NewRpgInternal::ProbeWalkPiece(Player* bot, TravelRoute::Point const& from,
                                                     TravelRoute::Point const& to, float arriveYards, bool fragment,
                                                     bool tilesLoaded)
{
    auto const step = [bot](TravelWalk::ProbePoint const& start, TravelWalk::ProbePoint const& end)
    {
        TravelWalk::StepAnswer const answer = NewRpgInternal::AskTravelPath(bot, start, end);
        TravelWalk::ProbePoint const last = answer.points.empty() ? start : answer.points.back();
        LOG_DEBUG("playerbots",
                  "[Route] {} probe from ({:.1f}, {:.1f}, {:.1f}): type 0x{:x}, {} points, {}, search {}; end ({:.1f}, "
                  "{:.1f}, {:.1f}) {:.1f} yd from the walk's end ({:.1f}, {:.1f}, {:.1f})",
                  bot->GetName(), start.x, start.y, start.z, answer.type, answer.points.size(),
                  ::GoTo::ProbeCarried(answer, start, end) ? "carried" : "not carried", TravelWalk::WhyWord(answer.why),
                  last.x, last.y, last.z, TravelWalk::Distance(last, end), end.x, end.y, end.z);
        return answer;
    };
    // The walk probe's count and time (PA3): the probes actually run (a fragment end or an unloaded tile calls no
    // path), one search each
    PerfMonitorScope scope(!fragment && tilesLoaded && PerfMonitor::IsEnabled()
                               ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Travel::WalkProbe")
                               : nullptr);
    // A refused probe's reason and a slow probe's place (pathing PA4; debug log only: one clock pair per probe)
    bool const trace = !fragment && tilesLoaded && sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG);
    auto const started = trace ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
    TravelWalk::PieceWalk piece =
        TravelWalk::StartPiece(fragment, tilesLoaded, from, to, arriveYards, step, ::GoTo::ProbeCarried);
    if (trace)
    {
        int64 const micros =
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
        if (piece.Refused() || micros >= SLOW_PROBE_MICROSECONDS)
            LOG_DEBUG(
                "playerbots",
                "[Route] {} walk probe on map {} from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, {:.1f}): {} {}, "
                "{} us",
                bot->GetName(), bot->GetMapId(), from.x, from.y, from.z, to.x, to.y, to.z,
                TravelWalk::ProbeWord(piece.probe), TravelWalk::WhyWord(piece.why), micros);
    }
    return piece;
}

WorldPosition NewRpgTravelAction::WalkOwnEnd(HeldTrip& data, TravelRoute::Point const& order)
{
    TravelRoute::Point own = std::exchange(data.trip.lastTarget, order);
    TravelWalk::PieceWalk const& piece = data.trip.piece;
    if (piece.standEnd && piece.For(data.trip.legIdx, data.trip.next))
        own = {own.mapId, piece.end.x, piece.end.y, piece.end.z};
    return WorldPosition(own.mapId, own.x, own.y, own.z);
}

bool NewRpgTravelAction::MoveFarTo(WorldPosition dest, WorldPosition const& ownEnd)
{
    auto* const travel = botAI->GetTravel().Trip();
    if (!travel)
        return false;
    // While the steering layer goes round a creature for the walk (AS18b, INTERFACE.md §19.7) the trip orders nothing:
    // the tick is a pause, never a refused order, and its walk clock is paused by its owner (Owner::Steer). It says
    // where it walks all the same (AV4e)
    if (Steering::Walks(botAI))
    {
        Steering::WalkGoesTo(botAI, ownEnd == WorldPosition() ? dest : ownEnd);
        return true;
    }
    // A refusal before the walk (a near teleport far from its last order, PlayerbotAI) orders nothing from here
    bool const refusedBefore = travel->walkRefused != TravelLegs::FailReason::None;
    bool moved = false;
    if (!refusedBefore)
        moved = !TravelLegs::HasWalkTarget(travel->trip, travel->bindInn)
                    ? OrderWalk(*travel, dest, ownEnd)
                    : TravelProgress::ContinueWalk(
                          travel->progress, [&] { return botAI->GetTravel().ReadTravelWalk(); },
                          [&] { return OrderWalk(*travel, dest, ownEnd); }, [&](char const* reason)
                          { botAI->GetTravel().TraceTravelInteraction("route_resume", reason); });

    TravelLegs::FailReason const refused = travel->walkRefused;
    if (refused == TravelLegs::FailReason::None)
        return moved;
    // A refused order is the leg's typed end (WT64g): the replan's, never another move. After the last leg (the inn's
    // last yards) the walk is stuck out of reach
    travel->walkRefused = TravelLegs::FailReason::None;
    if (travel->trip.legIdx < travel->trip.legs.size())
        return LegFailed(*travel, refused);
    return Arrive(*travel, true);
}

bool NewRpgTravelAction::OrderWalk(HeldTrip& travel, WorldPosition const& dest, WorldPosition const& ownEnd)
{
    TravelRoute::Point const at{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    // At most the place beyond the node, the last one given beyond it, then dest: a refusal asks no farther place again
    while (auto const beyond = TravelLegs::OrderThrough(travel.trip, at, NewRpgInternal::WalkLinkRow))
    {
        WorldPosition const place(beyond->at.mapId, beyond->at.x, beyond->at.y, beyond->at.z);
        // The trip says at each tick that it walks to the node (Steering::WalkGoesTo): the order's end lies beyond it
        if (std::optional<bool> const used =
                MoveFarToImpl(travel, place, ownEnd == WorldPosition() ? dest : ownEnd, beyond->point))
        {
            travel.trip.lastTarget = beyond->at;
            return *used;
        }
    }
    return MoveFarToImpl(travel, dest, ownEnd, std::nullopt).value_or(false);
}

std::optional<bool> NewRpgTravelAction::MoveFarToImpl(HeldTrip& travel, WorldPosition dest, WorldPosition const& ownEnd,
                                                      std::optional<std::uint32_t> through)
{
    if (dest == WorldPosition())
        return false;

    // The taxi or transport still owns movement. Consume the tick while the bot is aboard.
    if (bot->IsInFlight() || bot->GetTransport() || bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT))
        return true;

    // Water-movement WM8b: the dive ahead waits for a full breath
    if (BotMotion::FillsBreath(*botAI, *bot))
        return true;

    // A route follower's waypoints are graph nodes: the route search avoids stuck edges itself (StuckBook), so no
    // avoided-spot memo is read here (a status's refusal is GoTo's step 2)
    bool const newDest = dest != travel.walkTo;
    auto const takeDest = [&]
    {
        if (!newDest)
            return;
        travel.walkTo = dest;
        travel.walkOrderAt = WorldPosition();
        travel.walkOrderMs = 0;
        travel.walkStill = 0;
    };
    // An order through a node becomes the walk's only once the mesh's way is judged: refused, the order it runs on
    // stays
    if (!through)
        takeDest();

    // performance optimization
    if (!newDest && LaunchWaits(MovementPriority::MOVEMENT_NORMAL))
    {
        return false;
    }

    // Let previously committed movement finish before recomputing.
    //
    // A walk keeps an order to another place waiting for maxWaitForMove (default 5s) at the most, but a long path
    // (200+ yd routed around a mountain) takes 30+ seconds to walk. After 5s MoveFarTo comes to this gate. Without
    // this gate, DoMovePoint would call mm->Clear() and reissue MovePoint from the new bot position — and from a new
    // position mmap's partial-path endpoint often differs, so the bot gets clobbered mid-walk and ends up oscillating
    // (e.g. cave entrance -> inside cave -> cave entrance -> mountain base -> cave entrance...) around an unreachable
    // destination.
    //
    // If the bot is still actively walking toward its last committed point on the same map, just let the current spline
    // finish. The travel observer samples owned splines even while action delay or this gate prevents reissuing a move.
    //
    // A changed destination skips this gate: letting the old spline finish would keep walking the bot toward a target
    // it no longer has.
    //
    // A finalized move spline is no move to wait for, whatever the movement flags say: they can stay "moving" after the
    // spline ended (WU11b fix 13: Throke in the air, moving 71 s after its last move), and the gate held such a bot
    // forever.
    if (!newDest)
    {
        LastMovement& lastMove = AI_VALUE(LastMovement&, "last movement");
        if (bot->isMoving() && !bot->movespline->Finalized() && lastMove.lastMoveToMapId == bot->GetMapId())
        {
            float remaining = bot->GetExactDist(lastMove.lastMoveToX, lastMove.lastMoveToY, lastMove.lastMoveToZ);
            // Near its end in a straight line, the walk may still be long on its path: a dock point 2 yd off that the
            // mesh joins only through a long corridor was ordered again from each new spot, and the bot oscillated
            // on its first yards (PA69, G332: Bouldercrag's lift 149045, 133-point paths). The path left decides
            if (remaining <= 10.0f)
                remaining = SplineYardsLeft(*bot);
            if (remaining > 10.0f)
                return true;
        }
    }

    float const yards = bot->GetExactDist(dest);
    if (travel.progress.ShouldProbeOffMesh() && BotOffMesh())
    {
        travel.progress.Latch(TravelProgress::Overdue::OffMesh);
        return true;
    }

    // One judged order (WT64g; PLAN 3.20 (1), site 11): the path to dest, its answer judged before the move. Along a
    // graph link TravelWalk::Judge reads it first (WT58: a stored point off the mesh or without progress falls back to
    // the far node at the next tick; no path refuses the link, or, where the bot stands off the mesh, goes to the
    // off-mesh recovery). Then GoTo::Carried: the order is the carried path's end within reach of dest (beyond the
    // local range a carried end that gains on it), counted as kind travel_walk. A refused order, or an accepted one
    // that moved nothing (TravelWalk::StillOrder), is the leg's typed end (MoveFarTo); no other move is tried
    TravelWalk::LinkWalk* const walk = travel.trip.walk.Active() ? &travel.trip.walk : nullptr;
    // Every order is one search (pathing PA115b; for a bot the corner search, any length). It takes no search bound
    // (SearchBound.h): the order is the trip's own walk to its next point, whose way the travel graph planned
    PathGenerator path(bot);
    path.SetCaller(Acore::CornerPath::Caller::TravelWalk);
    bool result = false;
    {
        // A link walk's order, its cost (PA54, G201)
        PerfMonitorScope scope(
            walk && PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Travel::LinkOrder") : nullptr);
        result = path.CalculatePath(dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ());
    }
    G3D::Vector3 const& end = path.GetActualEndPosition();
    uint32 const type = path.GetPathType();
    float const lastStep = MeshMove::LastStep(path.GetPath());
    float const endYards = dest.GetExactDist(end.x, end.y, end.z);
    bool const carries = result && ::GoTo::Carried(type, endYards, TravelWalk::REACH_YARDS, yards);
    if (carries)
        if (std::optional<NearMoveRules::Place> const dive = BotMotion::DiveStart(path);
            dive && BotMotion::FillFirst(*botAI, *bot, bot->GetExactDist(dive->x, dive->y, dive->z)))
            return true;
    // A steering step since the last order (a hold, a way round) voids its comparison: the layer held or moved the
    // bot, and the hold ends in the layer's decision, never in a refused walk (planner-3 PV2, PV.1). So does anything
    // else that took the bot in between (PB13i)
    LastMovement& lastMove = AI_VALUE(LastMovement&, "last movement");
    TravelWalk::SinceOrder since;
    if (travel.walkOrderMs)
    {
        since.ageMs = getMSTimeDiff(travel.walkOrderMs, getMSTime());
        since.stepped = TravelWalk::SteppedSince(Steering::LastStepOf(botAI).atMs, travel.walkOrderMs);
        since.interrupted = travel.progress.Breaks() != travel.walkBreaks;
        since.movedElsewise = lastMove.msTime != travel.walkMoveMs;
    }
    if (through)
    {
        TravelWalk::EngineAnswer answer = ReadWalkAnswer(bot, path, result, dest);
        answer.result = carries;
        if (!TravelWalk::JudgeThrough(travel.trip.walk, *through, answer, path.GetPath(),
                                      travel.trip.waypoints[travel.trip.next].at))
            return std::nullopt;
        takeDest();
    }
    else if (walk)
    {
        TravelWalk::Mode const mode = walk->mode;
        std::uint32_t const point = walk->point;
        TravelWalk::Verdict const verdict = TravelWalk::Judge(
            *walk, ReadWalkAnswer(bot, path, result, dest), since.stepped || since.interrupted || since.movedElsewise);
        bool const offMeshRefusal = verdict == TravelWalk::Verdict::Refuse && BotOffMesh();
        // PA54 trace (debug log, once per link: the walk leaves its mode): why a link fell back from its stored points
        // or its far-node order, and where the bot stood (G134, Revantusk, Vetteri)
        if (verdict == TravelWalk::Verdict::Fallback || offMeshRefusal)
        {
            TravelGraph const& graph = TravelGraph::Instance();
            std::size_t const count =
                walk->link == TravelWalk::NO_LINK ? 0 : graph.PathOf(graph.GetLink(walk->link)).size();
            LOG_DEBUG("playerbots",
                      "[Route] {} link {}>{} falls back from {} point {}/{}: {}, type 0x{:x}, {} strikes, order "
                      "({:.1f}, {:.1f}, {:.1f}) {:.0f} yd, {} path points; at ({:.1f}, {:.1f}, {:.1f})",
                      bot->GetName(), graph.GetNode(walk->from).id, graph.GetNode(walk->to).id,
                      mode == TravelWalk::Mode::Stored ? "stored" : "far-node",
                      point == TravelWalk::NO_POINT ? -1 : static_cast<int64>(point) + 1, count,
                      offMeshRefusal ? "refused off the mesh" : TravelWalk::FallbackWhy(*walk), path.GetPathType(),
                      walk->strikes, dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ(), yards,
                      path.GetPath().size(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        }
        if (verdict == TravelWalk::Verdict::Fallback)
            return true;
        if (offMeshRefusal)
        {
            walk->mode = TravelWalk::Mode::Fallback;
            travel.progress.Latch(TravelProgress::Overdue::OffMesh);
            return true;
        }
    }
    bool const carried = carries && (!walk || walk->mode != TravelWalk::Mode::Refused);
    float const moved = travel.walkOrderAt == WorldPosition() ? std::numeric_limits<float>::max()
                                                              : bot->GetExactDist(travel.walkOrderAt);
    std::uint8_t const strikesBefore = travel.walkStill;
    bool const still = carried && TravelWalk::StillSince(travel.walkStill, !newDest, moved, yards, since);
    if (!carried || still || travel.walkStill > strikesBefore)
        StillOrderRow(bot, botAI, travel, carried, moved, yards);
    if (still)
        WalkCompare::GaveUp(travel.walkTwin, botAI, "no_way");
    if (!carried || still)
    {
        LOG_DEBUG("playerbots",
                  "[Route] {} walk order to ({:.1f}, {:.1f}, {:.1f}) {:.0f} yd refused, {}: type 0x{:x}, last step "
                  "{:.1f} yd, end ({:.1f}, {:.1f}, {:.1f}) {:.1f} yd from it, {}; from ({:.1f}, {:.1f}, {:.1f}), {} "
                  "path points, search {}",
                  bot->GetName(), dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ(), yards,
                  OrderWord(travel.trip), type, lastStep, end.x, end.y, end.z, endYards,
                  carried ? "it moved nothing" : "not carried", bot->GetPositionX(), bot->GetPositionY(),
                  bot->GetPositionZ(), path.GetPath().size(), TravelWalk::WhyWord(WhyOf(path)));
        if (walk)
            walk->mode = TravelWalk::Mode::Refused;
        travel.walkRefused =
            TravelLegs::WaterReason(travel.trip, carried ? TravelWalk::ProbeWhy::None : WhyOf(path),
                                    walk ? TravelLegs::FailReason::NoPath : TravelLegs::FailReason::NoWalk);
        // The next walk's first order, also to this place, has no order before it (PB13i)
        travel.walkOrderAt = WorldPosition();
        travel.walkOrderMs = 0;
        travel.walkStill = 0;
        return true;
    }
    if (!MoveCounted(bot->GetMapId(), end.x, end.y, end.z, MeshMove::Kind::TravelWalk, path))
        return false;
    // AT61b: the order is the carried path's end; the walk's own end is ownEnd, else dest (the walk's choice judges on
    // to it). An order through a node ends at dest, beyond the node the trip walks to
    WorldPosition const& place = ownEnd == WorldPosition() ? dest : ownEnd;
    WorldPosition const& own = through ? dest : place;
    Steering::NoteWalkEnd(botAI, end.x, end.y, own.GetPositionX(), own.GetPositionY(), own.GetPositionZ(), place);
    // WT64i traces (debug log only, no fix): an order taken again without motion (a still strike; the next such order
    // is refused) with the spline it left, and an order beyond the local range taken on its gain alone (LEG_GAIN_YARDS:
    // its end out of reach of dest); the bot's next order or its leg's end says how each ended
    if (travel.walkStill > 0 || (yards > ::GoTo::LOCAL_RANGE_YARDS && endYards > TravelWalk::REACH_YARDS))
        LOG_DEBUG("playerbots",
                  "[Route] {} walk order to ({:.1f}, {:.1f}, {:.1f}) {:.0f} yd taken, {}: type 0x{:x}, last step "
                  "{:.1f} yd, end ({:.1f}, {:.1f}, {:.1f}) {:.1f} yd from it, {:.1f} yd from the last order's start "
                  "(strike {}); spline {} {} ms {} segments, generator {}, {}",
                  bot->GetName(), dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ(), yards,
                  travel.walkStill > 0 ? "still" : "on its gain", type, lastStep, end.x, end.y, end.z, endYards,
                  moved == std::numeric_limits<float>::max() ? -1.0f : moved, travel.walkStill,
                  bot->movespline->Finalized() ? "finalized" : "live", bot->movespline->Duration(),
                  bot->movespline->Initialized() ? bot->movespline->MaxPathIdx() + 1 : 0,
                  static_cast<int>(bot->GetMotionMaster()->GetCurrentMovementGeneratorType()), OrderWord(travel.trip));
    travel.walkMoveMs = lastMove.msTime;
    if (!TravelWalk::SameOrder(since.ageMs))
    {
        travel.walkOrderAt = WorldPosition(bot);
        travel.walkOrderMs = getMSTime();
        travel.walkBreaks = travel.progress.Breaks();
    }
    return true;
}
