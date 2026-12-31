/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

#include "BotMotion.h"
#include "BotTactics.h"
#include "BotTravel.h"
#include "EventLog.h"
#include "FailedAttemptRules.h"
#include "FollowRules.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NearMoveProbe.h"
#include "NewRpgAction.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "ReachCounter.h"
#include "StandRules.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "Transport.h"
#include "TravelGraph.h"
#include "WaypointMovementGenerator.h"
#include "WorldLog.h"

// The follower's side of travel (WT70d, WT70e, pathing PA170; split from NewRpgTransport.cpp by concern): a follower at
// its master's vessel (the boarding and leaving rows of the stop it stands at, the owed ride, the master's boarding
// stop) and the far rule (FollowRules.h: the trip to a master far behind, the floor round a master off the floor, the
// wait). The vessel readings and the deck walk come from the transport leg's file (NewRpgInternal.h)

namespace NewRpgInternal
{
// A bot on its own transport leg leaves the vessel to the leg: the follower's step does nothing
bool OnOwnTransportLeg(PlayerbotAI* botAI)
{
    BotTravel const& travel = botAI->GetTravel();
    HeldTrip const* const trip = travel.Trip();
    return trip && (travel.StepInHand().Of(TravelLegs::CrossFor::Trip) || AtTransportLeg(trip->trip));
}

// The master's bot AI when its followers may read its travel (a bot master's leg, PA170 design case 3); null for a
// player and for a bot under the test row asplayer, which its followers follow as a player (design §5, §8)
PlayerbotAI* LegReadableAI(Player* master)
{
    PlayerbotAI* const masterAI = master ? GET_PLAYERBOT_AI(master) : nullptr;
    return masterAI && !TestConstraints::FollowedAsPlayer(masterAI->testConstraints) ? masterAI : nullptr;
}

TravelRoute::Leg const* MasterLegOn(Player* master, Transport const& vessel)
{
    PlayerbotAI* const masterAI = LegReadableAI(master);
    auto const* const travel = masterAI ? masterAI->GetTravel().Trip() : nullptr;
    if (!travel || !AtTransportLeg(travel->trip))
        return nullptr;
    TravelRoute::Leg const& leg = travel->trip.legs[travel->trip.legIdx];
    return leg.object == vessel.GetEntry() ? &leg : nullptr;
}

// The stop a bot master leaves the vessel both ride at: its transport leg's far stop record while that leg's vessel is
// the one ridden (null for a master without one: a player, a bot off its transport leg). O(1)
TravelCrossing::Stop const* MasterLeavesAt(Player* master, Transport const& vessel)
{
    TravelRoute::Leg const* const leg = MasterLegOn(master, vessel);
    return leg ? TravelGraph::Instance().Crossings().At(leg->crossTo) : nullptr;
}

// Whether the master, off the owed vessel, stands nearer the bot's stop (its first boarding row's dock point) than the
// stop the bot would leave at (its first leaving row's): it came back (WT70e, PLAN 3.21 (8))
bool MasterBack(Player* master, TravelCrossing::Stop const& from, TravelCrossing::Stop const& to)
{
    if (!from.boardCount || !to.leaveCount)
        return false;
    TravelCrossing::Spot const& homeDock = from.board[0].dock;
    TravelCrossing::Spot const& farDock = to.leave[0].dock;
    return master->GetExactDist(homeDock.x, homeDock.y, homeDock.z) <
           master->GetExactDist(farDock.x, farDock.y, farDock.z);
}

// A bot master on its way onto its transport leg's vessel (PA170, design case 3 rule 1): its leg while it walks to the
// boarding stop's dock, waits there or crosses (not yet aboard), with the leg's vessel found in O(1) (a car by the
// spawn its stop record names, a ship or zeppelin by the guid its scans saw; null: not found). A player has no leg
struct MasterBoarding
{
    TravelRoute::Leg const* leg{nullptr};
    TravelLegs::Boarding state{TravelLegs::Boarding::Approach};
    Transport* car{nullptr};
};

MasterBoarding MasterBoardsAt(Player* master)
{
    MasterBoarding boarding;
    PlayerbotAI* const masterAI = LegReadableAI(master);
    auto const* const travel = masterAI ? masterAI->GetTravel().Trip() : nullptr;
    if (!travel || !TravelLegs::PacesFollowers(travel->trip) || travel->trip.passengerGuid)
        return boarding;
    TravelLegs::Trip const& trip = travel->trip;
    if (trip.boarding != TravelLegs::Boarding::Approach && trip.boarding != TravelLegs::Boarding::Wait &&
        trip.boarding != TravelLegs::Boarding::Board)
        return boarding;
    TravelRoute::Leg const& leg = trip.legs[trip.legIdx];
    TravelCrossing::Stop const* const record = TravelGraph::Instance().Crossings().At(leg.crossFrom);
    if (!record)
        return boarding;
    boarding.leg = &leg;
    boarding.state = trip.boarding;
    Transport* const car = record->guid      ? CarBySpawn(*master->GetMap(), record->guid, leg.object)
                           : trip.sight.guid ? master->GetMap()->GetTransport(ObjectGuid(trip.sight.guid))
                                             : nullptr;
    boarding.car = car && car->GetEntry() == leg.object ? car : nullptr;
    return boarding;
}

// A follower ashore whose bot master heads for its boarding stop (PA170, design case 3 rule 1): that stop, Board, posed
// unless the vessel stands there and the master crosses (the vessel returned then); no work for a master on no such leg
// or a follower beyond TravelLegs::FOLLOWER_NEAR_YARDS of the stop (it follows or travels)
// A player master's stop (PA170 design §5, rule (b) step 1): a stop whose boarding dock points the master stands within
// TravelLegs::PLAYER_STOP_YARDS of, searched once per FollowFar::POSE_MS per follower (the stop records: a few hundred
// map tests). NO_STOP: none
std::uint32_t PlayerMasterStop(Player* bot, Player* master)
{
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI || master->GetTransport())
        return TravelCrossing::NO_STOP;
    FollowFar::Memo& memo = botAI->GetTravel().FollowMemo();
    uint32 const now = getMSTime();
    if (memo.poseMs && getMSTimeDiff(memo.poseMs, now) < FollowFar::POSE_MS)
        return memo.poseStop;
    memo.poseMs = std::max<uint32>(now, 1);
    memo.poseStop = TravelCrossing::NO_STOP;
    TravelRoute::Point const at{master->GetMapId(), master->GetPositionX(), master->GetPositionY(),
                                master->GetPositionZ()};
    TravelCrossing::Index const& crossings = TravelGraph::Instance().Crossings();
    for (TravelCrossing::Stop const& stop : crossings.All())
    {
        if (TravelLegs::NearStopRows(stop, at, TravelCrossing::Direction::Board, TravelLegs::PLAYER_STOP_YARDS))
        {
            memo.poseStop = crossings.IndexOf(stop);
            break;
        }
    }
    return memo.poseStop;
}

