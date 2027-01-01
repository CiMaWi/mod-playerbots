/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGINTERNAL_H
#define PLAYERBOTS_NEWRPGINTERNAL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "Define.h"
#include "FollowRules.h"
#include "HeldTrip.h"
#include "NewRpgInfo.h"
#include "ObjectGuid.h"
#include "PathGenerator.h"
#include "StandRules.h"
#include "TravelCrossingTypes.h"
#include "TravelLegRules.h"
#include "TravelLifecycle.h"
#include "TravelTransportGeometry.h"
#include "TravelWalkRules.h"

class BotTravel;
class Creature;
class Item;
class Map;
class Player;
class PlayerbotAI;
class Transport;
struct Position;
struct TravelGraphPoint;

namespace ItemUse
{
struct Request;  // ItemUseTypes.h
}

namespace Planner::QuestFields
{
struct Need;  // QuestFields.h
}

class PathGenerator;

// The RPG action layer's shared helpers: each is defined in one file of the layer and called from another (design
// rpg-action-layer §5.2). Private to src/Ai/World/Rpg/: a file that calls one has `using namespace NewRpgInternal;`
namespace NewRpgInternal
{
// Transport legs: the passenger names the transport legs and the route follower share
using TravelLifecycle::MotionKind;
using TravelLifecycle::Outcome;
using TravelLifecycle::PassengerMotion;
using TravelLifecycle::Point;
namespace TransportGeometry = TravelTransportGeometry;

// The client's select of a gossip option (NewRpgQuestTalk.cpp): the talker (a creature or an object), the open menu and
// the option's list id; no code (a coded option leads nowhere)
void SelectOption(Player* bot, ObjectGuid const& talker, uint32 menu, uint32 option);
// The first option of the talker's own talk, once the click has opened one; the click may be a cast that takes a while
// (NewRpgQuestCall.cpp)
bool PickOption(Player* bot, ObjectGuid const& talker);

// A flight that a creature offers by the first option of its talk (pathing-4 PF9: Moonglade's two, druids only;
// NewRpgTaxi.cpp). The talker's script starts the taxi; the bot stands in its reach
enum class TalkFlight : std::uint8_t
{
    Started,   // the bot is in the air
    Held,      // the steering layer holds the bot: ask again
    NoOption,  // the talk offers this bot nothing
    Refused    // picked, and the bot is still on the ground (Player::ActivateTaxiPathTo: a fight, a root, a stun)
};
TalkFlight TakeTalkFlight(PlayerbotAI* botAI, Creature* talker);
// `route talkflight` (tests): TakeTalkFlight at the nearest creature of that entry. The Flight start row is the
// take-off; a failure has the Mark row talkflight_absent|held|no_option|refused (id: the entry)
void TalkFlightHere(PlayerbotAI* botAI, Player* bot, uint32 entry);

// Transport legs, called by the test orders (`route aboard`; at: the named offset on the deck, null: by the first row)
void PlaceAboard(PlayerbotAI* botAI, Player* bot, uint32 entry, TravelCrossing::Spot const* at = nullptr);

// Transport legs, called by the route follower (NewRpgTransport.cpp defines them)
bool AtTransportLeg(TravelLegs::Trip const& trip);
Transport* FindLegTransport(Player* bot, TravelRoute::Leg const& leg, uint64 expected);
bool ReadyForTransportMove(Player const& bot);
bool PrepareTransportMove(Player& bot);
PassengerMotion Intent(Player const& bot, Transport const& transport, MotionKind kind, Point const& endpoint);
void IssueTransportMove(Player& bot, TravelLegs::CrossFor owner, PassengerMotion motion, Point const& first,
                        TravelCrossing::Move const& move);
// A crossing as issued: the bot's start, the row's two points in the order crossed, the start's yards and the move
struct CrossingPlan
{
    Point from;
    Point first;
    Point end;
    float startYards{0.0f};
    TravelCrossing::Move move;
};
CrossingPlan IssueCrossing(Player& bot, TravelLegs::CrossFor owner, Transport const& transport,
                           TravelCrossing::Row const& row, TravelCrossing::Direction direction);
std::optional<Outcome> TakePassengerOutcome(Player& bot, TravelLegs::CrossFor owner);
void FillCrossings(Player const& bot, TravelLegs::Trip const& trip, TravelLegs::Observation& seen);
void FillFollowers(Player* bot, TravelLegs::Trip const& trip, TravelLegs::Observation& seen);
void KeepOnFootAtTransport(Player* bot, TravelLegs::Trip const& trip);
bool DockPointGivenUp(Player* bot, HeldTrip& data);
void CrossByRow(Player* bot, HeldTrip& data, Transport& transport, TravelLegs::Observation const& seen);
void WalkDeckToRow(PlayerbotAI* botAI, Player* bot, HeldTrip& data, TravelLegs::Observation const& seen);
void TakePlace(PlayerbotAI* botAI, Player* bot, HeldTrip& data, TravelLegs::Observation const& seen);
void WatchDeckMove(Player* bot, HeldTrip& data);
// The vessel readings and the deck walk the route follower and the follower's step share (NewRpgTransport.cpp)
Point OffsetOf(Player const& bot);
TravelCrossing::Stop const* StopStoodAt(Transport const& transport);
Transport* CarBySpawn(Map& map, uint32 spawnId, uint32 entry);
void ReadProgress(Transport* transport, uint32& periodMs, uint32& progressMs);
bool DeckMove(PlayerbotAI* botAI, Player& bot, HeldTrip* data, Transport const& ridden, TravelCrossing::Spot const& to,
              char const* what);
void LogAboardScan(Player* bot, TravelLegs::Trip const& trip, TravelLegs::Observation const& seen, TravelLegs::Act act);
// PA36 trace (debug log only): a transport leg's leave start and ride on past its stop, and an approach that has not
// reached its dock after 30 s. sightBefore: the trip's last scan before this tick's step
void TraceTransportStep(Player* bot, TravelLegs::Trip const& trip, TravelLegs::Observation const& seen,
                        TravelLegs::Act act, uint32 sightBefore);
void LogMisses(Player* bot, TravelLegs::Trip const& trip);
void SeeTransport(Player* bot, Transport* transport, TravelLegs::TransportSight& sight);
void SendTransportNotes(Player* bot, TravelLegs::Trip& trip);
bool OffFirstBegins(Player* bot, HeldTrip& data, TravelLegs::OffFirstEnd end = TravelLegs::OffFirstEnd::None,
                    char const* why = nullptr, char const* source = nullptr,
                    StatusEnd::Outcome outcome = StatusEnd::Outcome::Abandoned);
TravelLegs::OffStep GetOffFirst(PlayerbotAI* botAI, Player* bot, HeldTrip& data);
// The get-off of a bot aboard a vessel with no trip (PA39b, TravelLegs::DecideVesselLeave): true while it waits or
// moves, the status waits
bool VesselLeaveStep(PlayerbotAI* botAI, Player* bot);
bool PassengerOwnsTravel(BotTravel const& travel, Player const& bot, HeldTrip const& data);

// A follower at its master's vessel (BotTravel::FollowAboard, WT70d) and the far rule: NewRpgFollow.cpp defines
// these but TransportLegPaceMs, TravelScanPaceMs, TracePassengerEnd and WakeFollowers (NewRpgTransport.cpp)
TravelLegs::FollowAct FollowAboardStep(PlayerbotAI* botAI, Player* bot, Position& walkTo);
bool FollowAboardDue(PlayerbotAI* botAI, Player* bot, TravelLegs::FollowCrossing const& follow);
// A follower near a vessel's edge puts off meals and stays on foot (TravelLegs::FollowNearsEdge)
bool FollowNearsEdge(PlayerbotAI* botAI, Player* bot);
// The trip's transport leg or get-off holds its bot's upkeep now (TravelLegs::HoldsUpkeep). O(1)
bool LegHoldsUpkeep(TravelLegs::Trip const& trip);
std::optional<uint32> FollowAboardPaceMs(PlayerbotAI* botAI, Player* bot, TravelLegs::FollowCrossing const& follow);
uint32 TransportLegPaceMs(Player const& bot, TravelLegs::Trip const& trip, uint32 staggerMs);
std::optional<uint32> TravelScanPaceMs(PlayerbotAI* botAI, Player* bot);
void TracePassengerEnd(PlayerbotAI* botAI, Player* bot, TravelLifecycle::PassengerMotion const& motion,
                       TravelLifecycle::Outcome before);
bool FollowWalkEnded(Player* bot, TravelLegs::FollowCrossing& follow, float yards, bool refused);
// A bot whose transport leg starts wakes its followers once (TravelLegs::WakeFollowers, WT70d-b)
void WakeFollowers(Player* bot, TravelLegs::Trip& trip);
// The far rule of a follower (pathing PA170, FollowRules.h): true while the follow code's trip to its master's spot
// moves the bot or it stands, false: the follow generator moves it (any trip of the follow code has ended).
// formationYards: the formation's distance to the master. walkTo: set when the bot walks to a hold's point (rule (a):
// the floor round a master off the floor, or a wait's point), which the caller's MoveTo issues
// master: what is known of it (GroupPlaces::PlaceOf, map chunks MC35); unknown ends a follow trip held
bool FollowFarStep(PlayerbotAI* botAI, Player* bot, FollowFar::Seen const& master, float formationYards,
                   std::optional<Position>& walkTo);

// A quest item used at the bot, or on the ground before it where the item's spell wants a spot (NewRpgQuestBring.cpp)
ItemUse::Request RequestAtSelf(Player* bot, Item* item);

// The executor on a field order (questing WQ19a, `route field`): DoQuest in order mode at the node nearest x, y of the
// bot's map that holds an open need (none: at x, y, z) for `minutes`, expecting the needs worked there, taking on the
// walk what the log needs within `allowance` yards of the way (planner PN48; 0: the place only); false while the
// indexes build
bool StartFieldOrder(PlayerbotAI* botAI, Player* bot, float x, float y, float z, float minutes, float allowance);
// The executor on a held class quest's step that no node holds (planner-7 PX8c, GoalApply::Executor::Step): DoQuest in
// order mode at the step's place, a field order at node 0 expecting the needs still open; false when none is, or while
// the indexes build. `word`: the Status row's
bool StartStepOrder(PlayerbotAI* botAI, Player* bot, WorldPosition const& place,
                    std::vector<Planner::QuestOrderNeed> expected, char const* word);
// The quest's progress in the bot's log, its objectives' counts summed (questing WQ38: the stall sum restarts when it
// rises; questing-4 QU36: a credit starts a set-aside round anew)
uint32 QuestProgress(Player* bot, uint32 questId);
// The executor on a way (questing WQ20, `route way`): DoQuest in order mode to x, y, z of the bot's map, ended by the
// arrival, taking what the log needs within `allowance` yards of the way (QuestFieldExec::OnOrder)
bool StartWayOrder(PlayerbotAI* botAI, Player* bot, float x, float y, float z, float allowance);
// The quest route's orders (questing WQ18b, PlannerService's StartRoute). OrderNeedOpen: the test of whether a need
// an order expects is open for the bot now (GoalApply::AdvanceRoute's `open`), over one count of the bot's log.
// StartRouteOrder: DoQuest in order mode on the route's order, its Status row's word `word`; false while the quest
// index builds (one of another map starts too, its walk a trip: PB16a). MarkOrderReplaced: the executor's running
// order, when it is this one, ends as replaced at its next tick (true) or goes on (false). OrderWorking (questing-3
// QT29): whether the executor runs this order as a working field order. OrderArrived (QT37): none when the executor
// does not run it, else whether it has arrived at its present aim. MarkOrderWaits (QT30): the newest route begins
// with this order and prices its stay at `pricedMinutes`; when the executor runs it and had reported its node as seen
// empty, the order waits there for that time (QuestFieldExec::BeginPaidWait), with one `paid_wait` decision row.
// MarkOrderKept (questing-3 QT13): the newest plan keeps this order, as its route's first stop or (`working`) as an
// order its first stop waits behind (questing-4 QU34); when the executor runs it, one `kept_first` or `kept_working`
// decision row per order and way, and the way goes into the order's QuestOrder row (ORDER_KEPT_*). MarkOrderNeeds
// (questing-3 QT46): the executor's running order, when it is this one, takes this one's needs, with their takes
// open; its start and progress stay. A new take aims the order again at once (the arrival is taken anew only where
// the aim moves); any other new need is aimed at by the next count of the log
std::function<bool(Planner::QuestOrderNeed const&)> OrderNeedOpen(PlayerbotAI* botAI, Player* bot);
bool StartRouteOrder(PlayerbotAI* botAI, Player* bot, Planner::QuestOrder const& order, char const* word);
void MarkOrderReplaced(PlayerbotAI* botAI, Planner::QuestOrder const& order, bool replaced, Planner::QuestOrderWhy why);
bool OrderWorking(PlayerbotAI* botAI, Planner::QuestOrder const& order);
std::optional<bool> OrderArrived(PlayerbotAI* botAI, Planner::QuestOrder const& order);
void MarkOrderWaits(PlayerbotAI* botAI, Planner::QuestOrder const& order, float pricedMinutes);
void MarkOrderKept(PlayerbotAI* botAI, Planner::QuestOrder const& order, bool working);
void MarkOrderNeeds(PlayerbotAI* botAI, Planner::QuestOrder const& order);
// QT32: an arrived field order names each open explore need it works (WorksTrigger), so a night counts those that end
// without entering the trigger (config/wlog-checks/questing.sql)
void NoteExploreNeeds(Player* bot, Planner::QuestOrderRun const& run, float yards);
// The order's open need the executor works (PickNeed's quest and objective); open.size() when none is
std::size_t WorkedNeed(NewRpgInfo::DoQuest const& data);
// questing WQ18b part 4: whether a ready quest's ender stands elsewhere in the order's field than where the bot stands
// (QuestFieldExec::EnderElsewhere over the quest index's enders): the test a no_ender end is named by
std::function<bool(uint32)> OrderEnderElsewhere(Player* bot, Planner::QuestOrder const& order);
// Planner PT5: the bot's look at `questId`'s ender ended without a hand-in. True when no living ender of the quest
// stands at its spawn near the bot (dead or despawned, a respawn pending) and this is not the third away in a row
// (QuestAway::Judge): the quest is then held out of the route and the picks until the respawn time (GivenUpQuests),
// and the end is `ender_away`, no failure row. False: no_ender, written as one `quest_exec no_ender` decision row whose
// reason is the cause (QuestAway::NoEnderCause: refused, third_away, not_near, out_of_reach)
bool NoteEnderAway(PlayerbotAI* botAI, uint32 questId);
// Consolidation-4 CN24e2: of the planned takes `quests` an order's end leaves open at their givers, those that count
// as given up (cannot_take): the giver stands there and did not offer the quest, or it is away for the third time in a
// row (QuestAway::JudgeGiver). The others are held out of the route until the respawn time, as for an ender. One
// `quest_exec giver_away` decision row per quest of a giver that is away, reason held or third_away
std::vector<uint32> RefusedByGiver(PlayerbotAI* botAI, std::vector<uint32> const& quests);
// The quiet wait at an arrived order's place (NewRpgQuestSit.cpp): sit it out, once per quiet (questing-2 QS7a), and
// draw the next place to wait at (planner PN44), at the arrival and after each sit
void SitOut(Player* bot, Planner::QuestOrderRun& run, uint32 questId, float yards);
void DrawWaitPlace(Player* bot, NewRpgInfo::DoQuest& data, bool move);
// Awareness AV5b: the walk to the order's field spot found no way round: passed over, another drawn; false: none left
bool PassWaitPlace(Player* bot, NewRpgInfo::DoQuest& data);
// Planner PN48 (PN.56): whether the follower of a held trip yields its tick to the quest order's executor
// (QuestFieldExec::YieldOf, NewRpgTravelAction::Execute); aside: the executor holds a target its engage reaches
// without the trip (DoQuest::tripCarried), the trip's clocks pause
bool YieldToOrder(PlayerbotAI* botAI, bool onFoot, bool walking, bool& aside);
// Questing-2 QS25b (QS.25): the bot's kill values (PlayerbotAI::planner.killValues) built anew from its open needs
// (LogNeeds' needs, the wide ones included); the order's count calls it at the start and at every recount; bot's thread
void KeepKillValues(PlayerbotAI* botAI, std::vector<Planner::QuestFields::Need> const& needs);

// The route follower, called by the transport legs (a trip's onward waypoints)
TravelRoute::Point GraphNodeAt(std::uint32_t index);
// A fly leg's landing check near its end (NewRpgFlyLanding.cpp; pathing PA56, PA73): TravelLegs::ChooseLanding on the
// engine's ground, open sky and navmesh walk, before the descent; one fly_landing trip row; bot's map thread
// `creatures`: the second look (awareness-supervised AV5c), the circles of those there the bot does not take
TravelLegs::LandingCheck CheckLanding(Player* bot, TravelLegs::Trip& trip, uint32 tripId,
                                      std::vector<TravelLegs::LandingCircle> const* creatures = nullptr);
// A walk off the graph as the bot starts it (NewRpgTravelWalk.cpp; WT56, WT64i, pathing PA115b): TravelWalk::StartPiece
// on the judge's reader, GoTo::ProbeCarried; one search (AskTravelPath), done within arriveYards (the waypoint's
// reach), on the bot's map thread
TravelWalk::PieceWalk ProbeWalkPiece(Player* bot, TravelRoute::Point const& from, TravelRoute::Point const& to,
                                     float arriveYards, bool fragment, bool tilesLoaded);
// The navmesh tile under a point is loaded (NewRpgRoute.cpp): a region search asks only loaded tiles (the trip's goal
// walk, the visit's walk to its spawn)
bool NavTileLoaded(Player* bot, TravelRoute::Point const& at);
// The occupants a target's region must leave free (NewRpgGoTo.cpp; pathing PA47, PA.40): the other players and the
// ends claimed in the last minute within StandRules::OccupantYards of its place, whatever they were asked for. Every
// region search for a bot (AskRegion) asks these and claims the end it walks to (ClaimStand); bot's map thread
std::vector<std::array<float, 3>> StandOccupants(Player* bot, StandRules::Target const& target, uint32 now);
void ClaimStand(Player* bot, float x, float y, float z, uint32 now);
// A walk's region search (NewRpgGoTo.cpp; pathing PA.40): PathGenerator::CalculateRegionPath from `from` to the
// region round the target (NavMeshSnap::RegionOf, the ring by `draw`), read by StandRules::AfterRegion's ladder: the
// whole region with the occupants (wide; also for a ring's end off the target's floor, the cheaper end kept), then
// without them (alone): StandRules::AskLadder. `points`: the region's only ends (an approach's sighted floor, pathing
// PA207; StandRules::AfterRegion's listed ends: the region's nearest point is never taken); empty, every floor point.
// From under water (WM8b), which the region's search does not know, the ordinary search asks one end: the nearest
// listed point, or the target's own place.
// `bound`: the search's cost bound, 0 GoTo::ApproachBound of the straight distance. way: the search's answer as the
// walk's judge reads it (its end the last point); end: the way's end on Take; bot's map thread
struct RegionEnd
{
    StandRules::RegionStep step{StandRules::RegionStep::Unreachable};
    bool shortOf{false};    // the end is the region's nearest reachable point, not one of it
    bool wide{false};       // asked the whole region
    bool alone{false};      // asked again without the occupants
    bool usable{false};     // the target can be used from the end (StandRules::Usable)
    bool tooLong{false};    // no way within the approach's bound (GoTo::ApproachBound)
    float bound{0.0f};      // the bound the search was given
    float cost{0.0f};       // the search's cost (the way and the end's prices; 0 without a corner search)
    StandRules::Ring ring;  // the last ring asked
    std::array<float, 3> end{};
    TravelWalk::StepAnswer way;
};
RegionEnd AskRegion(Player* bot, std::array<float, 3> const& from, StandRules::Target const& target,
                    std::vector<std::array<float, 3>> const& occupants, float draw,
                    std::vector<PathRegion::Point> const& points = {}, float bound = 0.0f);
// Which of a way's points as the walk reads them lie under water (TravelWalk::WayDives)
std::vector<uint8> WayDivesOf(PathGenerator const& path, uint32 lakeEnd);
// A walk order that moved nothing or was not carried, as a world-log row (NewRpgTravelWalk.cpp)
void StillOrderRow(Player& bot, HeldTrip const& travel, bool carried, float yards);
// One engine path call as the probe and an approach's judge read it (NewRpgTravelWalk.cpp; pathing PA4, PA5, PA115b):
// the result, the path's type, its points (forceDest off) and why it fell short; for a bot one corner search
// costLimit: the search's cost bound (PathGenerator::SetPathCostLimit), 0 none
TravelWalk::StepAnswer AskTravelPath(Player* bot, TravelWalk::ProbePoint const& start,
                                     TravelWalk::ProbePoint const& end, float costLimit = 0.0f);
// A walk the mesh measures within a bound (pathing PA.26 item 2: a route's direct walk, a trip's leave and join): one
// corner search bounded at boundYards (AskTravelPath's cost limit), its walked yards where it reaches `to`
// (GoTo::WalkWithin), none without such a way. Bot's map thread
std::optional<float> BoundedWalk(Player* bot, TravelWalk::ProbePoint const& from, TravelWalk::ProbePoint const& to,
                                 float boundYards);
// A walk link's stored points as the follower holds them (TravelWalk::PickRows), for the orders through a node
// (TravelLegs::OrderThrough, NotePassed; NewRpgRoute.cpp defines it). O(the node's links), no copy of the points
TravelLegs::LinkRowOf<std::span<TravelGraphPoint const>> WalkLinkRow(std::uint32_t from, std::uint32_t to);
// The trip's decision rows and debug traces (NewRpgTripLog.cpp), written by the route follower (NewRpgRoute.cpp): a
// walk leg's end (WT.23), a graph link's walk (WT58), a fly leg's end (WU10), a refused walk start at the bot's spot
// (PA17a) and a walk leg's piece trace (WT70g-c, debug log only; also at a new route's start, NewRpgRouteRequest.cpp)
void LogWalkLeg(Player* bot, HeldTrip const& data, uint32 index, TravelLegs::LegRecord const& record, uint32 nowMs,
                uint32 elapsedMs, char const* how, bool done);
// (its alternative `through`: 1 when an order ran through its far node onto the next link, pathing-2 PB11)
void LogWalkLink(Player* bot, HeldTrip const& data, TravelWalk::LinkWalk const& walk, bool done);
void LogFlyLeg(Player* bot, HeldTrip const& data, uint32 index, TravelLegs::LegRecord const& record, uint32 nowMs,
               uint32 elapsedMs, uint16 climbs, float peakZ, char const* how, bool done, char const* why = nullptr);
void LogWalkStart(Player* bot, uint32 tripId);
void LogWalkPiece(Player* bot, TravelLegs::Trip const& trip, char const* when);
// A walk leg's leave or join (NewRpgRoute.cpp; pathing PA117c): at each waypoint and at a new route's start
// (NewRpgRouteRequest.cpp); whether the leg in hand changed
bool TakeShortcut(PlayerbotAI* botAI, Player* bot, HeldTrip& data);
// The bot lets the beast go that a taming quest's rod gave it, as a player dismisses it (NewRpgQuestUse.cpp): the core
// refuses a tame while the bot holds one. No other charm ends; false when the bot holds none
bool LetQuestBeastGo(Player* bot);
}  // namespace NewRpgInternal

#endif