// A follower of a player master (or one under asplayer) at a stop (rule (b) step 1): the master's intent is read only
// from where it stands. Standing at a stop's dock, the follower near that stop takes its own boarding row there and
// waits at its dock point (posed), boarding nothing; it crosses when the master steps aboard (FollowVessel's vessel
// branch), and follows again once the master leaves the stop's reach. No timetable is guessed
void PlayerMasterPose(Player* bot, Player* master, TravelLegs::FollowView& view)
{
    std::uint32_t const index = PlayerMasterStop(bot, master);
    TravelCrossing::Stop const* const record = TravelGraph::Instance().Crossings().At(index);
    TravelRoute::Point const at{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (!record || !TravelLegs::NearStop(*record, at))
        return;
    view.stop = record;
    view.stopIndex = index;
    view.direction = TravelCrossing::Direction::Board;
    view.posed = true;
}

Transport* MasterBoardingView(Player* bot, Player* master, TravelLegs::FollowView& view)
{
    MasterBoarding const boarding = MasterBoardsAt(master);
    if (!boarding.leg)
    {
        if (!LegReadableAI(master))
            PlayerMasterPose(bot, master, view);
        return nullptr;
    }
    TravelCrossing::Stop const* const record = TravelGraph::Instance().Crossings().At(boarding.leg->crossFrom);
    TravelRoute::Point const at{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (!record || !TravelLegs::NearStop(*record, at))
        return nullptr;
    view.stop = record;
    view.stopIndex = boarding.leg->crossFrom;
    view.direction = TravelCrossing::Direction::Board;
    Transport* const car = boarding.car;
    bool const stands = car && TransportGeometry::Available(*bot, *car) && StopStoodAt(*car) == record;
    view.posed = !stands || boarding.state != TravelLegs::Boarding::Board;
    if (!stands)
        return nullptr;
    uint32 periodMs = 0;
    view.vessel = car->GetGUID().GetRawValue();
    view.entry = car->GetEntry();
    ReadProgress(car, periodMs, view.progressMs);
    view.periodMs = periodMs;
    return car;
}

// The vessel a follower works at and the direction: an owed ride's vessel (WT70e; by its guid on the bot's map, null
// while it is on another), else the master aboard and the bot not, the master's vessel (Board); the bot aboard and its
// master not, its own (Leave); else none. With it the stop the vessel stands at (one StopAt search), that record's
// index, the vessel's progress and period, who stands on it, a bot master's leg's stops and, owing, the owed stops'
// records and whether the master came back. Both aboard the same vessel: no stop, the stop the master leaves it at
// (ahead)
Transport* FollowVessel(Player* bot, Player* master, TravelLegs::FollowCrossing const& follow,
                        TravelLegs::FollowView& view)
{
    Transport* const masterVessel = master->GetTransport();
    Transport* const ridden = bot->GetTransport();
    TravelCrossing::Index const& crossings = TravelGraph::Instance().Crossings();
    uint32 periodMs = 0;
    if (ridden && ridden == masterVessel)
    {
        view.vessel = ridden->GetGUID().GetRawValue();
        view.entry = ridden->GetEntry();
        view.aboard = view.masterAboard = true;
        view.ahead = TransportGeometry::Available(*bot, *ridden) ? MasterLeavesAt(master, *ridden) : nullptr;
        if (view.ahead)
        {
            view.aheadIndex = crossings.IndexOf(*view.ahead);
            ReadProgress(ridden, periodMs, view.progressMs);
        }
        return ridden;
    }
    Transport* vessel = nullptr;
    if (follow.owed.vessel)
        vessel = bot->GetMap()->GetTransport(ObjectGuid(follow.owed.vessel));
    else if (masterVessel && !ridden)
        vessel = masterVessel;
    else if (ridden && !masterVessel)
        vessel = ridden;
    if (follow.owed.vessel)
    {
        view.owedStop = crossings.At(follow.owed.from);
        view.owedLeave = crossings.At(follow.owed.to);
        // No exit named (a player master): back is at a boarding dock point of the owed stop
        view.masterBack =
            !masterVessel && view.owedStop &&
            (view.owedLeave
                 ? MasterBack(master, *view.owedStop, *view.owedLeave)
                 : TravelLegs::NearStopRows(
                       *view.owedStop,
                       {master->GetMapId(), master->GetPositionX(), master->GetPositionY(), master->GetPositionZ()},
                       TravelCrossing::Direction::Board, TravelLegs::PLAYER_STOP_YARDS));
    }
    if (!vessel)
        return follow.owed.vessel || ridden || masterVessel ? nullptr : MasterBoardingView(bot, master, view);
    view.vessel = vessel->GetGUID().GetRawValue();
    view.entry = vessel->GetEntry();
    view.aboard = ridden == vessel;
    view.masterAboard = masterVessel == vessel;
    if (view.aboard)
        view.direction = TravelCrossing::Direction::Leave;
    if (!TransportGeometry::Available(*bot, *vessel))
        return vessel;
    ReadProgress(vessel, periodMs, view.progressMs);
    view.periodMs = periodMs;
    view.stop = StopStoodAt(*vessel);
    if (view.stop)
        view.stopIndex = crossings.IndexOf(*view.stop);
    // An owed ride with no exit named (a player master): the stop the vessel stands at while the master, off it, stands
    // at that stop's leaving docks is where the master stepped off (rule (b) step 2), the follower's exit
    if (follow.owed.vessel && follow.owed.to == TravelCrossing::NO_STOP && !view.masterAboard && view.stop &&
        view.stopIndex != follow.owed.from &&
        TravelLegs::NearStopRows(
            *view.stop, {master->GetMapId(), master->GetPositionX(), master->GetPositionY(), master->GetPositionZ()},
            TravelCrossing::Direction::Leave, TravelLegs::PLAYER_STOP_YARDS))
        view.masterOffAt = view.stopIndex;
    TravelRoute::Leg const* const masterLeg =
        view.masterAboard && !view.aboard ? MasterLegOn(master, *vessel) : nullptr;
    if (masterLeg)
    {
        view.masterFrom = masterLeg->crossFrom;
        view.masterTo = masterLeg->crossTo;
    }
    // Aboard, the master crossing onto the same vessel at the stop it stands at (PA170): the bot stays aboard
    if (view.aboard && !view.masterAboard && view.stop && !follow.owed.vessel)
    {
        MasterBoarding const boarding = MasterBoardsAt(master);
        view.hold = boarding.leg && boarding.state == TravelLegs::Boarding::Board &&
                    boarding.leg->object == vessel->GetEntry() && boarding.leg->crossFrom == view.stopIndex;
    }
    return vessel;
}

// The master a follower works with: in the world in the bot's own map (the same Map object) and within the reach (map
// chunks MC35: so on this map thread and in its task, the step reads the master's travel data; BotTravel's
// MasterTransportGuid asks the same), and the bot alive (the follow
// strategy, and with it the "follow aboard" trigger, is in the dead engine too: a dead bot takes no deck walk and no
// crossing). Else none: the step has nothing to do
Player* FollowedMaster(PlayerbotAI* botAI, Player* bot)
{
    Player* const master = botAI->GetMaster();
    return master && bot->IsAlive() && master->IsInWorld() && bot->IsInWorld() && master->FindMap() == bot->FindMap() &&
                   !ReachCounter::Far(*bot, *master)
               ? master
               : nullptr;
}

// A follower at its master's vessel (WT70d, PLAN 3.21 (8); BotTravel::FollowAboard): the master aboard and the bot not,
// the boarding rows of the stop that vessel stands at; the bot aboard and its master not, the leaving rows of its own
// vessel's stop. The rules decide (TravelLegs::FollowStep); this reads the vessel (one StopAt search), issues the deck
// walk and the crossing by the leg's own functions, and hands a walk to the dock point back to the follow action
TravelLegs::FollowAct FollowAboardStep(PlayerbotAI* botAI, Player* bot, Position& walkTo)
{
    using TravelLegs::CrossFor;
    BotTravel& travel = botAI->GetTravel();
    TravelLegs::FollowCrossing& follow = travel.FollowState();
    Player* const master = FollowedMaster(botAI, bot);
    if (!master || OnOwnTransportLeg(botAI))
        return TravelLegs::FollowAct::None;
    Transport* const ridden = bot->GetTransport();
    TravelLegs::FollowView view;
    view.nowMs = getMSTime();
    view.outcome = TakePassengerOutcome(*bot, CrossFor::Follower);
    Transport* const vessel = FollowVessel(bot, master, follow, view);
    TravelCrossing::Stop const* const stop = view.stop;
    view.bot = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    if (ridden)
        view.offset = OffsetOf(*bot);
    std::vector<TravelLegs::TransportNote> notes;
    TravelLegs::FollowDecision const decision = TravelLegs::FollowStep(follow, view, notes);
    // A crossing the rules track no more (no outcome after CROSS_MAX_MS) is discarded, as the leg's is (StepTravel):
    // the next deck walk or crossing needs its place free
    if (!follow.crossing.begunMs)
        travel.DiscardStep(CrossFor::Follower);
    TravelCrossing::Stop const* const shown = stop            ? stop
                                              : !decision.row ? nullptr
                                              : view.ahead    ? view.ahead
                                                              : view.owedStop;
    if (shown && sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
    {
        // Only while the vessel stands at a stop with a record, or riding ahead of the master's docking: a few lines a
        // docking (act 0: nothing to do; dir ahead, owed: left_ms is the time until that docking)
        std::int64_t const leftMs = !stop ? TravelLegs::DocksInMs(*shown, view.progressMs)
                                    : stop->hasWindow && stop->periodMs
                                        ? TravelLegs::WindowLeftMs(*stop, view.progressMs)
                                        : -2;
        TravelCrossing::Row const* const row = decision.row;
        LOG_DEBUG("playerbots",
                  "[Route] follow_aboard bot={} entry={} stop={} dir={} act={} spent={} dock_yd={:.1f} deck_yd={:.1f} "
                  "left_ms={} move_s={:.2f}",
                  bot->GetGUID().GetCounter(), shown->entry, shown->stop,
                  !stop                                                ? (view.ahead ? "ahead" : "owed")
                  : view.direction == TravelCrossing::Direction::Board ? "board"
                                                                       : "leave",
                  static_cast<int>(decision.act), follow.crossing.row,
                  row ? bot->GetExactDist(row->dock.x, row->dock.y, row->dock.z) : -1.0f,
                  ridden && row ? TravelLegs::OffsetYards(view.offset, row->deck) : -1.0f, leftMs,
                  decision.move.seconds);
    }
    bool const crosses = travel.StepInHand().Of(CrossFor::Follower) != nullptr;
    switch (decision.act)
    {
        case TravelLegs::FollowAct::Walk:
            walkTo.Relocate(decision.row->dock.x, decision.row->dock.y, decision.row->dock.z);
            break;
        case TravelLegs::FollowAct::Deck:
            if (!crosses && PrepareTransportMove(*bot) &&
                !DeckMove(botAI, *bot, nullptr, *vessel, decision.row->deck, "follow"))
            {
                if (stop)
                    TravelLegs::CrossRowRefused(follow.crossing, *stop, notes);
                else
                    follow.aheadRefused = true;  // no row is spent; not asked again on this ride
            }
            break;
        case TravelLegs::FollowAct::Cross:
            if (!crosses && PrepareTransportMove(*bot))
            {
                IssueCrossing(*bot, CrossFor::Follower, *vessel, *decision.row, view.direction);
                if (travel.StepInHand().Of(CrossFor::Follower))
                {
                    TravelLegs::CrossBegun(follow.crossing, *stop, view.nowMs, notes);
                    travel.StepInHand().amount = follow.crossing.amount;
                }
            }
            break;
        default:
            break;
    }
    for (TravelLegs::TransportNote const& note : notes)
        EventLog::Emit(bot, EventLog::EventType::Transport, TravelLegs::TransportSource(note.event), note.entry,
                       note.amount);
    return decision.act;
}

// Whether a follower has work at its master's vessel (TravelLegs::FollowDue; the "follow aboard" trigger and action):
// a crossing under way, the vessel at a stop with an unspent row, or riding with its master the walk ahead of the
// master's docking. The StopAt search runs only while one of the bot and its master stands on a vessel and the other
// does not; riding together it reads the master's leg (O(1))
bool FollowAboardDue(PlayerbotAI* botAI, Player* bot, TravelLegs::FollowCrossing const& follow)
{
    Player* const master = FollowedMaster(botAI, bot);
    if (!master || OnOwnTransportLeg(botAI))
        return false;
    TravelLegs::FollowView view;
    FollowVessel(bot, master, follow, view);
    return TravelLegs::FollowDue(follow, view);
}

// A follower's pace (TravelLegs::FollowPaceMs; BotTravel::PaceMs): its own step around a docking, else its master's
// transport leg's pace (the master's travel data, read on this map thread as MasterLeavesAt does), else none
std::optional<uint32> FollowAboardPaceMs(PlayerbotAI* botAI, Player* bot, TravelLegs::FollowCrossing const& follow)
{
    Player* const master = FollowedMaster(botAI, bot);
    if (!master || OnOwnTransportLeg(botAI))
        return std::nullopt;
    PlayerbotAI* const masterAI = LegReadableAI(master);
    auto const* const travel = masterAI ? masterAI->GetTravel().Trip() : nullptr;
    std::optional<uint32> masterMs;
    if (travel && TravelLegs::PacesFollowers(travel->trip))
        masterMs = TransportLegPaceMs(*master, travel->trip, botAI->GetBotSkill().GetCheckStaggerMs());
    TravelLegs::FollowView view;
    FollowVessel(bot, master, follow, view);
    return TravelLegs::FollowPaceMs(follow, view, masterMs);
}

// A docking of the vessel's stops is near, by its place in its period: the one stop, or any with rows
static bool NearsStop(Transport* vessel, TravelCrossing::Stop const* only)
{
    uint32 periodMs = 0;
    uint32 progressMs = 0;
    ReadProgress(vessel, periodMs, progressMs);
    if (only)
        return TravelLegs::DockingNear(TravelLegs::DocksInMs(*only, progressMs));
    for (TravelCrossing::Stop const& stop : TravelGraph::Instance().Crossings().StopsOf(vessel->GetEntry()))
        if (stop.leaveCount && TravelLegs::DockingNear(TravelLegs::DocksInMs(stop, progressMs)))
            return true;
    return false;
}

// Asked by the meal and the mount rule, with the reads of the follower's pace. Beside a person at a ship's dock the
// ship is looked for on the map: one that is not on it docks not yet. A bot told to stay has no edge ahead: the step
// runs with the follow strategy alone, and a crossing or an owed ride it left open would hold the bot for good
bool FollowNearsEdge(PlayerbotAI* botAI, Player* bot)
{
    if (!botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT))
        return false;
    Player* const master = FollowedMaster(botAI, bot);
    if (!master || master == bot || OnOwnTransportLeg(botAI))
        return false;
    TravelLegs::FollowCrossing const& follow = botAI->GetTravel().FollowState();
    TravelLegs::FollowView view;
    FollowVessel(bot, master, follow, view);
    PlayerbotAI* const masterAI = LegReadableAI(master);
    HeldTrip const* const trip = masterAI ? masterAI->GetTravel().Trip() : nullptr;
    std::optional<bool> leaderHolds;
    bool docks = false;
    if (trip && AtTransportLeg(trip->trip))
        leaderHolds = LegHoldsUpkeep(trip->trip);
    else if (Transport* const ridden = bot->GetTransport())
        docks = TransportGeometry::Available(*bot, *ridden) && NearsStop(ridden, nullptr);
    else if (view.stop && view.posed)
    {
        docks = !view.stop->hasWindow || !view.stop->periodMs;
        if (!docks)
            for (Transport* const ship : bot->GetMap()->GetAllTransports())
                docks = docks || (ship && ship->IsInWorld() && ship->GetEntry() == view.stop->entry &&
                                  NearsStop(ship, view.stop));
    }
    return TravelLegs::FollowNearsEdge(follow, view, leaderHolds, docks);
}

// The follow action's walk to the current boarding row's dock point ended short of it or was refused for lack of a
// path: true, walk again (TravelLegs::CrossWalkEnded); false, the row is spent (cross_failed) and the next is taken
bool FollowWalkEnded(Player* bot, TravelLegs::FollowCrossing& follow, float yards, bool refused)
{
    TravelCrossing::Stop const* const stop = TravelGraph::Instance().Crossings().At(follow.crossing.stop);
    if (!stop)
        return false;
    std::vector<TravelLegs::TransportNote> notes;
    bool const again = !refused && TravelLegs::CrossWalkEnded(follow.crossing, *stop, yards, notes);
    if (refused)
        TravelLegs::CrossRowRefused(follow.crossing, *stop, notes);
    for (TravelLegs::TransportNote const& note : notes)
        EventLog::Emit(bot, EventLog::EventType::Transport, TravelLegs::TransportSource(note.event), note.entry,
                       note.amount);
    return again;
}

namespace
{
// One near search as the follow generator makes it (its caller and bound): a way from the bot to the goal
bool FollowNearWay(Player* bot, WorldPosition const& goal)
{
    PathGenerator path(bot);
    path.SetCaller(Acore::CornerPath::Caller::Follow);
    bool const found = path.CalculatePath(goal.GetPositionX(), goal.GetPositionY(), goal.GetPositionZ());
    return found && !(path.GetPathType() & PATHFIND_NOPATH);
}

FollowFar::Spot SpotOf(WorldObject const* unit)
{
    return {unit->GetMapId(), unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ(), true};
}

// A unit's yards to a spot on the map; another map's spot lies beyond every bound
float SpotYards(FollowFar::Spot const& spot, WorldObject const* unit)
{
    return spot.map == unit->GetMapId() ? unit->GetExactDist2d(spot.x, spot.y) : FollowFar::ELSEWHERE_YARDS;
}

G3D::Vector3 VectorOf(WorldObject const* unit)
{
    return G3D::Vector3(unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ());
}

G3D::Vector3 VectorOf(FollowFar::Spot const& spot) { return G3D::Vector3(spot.x, spot.y, spot.z); }

// Rule (a) step 1 (PA169 design §4): the floor round a master off the floor, by one region search from the bot: the
// annulus from the formation's distance to REGION_YARDS on the map, an open height band and the height price, so the
// floor nearest the master's height wins (under a diving master, the water's surface; beside one in the air over a
// gorge, the edge). That floor's point over or under the master is taken when a way reaches it (PA170b sea-ratchet:
// the region's point is the annulus's nearest, 30 yd off a diver; over a gorge no way reaches the air). None when no
// point of it is reached
std::optional<FollowFar::Spot> FloorNear(Player* bot, FollowFar::Spot const& master, float formationYards)
{
    PathRegion region;
    region.centre = VectorOf(master);
    region.least = std::min(formationYards, FollowFar::REGION_YARDS);
    region.greatest = FollowFar::REGION_YARDS;
    region.below = FollowFar::REGION_BAND_YARDS;
    region.above = FollowFar::REGION_BAND_YARDS;
    region.heightPrice = StandRules::HEIGHT_PRICE;
    PathGenerator path(bot);
    path.SetCaller(Acore::CornerPath::Caller::Follow);
    bool const found = path.CalculateRegionPath(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), region);
    if (!found || (path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_SHORT_OF_REGION)))
        return std::nullopt;
    G3D::Vector3 const end = path.GetActualEndPosition();
    PathGenerator over(bot);
    over.SetCaller(Acore::CornerPath::Caller::Follow);
    if (over.CalculatePath(master.x, master.y, end.z) && (over.GetPathType() & PATHFIND_NORMAL))
    {
        G3D::Vector3 const& top = over.GetActualEndPosition();
        if (FollowFar::Apart(master, {master.map, top.x, top.y, top.z, true}) <= formationYards + 2.0f &&
            std::fabs(top.z - end.z) <= 5.0f)
            return FollowFar::Spot{bot->GetMapId(), top.x, top.y, top.z, true};
    }
    return FollowFar::Spot{bot->GetMapId(), end.x, end.y, end.z, true};
}

void HoldBegins(Player* bot, FollowFar::Spot const& master, FollowFar::Memo& memo, FollowFar::Spot const& at,
                FollowFar::WaitCause cause)
{
    memo.holdAt = at;
    memo.anchor = master;
    memo.holdFrom = SpotYards(at, bot);
    memo.cause = cause;
}

// Rule (a) step 4: the wait. The bot walks to the master's last floor point if a near way reaches it, else it stays;
// one decision row per episode (follow wait:<cause>, value the yards to the master).
// Lane J's hook (PA130l, PA130m): once its near move exists, it is asked here with the last floor point among its
// take-off candidates, so the follower drops or jumps after its master within lane J's limit per jump
void WaitBegins(Player* bot, FollowFar::Seen const& master, FollowFar::Memo& memo, FollowFar::WaitCause cause,
                float yards)
{
    FollowFar::Spot at = SpotOf(bot);
    if (cause != FollowFar::WaitCause::Instance && memo.lastFloor.set && memo.lastFloor.map == bot->GetMapId() &&
        FollowNearWay(bot, WorldPosition(memo.lastFloor.map, memo.lastFloor.x, memo.lastFloor.y, memo.lastFloor.z)))
        at = memo.lastFloor;
    HoldBegins(bot, master.at, memo, at, cause);
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Follow, "wait", FollowFar::CauseWord(cause), yards);
    LOG_DEBUG("playerbots", "[Route] follow_wait bot={} master={} cause={} yards={:.1f} at={:.1f},{:.1f},{:.1f}",
              bot->GetGUID().GetCounter(), master.counter, FollowFar::CauseWord(cause), yards, at.x, at.y, at.z);
}

// Whether the jump of that order is still under way: the walk to its take-off or the arc
bool Jumps(Player* bot, uint32 order)
{
    MotionMaster const* const motion = bot->GetMotionMaster();
    return motion->IsArcInFlight() || (motion->GetOrderNumber(MOTION_SLOT_ACTIVE) == order &&
                                       motion->GetMotionSlotType(MOTION_SLOT_ACTIVE) == POINT_MOTION_TYPE);
}

// Rule (a), before a wait or a trip: the near move toward the master's place, within its damage limit of the current
// health. A jump or run-off that reaches the master is ordered; true then
bool JumpsAfter(PlayerbotAI* botAI, Player* bot, FollowFar::Seen const& master, FollowFar::Memo& memo, bool elsewhere,
                bool flight, float straight)
{
    FollowFar::JumpView view;
    view.elsewhere = elsewhere;
    view.flight = flight;
    view.riding = master.vessel != 0;
    view.aboard = bot->GetTransport() != nullptr;
    view.airborne = master.airborne;
    view.masterOff = memo.masterOff;
    view.straight = straight;
    // A master in the air is neither followed nor waited for yet: the jump is judged once it stands
    if (master.airborne && !elsewhere && !flight && straight <= FollowFar::JUMP_YARDS)
        return true;

    FollowFar::Spot const here = SpotOf(bot);
    // While the steering layer walks the bot, it is its only mover
    if (!FollowFar::AsksJump(view) || FollowFar::JumpTried(memo, here, master.at) || Steering::Walks(botAI))
        return false;

    memo.jumpFrom = here;
    memo.jumpTo = master.at;
    float const price = bot->IsInCombat() ? Acore::NearMove::PRICE_FIGHT : Acore::NearMove::PRICE_CALM;
    Acore::NearMove::Answer const answer =
        Acore::NearMove::Ask(*bot, {master.at.x, master.at.y, master.at.z}, 0.0f, price);
    if (answer.kind != Acore::NearMove::Kind::Jump || !answer.reachesGoal)
        return false;

    if (!bot->IsStandState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    if (!bot->GetMotionMaster()->MoveNear(0, answer))
        return false;

    Acore::JumpArc::Point const& landing = answer.arc.arc.landing;
    BotMotionRules::Order const order =
        BotMotionRules::NearMoveOrder(BotMotionRules::Owner::Action, {landing.x, landing.y, landing.z});
    BotMotion::NoteLaunch(botAI, *bot, order, "follow jump");
    memo.jumpOrder = bot->GetMotionMaster()->GetOrderNumber(MOTION_SLOT_ACTIVE);
    memo.holdAt = FollowFar::Spot{};
    memo.cause = FollowFar::WaitCause::None;
    LOG_DEBUG("playerbots", "[Route] follow_jump bot={} master={} yards={:.1f} to={:.1f},{:.1f},{:.1f}",
              bot->GetGUID().GetCounter(), master.counter, straight, master.at.x, master.at.y, master.at.z);
    return true;
}

}  // namespace

bool FollowFarStep(PlayerbotAI* botAI, Player* bot, FollowFar::Seen const& master, float formationYards,
                   std::optional<Position>& walkTo)
{
    BotTravel& travel = botAI->GetTravel();
    HeldTrip* const trip = travel.Trip();
    bool const held = trip && travel.TripHolder() == RpgStatus::FOLLOW_HOLDER;
    // Everything below reads the master as seen (map chunks MC35): beyond the reach or on another map the list of
    // whereabouts' entry, at most a world tick old, never the live master another thread updates
    FollowFar::Framed const frame =
        FollowFar::FrameOf(master, bot->GetMapId(), bot->GetInstanceId(), bot->GetMap()->Instanceable());
    if (frame.frame == FollowFar::Frame::End)
    {
        if (held)
            RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Interrupted,
                                 {.word = "abort", .source = "abort:gone", .text = "the master is gone"});
        return false;
    }
    if (trip && !held)
        return false;  // a status's trip: its own follower steps it
    FollowFar::Memo& memo = travel.FollowMemo();
    uint32 const now = getMSTime();
    // A master on another map (PA170, the coordinator's rule): a continent's is reached by an ordinary trip; inside an
    // instance, a battleground or an arena it gets none, and the bot stands with one wait row
    bool const elsewhere = frame.elsewhere;
    if (frame.frame == FollowFar::Frame::Hold)
        return held;
    if (frame.frame == FollowFar::Frame::Instance)
    {
        if (held)
            RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Interrupted,
                                 {.word = "abort", .source = "abort:instance", .text = "the master is in an instance"});
        if (memo.cause != FollowFar::WaitCause::Instance)
            WaitBegins(bot, master, memo, FollowFar::WaitCause::Instance, 0.0f);
        return true;
    }
    if (memo.cause == FollowFar::WaitCause::Instance)
        memo = FollowFar::Memo{};
    bool const flight = frame.flight;
    if (frame.frame == FollowFar::Frame::Stand)
        return true;  // a flight whose end is not read: the bot stands
    WorldPosition const goal(frame.goal.map, frame.goal.x, frame.goal.y, frame.goal.z);
    // A jump after the master is under way: nothing else orders the bot until it has landed
    if (memo.jumpOrder)
    {
        if (Jumps(bot, memo.jumpOrder))
            return true;
        memo.jumpOrder = 0;
    }
    // A bot that cannot move (a root, a stun) asks nothing: a held trip waits for it (lifts-follow's rooted late twins
    // asked trip after trip, PA170 run 6). A vessel within the bound is the aboard rules' (the dock walk, the owed
    // ride)
    if (!botAI->CanMove())
        return held;
    float const straight =
        elsewhere ? FollowFar::ELSEWHERE_YARDS : bot->GetExactDist2d(goal.GetPositionX(), goal.GetPositionY());
    if (!held && straight < FollowFar::BOUND_YARDS &&
        (master.vessel || bot->GetTransport() || FollowAboardDue(botAI, bot, travel.FollowState())))
        return false;
    // Rule (a): the master's floor test at FLOOR_MS (a master aboard or flying is not off the floor); its last floor
    // point is where a wait walks to
    if (!elsewhere && !flight && getMSTimeDiff(memo.floorMs, now) >= FollowFar::FLOOR_MS)
    {
        memo.floorMs = now;
        G3D::Vector3 const at = VectorOf(master.at);
        memo.masterOff = !master.vessel && PathGenerator::SamePiece(bot, at, at) == PathGenerator::Piece::UNKNOWN;
        if (!memo.masterOff && !master.vessel)
            memo.lastFloor = master.at;
    }
    // Rule (a) step 4 (PA170b only-drop): a follow trip is asked at once and its route searched later, so a trip
    // that found none comes back as its end; the bot then waits where it lost its master instead of asking again
    if (!held && !memo.holdAt.set)
        if (std::optional<StatusEnd::TripEnd> const end = RpgStatus::TakeFollowTripEnd(botAI);
            end && end->word && FollowFar::NoTripReaches(end->word))
        {
            bool const apart =
                !elsewhere && !memo.masterOff &&
                PathGenerator::SamePiece(bot, VectorOf(bot), VectorOf(master.at)) == PathGenerator::Piece::APART;
            if (!JumpsAfter(botAI, bot, master, memo, elsewhere, flight, straight))
                WaitBegins(bot, master, memo, FollowFar::CauseOf(memo.masterOff, apart), straight);
            return true;
        }
    // A hold (a floor round a master off the floor, or a wait) lasts until HoldEnds; the bot walks to its point
    if (memo.holdAt.set && !held)
    {
        bool joined = false;
        if (!elsewhere && memo.cause != FollowFar::WaitCause::None &&
            getMSTimeDiff(memo.searchMs, now) >= FollowFar::SEARCH_MS)
        {
            memo.searchMs = now;
            joined = !memo.masterOff &&
                     PathGenerator::SamePiece(bot, VectorOf(bot), VectorOf(master.at)) == PathGenerator::Piece::SAME;
        }
        if (!FollowFar::HoldEnds(memo.cause, memo.masterOff, FollowFar::Apart(memo.anchor, master.at),
                                 SpotYards(memo.holdAt, bot) - memo.holdFrom, joined))
        {
            if (SpotYards(memo.holdAt, bot) > 2.0f && bot->movespline->Finalized())
                walkTo = Position(memo.holdAt.x, memo.holdAt.y, memo.holdAt.z);
            return true;
        }
        memo.holdAt = FollowFar::Spot{};
        memo.cause = FollowFar::WaitCause::None;
    }
    FollowFar::View view;
    view.held = held;
    view.onFoot = held && !bot->IsInFlight() && !bot->GetTransport() && !PassengerOwnsTravel(travel, *bot, *trip) &&
                  !trip->route.waiting && !trip->trip.descending && !trip->trip.offFirst.sinceMs;
    view.flight = flight;
    view.riding = master.vessel != 0;
    view.refused =
        !FailedAttempts::IsPlaceRefused(
             travel.Failures(), {goal.GetMapId(), goal.GetPositionX(), goal.GetPositionY(), goal.GetPositionZ()}, now)
             .empty();
    // Height counts (PA170b way-round): a master below a ledge stands a few yards off on the map
    view.standing = !held && !elsewhere &&
                    bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE &&
                    bot->movespline->Finalized() &&
                    bot->GetExactDist(master.at.x, master.at.y, master.at.z) > formationYards + FollowFar::APART_YARDS;
    view.searchDue = getMSTimeDiff(memo.searchMs, now) >= FollowFar::SEARCH_MS;
    view.straight = straight;
    TravelGraph const& graph = TravelGraph::Instance();
    view.nodes = !graph.IsReady() || graph.HasNodes(bot->GetMapId());
    view.moved = !held ? 0.0f
                 : trip->dest.GetMapId() != goal.GetMapId()
                     ? FollowFar::ELSEWHERE_YARDS
                     : trip->dest.GetExactDist2d(goal.GetPositionX(), goal.GetPositionY());
    // Rule (a) step 1: a master off the floor within the bound is followed to the floor round it (a hold), searched
    // at the near search's cadence; with no such floor reached the trip to its spot is asked (step 3)
    if (memo.masterOff && !held && !flight && !elsewhere && straight < FollowFar::BOUND_YARDS && view.searchDue)
    {
        memo.searchMs = now;
        if (std::optional<FollowFar::Spot> const floor = FloorNear(bot, master.at, formationYards))
        {
            HoldBegins(bot, master.at, memo, *floor, FollowFar::WaitCause::None);
            walkTo = Position(floor->x, floor->y, floor->z);
            return true;
        }
        view.straight = FollowFar::BOUND_YARDS;  // no floor reached round it: Decide asks the trip
    }
    FollowFar::Act act = FollowFar::Decide(view);
    bool apart = false;
    if (act == FollowFar::Act::Search)
    {
        memo.searchMs = now;
        // A master on a floor no way joins (the pieces table, no search): the trip at once (rule (a), case 2)
        apart = !memo.masterOff &&
                PathGenerator::SamePiece(bot, VectorOf(bot), VectorOf(master.at)) == PathGenerator::Piece::APART;
        act = FollowFar::AfterSearch(held, !apart && FollowNearWay(bot, goal), view.nodes);
    }
    switch (act)
    {
        case FollowFar::Act::Near:
            if (held)
                RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Finished,
                                     {.word = "abort", .source = "abort:near", .text = "a near way to the master"});
            return false;
        case FollowFar::Act::Stand:
            return true;
        case FollowFar::Act::Wait:
            if (JumpsAfter(botAI, bot, master, memo, elsewhere, flight, straight))
                return true;
            WaitBegins(bot, master, memo, FollowFar::CauseOf(memo.masterOff, apart), straight);
            return true;
        case FollowFar::Act::Reask:
            RpgStatus::TripEnded(botAI, StatusEnd::Outcome::Interrupted,
                                 {.word = "abort", .source = "abort:moved", .text = "the master moved away"});
            [[fallthrough]];
        case FollowFar::Act::Begin:
            if (JumpsAfter(botAI, bot, master, memo, elsewhere, flight, straight))
                return true;
            if (!RpgStatus::BeginFollowTrip(botAI, goal))
            {
                // Rule (a) step 4: no trip reaches the master (a mesh island, a floor reached only by a drop)
                WaitBegins(bot, master, memo, FollowFar::CauseOf(memo.masterOff, apart), straight);
                return true;
            }
            TravelLegs::FollowOwnWay(travel.FollowState());
            LOG_DEBUG("playerbots", "[Route] follow_trip bot={} master={} yards={:.1f} flight={} map={}",
                      bot->GetGUID().GetCounter(), master.counter, straight, flight ? 1 : 0, goal.GetMapId());
            [[fallthrough]];
        case FollowFar::Act::Step:
        case FollowFar::Act::Search:
            NewRpgTravelAction(botAI).Execute(Event());
            return true;
    }
    return false;
}
}  // namespace NewRpgInternal
