/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#include "Awareness.h"
#include "BlockedWayTypes.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "CellImpl.h"
#include "ChunkPass.h"
#include "DBCStores.h"
#include "EventLog.h"
#include "GameObject.h"
#include "GoToRules.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "HeldTrip.h"
#include "Log.h"
#include "Map.h"
#include "MeshMoveRules.h"
#include "NaturalTurn.h"
#include "NewRpgAction.h"
#include "NewRpgBaseAction.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "Random.h"
#include "RpgMemos.h"
#include "RpgNavMeshSnap.h"
#include "RpgSightFloor.h"
#include "StandRules.h"
#include "Steering.h"
#include "TestConstraintStates.h"
#include "Timer.h"
#include "TravelLegRules.h"
#include "TravelMgr.h"
#include "TravelProgress.h"
#include "UnreachedSpawns.h"
#include "WaterStandRules.h"
#include "WaterWay.h"
#include "WorldLog.h"
#include "WorldTravelRules.h"

// A status's walk to its place (WT64b; PLAN 3.20 (1)-(5), the rules in GoToRules.h). Every status that walks far
// calls GoTo(place, reach) each tick its executor runs: a local piece is ordered when the mesh carries it and watched
// by the one progress observer's walk rule, anything else is a trip the route follower steps, and a failed end is a
// typed end: the Stuck row with the cause word, then the status's end with that word's outcome. No refusal is repaired
// by another move, and nothing here names a status kind or a place: the holder passes its place and its reach.
// An approach (WT64g) is the same walk at any distance, with no trip, to the end of a region search round the object
// (pathing PA.40, StandRules.h): a target not reachable from here, or an end the mesh does not carry, ends no_path

static_assert(::GoTo::ARRIVED_YARDS == TravelLegs::GOAL_YARDS, "an arrival holds within the follower's reach");

namespace
{
// The local piece not served for this long (a fight, another action's turn): its clock does not count the gap and its
// move is judged again
constexpr uint32 LOCAL_GAP_MS = 10 * IN_MILLISECONDS;

WorldTravel::SightPoint SightOf(WorldPosition const& pos)
{
    return {pos.GetMapId(), pos.GetPositionX(), pos.GetPositionY(), pos.GetPositionZ()};
}

// The stand rule's target from the live creature or object (pathing PA47; SightFloor::Of, which the sighted floor's
// probe shares), as the offline check builds it from the stores (RouteCheckTargets.cpp StandTarget); the caller's reach
// as its own check measures it
StandRules::Target StandTargetOf(Player* bot, WorldObject* object, float distance)
{
    return SightFloor::Of(object, bot->GetObjectSize(), distance).target;
}

// A sighted floor point's place (StandRules' rules on seen points)
std::array<float, 3> PlaceOf(PathRegion::Point const& point) { return {point.at.x, point.at.y, point.at.z}; }

// The stand points bots took in the last minute (tuning), by place (StandRules::CountsFor): an approach or a trip's end
// counts them taken beside the players standing there, so bots that set out together, or for neighbouring targets, do
// not pick one point. Approaches on several maps' threads share it
constexpr uint32 STAND_CLAIM_MS = 60 * IN_MILLISECONDS;

struct StandClaim
{
    ObjectGuid bot;
    uint32 mapId{0};
    uint32 instanceId{0};
    std::array<float, 3> at{};
    uint32 atMs{0};
};

std::mutex standClaimLock;
std::vector<StandClaim> standClaims;

// The players a target's occupants count: within StandRules::OccupantYards of its place
struct PlayerNearPlace
{
    StandRules::Target const& target;

    bool operator()(Player* player) const
    {
        return player->IsInWorld() &&
               StandRules::CountsFor(target, player->GetPositionX(), player->GetPositionY(), player->GetPositionZ());
    }
};

// A target the bot's task may not search around: inside a chunk task of the bot's map, its search cell more than the
// reach from the bot's (the chunk grid's rule on cells, as ReachCounter::Far)
bool TargetBeyondReach(Player const* bot, StandRules::Target const& target)
{
    if (!bot->GetMap() || !ChunkPass::TaskOn(*bot->GetMap()))
        return false;
    CellCoord const from = Acore::ComputeCellCoord(bot->GetPositionX(), bot->GetPositionY());
    CellCoord const to = Acore::ComputeCellCoord(target.x, target.y);
    return ChunkGrid::Default::Far(static_cast<int>(from.x_coord), static_cast<int>(from.y_coord),
                                   static_cast<int>(to.x_coord), static_cast<int>(to.y_coord));
}

// Logic cost LH11: standClaimLock, with the wait for it timed (not the section under it)
std::unique_lock<std::mutex> LockStandClaims()
{
    PerfMonitorScope const wait(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "stand claims wait")
                                                         : nullptr);
    return std::unique_lock<std::mutex>(standClaimLock);
}

// The stand for a target under water (water-movement WM8a) or for a bot under water: a region search knows no water
// boxes, so one of the places is judged by the ordinary path search, which answers through water. The end is the way's
// own, which may lie yards beside the place (WaterWay::BOX_REACH); it counts where the target is in reach of it
NewRpgInternal::RegionEnd AskWaterStand(Player* bot, std::array<float, 3> const& from, StandRules::Target const& target,
                                        std::vector<std::array<float, 3>> const& occupants,
                                        std::vector<PathRegion::Point> const& points, float bound)
{
    NewRpgInternal::RegionEnd answer;
    answer.bound =
        bound > 0.0f
            ? bound
            : ::GoTo::ApproachBound(TravelWalk::Distance(TravelWalk::ProbePoint{from[0], from[1], from[2]},
                                                         TravelWalk::ProbePoint{target.x, target.y, target.z}));
    std::size_t const pick = StandRules::NearestStand(points, from, occupants, PlaceOf);
    PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
    if (pick >= points.size() || !botAI)
        return answer;
    G3D::Vector3 const& at = points[pick].at;
    std::array<float, 3> const to{at.x, at.y, at.z};
    BotMotion::Store& store = BotMotion::StoreOf(*botAI);
    uint32 const now = getMSTime();
    if (char const* const held = store.refusedDives.Held(bot->GetMapId(), {from[0], from[1], from[2]},
                                                         {to[0], to[1], to[2]}, false, answer.bound, now))
    {
        answer.way.why = TravelWalk::WaterWhy(held, TravelWalk::ProbeWhy::None);
        return answer;
    }
    PathGenerator path(bot);
    path.SetCaller(Acore::CornerPath::Caller::TravelWalk);
    path.SetPathCostLimit(answer.bound);
    bool const result = path.CalculatePath(from[0], from[1], from[2], to[0], to[1], to[2], false);
    uint32 const type = path.GetPathType();
    Acore::WaterWay::Word const word = path.GetCornerSearch().water;
    bool const found =
        result && (type & PATHFIND_NORMAL) && !(type & PATHFIND_NOT_USING_PATH) && path.GetPath().size() >= 2;
    answer.tooLong = (path.GetSearchStatus() & TravelWalk::SEARCH_TOO_LONG) != 0;
    if (!found && word != Acore::WaterWay::Word::NoDive && word != Acore::WaterWay::Word::NoWater)
        store.refusedDives.Note(bot->GetMapId(), {from[0], from[1], from[2]}, {to[0], to[1], to[2]}, false,
                                word == Acore::WaterWay::Word::TooLong ? answer.bound : 0.0f, now,
                                Acore::WaterWay::RefusalOf(word));
    uint32 const lakeEnd = Acore::PathStretches::LakeEnd(path.GetStretches());
    answer.way.result = result;
    answer.way.type = type;
    answer.way.lake = lakeEnd != 0;
    answer.way.points = TravelWalk::WayPoints(path.GetPath(), lakeEnd);
    answer.way.dives = NewRpgInternal::WayDivesOf(path, lakeEnd);
    answer.way.why =
        TravelWalk::WaterWhy(Acore::WaterWay::RefusalOf(word), TravelWalk::SearchWhy(type, path.GetSearchStatus()));
    G3D::Vector3 const& end = path.GetActualEndPosition();
    answer.end = {end.x, end.y, end.z};
    answer.cost = path.GetCornerSearch().cost;
    answer.usable = found && StandRules::InReach(target, answer.end);
    answer.step = answer.usable ? StandRules::RegionStep::Take : StandRules::RegionStep::Unreachable;
    return answer;
}
}  // namespace

namespace NewRpgInternal
{
std::vector<std::array<float, 3>> StandOccupants(Player* bot, StandRules::Target const& target, uint32 now)
{
    std::vector<std::array<float, 3>> occupants;
    std::vector<Player*> players;
    // The search is centred on the target, not the bot: inside a chunk task a target beyond the reach (8 search cells
    // from the bot) is not searched (map chunks MC27: it would leave the task's area); the claims below still count
    if (!TargetBeyondReach(bot, target))
    {
        PlayerNearPlace check{target};
        Acore::PlayerListSearcher<PlayerNearPlace> searcher(bot, players, check);
        Cell::VisitObjects(target.x, target.y, bot->GetMap(), searcher, StandRules::OccupantYards(target));
    }
    for (Player const* const player : players)
        if (player != bot)
            occupants.push_back({player->GetPositionX(), player->GetPositionY(), player->GetPositionZ()});
    std::unique_lock<std::mutex> const lock = LockStandClaims();
    std::erase_if(standClaims, [&](StandClaim const& claim)
                  { return claim.bot == bot->GetGUID() || StandRules::ClaimExpired(claim.atMs, now, STAND_CLAIM_MS); });
    for (StandClaim const& claim : standClaims)
        if (claim.mapId == bot->GetMapId() && claim.instanceId == bot->GetInstanceId() &&
            StandRules::CountsFor(target, claim.at[0], claim.at[1], claim.at[2]))
            occupants.push_back(claim.at);
    return occupants;
}

void ClaimStand(Player* bot, float x, float y, float z, uint32 now)
{
    std::unique_lock<std::mutex> const lock = LockStandClaims();
    standClaims.push_back({bot->GetGUID(), bot->GetMapId(), bot->GetInstanceId(), {x, y, z}, now});
}

RegionEnd AskRegion(Player* bot, std::array<float, 3> const& from, StandRules::Target const& target,
                    std::vector<std::array<float, 3>> const& occupants, float draw,
                    std::vector<PathRegion::Point> const& points, float bound)
{
    // Logic cost LH11: all callers' region searches
    PerfMonitorScope const regionRow(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "travel region")
                                                              : nullptr);
    if (BotMotion::WaterHolds(*bot->GetMap(), bot->GetPhaseMask(), from[0], from[1], from[2]))
    {
        if (!points.empty())
            return AskWaterStand(bot, from, target, occupants, points, bound);

        PathRegion::Point centre;
        centre.at = G3D::Vector3(target.x, target.y, StandRules::FloorZ(target));
        return AskWaterStand(bot, from, target, occupants, {centre}, bound);
    }
    PathRegion region = NavMeshSnap::RegionOf(target, StandRules::DrawRing(target, draw), occupants);
    region.points = points;
    bool const listed = !points.empty();
    if (bound <= 0.0f)
        bound = ::GoTo::ApproachBound(TravelWalk::Distance(TravelWalk::ProbePoint{from[0], from[1], from[2]},
                                                           TravelWalk::ProbePoint{target.x, target.y, target.z}));
    std::vector<PathRegion::Occupant> const crowd = region.occupants;
    // One search of the ladder (StandRules::AskLadder): the drawn ring or the whole region, with the occupants or alone
    auto const search = [&](bool onRing, bool alone)
    {
        StandRules::Ring const ring = onRing ? StandRules::DrawRing(target, draw) : StandRules::WholeRing(target);
        region.least = ring.least;
        region.greatest = ring.greatest;
        region.occupants = alone ? std::vector<PathRegion::Occupant>{} : crowd;
        RegionEnd answer;
        answer.bound = bound;
        answer.wide = !onRing;
        answer.alone = alone;
        answer.ring = {region.least, region.greatest};
        PathGenerator path(bot);
        path.SetPathCostLimit(bound);
        bool const result = path.CalculateRegionPath(from[0], from[1], from[2], region);
        uint32 const type = path.GetPathType();
        bool const found =
            result && (type & PATHFIND_NORMAL) && !(type & PATHFIND_NOT_USING_PATH) && path.GetPath().size() >= 2;
        answer.shortOf = (type & PATHFIND_SHORT_OF_REGION) != 0;
        answer.tooLong = (path.GetSearchStatus() & TravelWalk::SEARCH_TOO_LONG) != 0;
        G3D::Vector3 const& end = path.GetActualEndPosition();
        answer.end = {end.x, end.y, end.z};
        answer.way = TravelWalk::StepAnswer{};
        answer.way.result = result;
        answer.way.type = type & ~uint32(PATHFIND_SHORT_OF_REGION);
        uint32 const lakeEnd = Acore::PathStretches::LakeEnd(path.GetStretches());
        answer.way.lake = lakeEnd != 0;
        answer.way.points = TravelWalk::WayPoints(path.GetPath(), lakeEnd);
        answer.way.dives = WayDivesOf(path, lakeEnd);
        answer.way.why = TravelWalk::SearchWhy(answer.way.type, path.GetSearchStatus());
        // the end's height is where the bot will stand (the way's points are put on the ground), which may lie off the
        // mesh's floor the search chose (a surface under it, pathing PA155); a search that did not run keeps the end's
        float const floorZ = path.GetCornerSearch().status ? path.GetCornerSearch().endFloor : end.z;
        bool const usable = found && StandRules::Usable(target, answer.end, floorZ);
        answer.usable = usable;
        answer.cost = path.GetCornerSearch().cost;
        // the drawn ring's end off the target's floor (pathing PA155): the whole region is asked as well where it holds
        // floor at the target's height; a target over its only floor (a raised spawn) asks nothing more
        bool const offFloor = onRing && usable && !answer.shortOf && StandRules::OffFloor(target, floorZ) &&
                              NavMeshSnap::HoldsFloor(bot->GetMap(), target.x, target.y, StandRules::FloorZ(target),
                                                      StandRules::GreatestAcross(target), StandRules::OFF_FLOOR_YARDS);
        StandRules::RegionStep const step = StandRules::AfterRegion(
            onRing, found, answer.shortOf, !region.occupants.empty(), usable, offFloor, answer.tooLong, listed);
        // A test probe (pathing PA148): each rung's answer, for bots under a test constraint
        PlayerbotAI* const botAI = GET_PLAYERBOT_AI(bot);
        if (botAI && botAI->testConstraints)
            LOG_INFO(
                "playerbots",
                "[Probe] {} region rung ring {:.2f}-{:.2f} occupants {} points {} from ({:.1f}, {:.1f}, {:.1f}): type "
                "0x{:x} "
                "found {} short {} end ({:.2f}, {:.2f}, {:.2f}) {:+.2f} over the centre ({:.1f}, {:.1f}, {:.1f}), "
                "floor {:+.2f} (lift {:.2f}), nodes {}, cost {:.2f}, usable {} -> step {}",
                bot->GetName(), region.least, region.greatest, region.occupants.size(), region.points.size(), from[0],
                from[1], from[2], type, found ? 1 : 0, answer.shortOf ? 1 : 0, end.x, end.y, end.z, end.z - target.z,
                target.x, target.y, target.z, floorZ - target.z, target.lift, path.GetCornerSearch().nodes, answer.cost,
                usable ? 1 : 0, static_cast<int>(step));
        answer.step = step;
        return answer;
    };
    return StandRules::AskLadder<RegionEnd>(search);
}
}  // namespace NewRpgInternal

void NewRpgBaseAction::NoteLocalFailure(char const* word, WorldPosition const& place)
{
    FailedAttempts::Failure failure;
    failure.leg = FailedAttempts::Leg::LocalPiece;
    failure.goal = SightOf(place);
    failure.spot = SightOf(WorldPosition(bot));
    botAI->GetTravel().NoteFailure(word, failure, 0);
}

bool NewRpgBaseAction::WalkBlocked(ObjectGuid target, std::vector<BlockedWay::Spot>* shut)
{
    for (GoToWalk* const walk : {goTo.get(), approachWalk.get()})
    {
        if (!walk)
            continue;
        FreshWalk(*walk);
        if (!WalkWatch::ReadBlocked(walk->watch, botAI, shut))
            continue;
        WalkWatch::Drop(walk->watch);
        return true;
    }
    return target && Steering::WalkBlocked(botAI, 0, target.GetRawValue(), shut);
}

GoTo::Answer NewRpgBaseAction::FailGoTo(GoToWalk& walk, bool endsStatus, char const* word, StatusEnd::Outcome fallback)
{
    walk = GoToWalk{};
    walk.spent = true;
    walk.lost = word;
    // A visit's walk under the idle status has no status to end: the refusal (step 2) answers its next ticks
    if (endsStatus && botAI->rpgInfo.GetStatus() != RPG_IDLE)
        RpgStatus::End(botAI, word ? ::GoTo::OutcomeOf(word) : fallback, {.word = word});
    return ::GoTo::Answer::Failed;
}

// The memory is fresh with each status
void NewRpgBaseAction::FreshWalk(GoToWalk& walk)
{
    NewRpgInfo& info = botAI->rpgInfo;
    uint32 const status = static_cast<uint32>(info.GetStatus());
    if (walk.status == status && walk.statusStart == info.startT)
        return;
    walk = GoToWalk{};
    walk.status = status;
    walk.statusStart = info.startT;
}

uint32 NewRpgBaseAction::ApproachClockMs() const
{
    BotTravel& travel = botAI->GetTravel();
    HeldTrip const* const trip = travel.Trip();
    if (trip && travel.TripHolder() == static_cast<uint32>(botAI->rpgInfo.GetStatus()))
        return trip->walkWatch.record.clockMs;
    return approachWalk ? approachWalk->watch.record.clockMs : 0;
}

GoTo::Answer NewRpgBaseAction::GoTo(WorldPosition const& place, float reach, bool endsStatus, bool* stalled)
{
    if (!goTo)
        goTo = std::make_unique<GoToWalk>();
    return JudgedWalk(*goTo, place, place, reach, true, endsStatus, false, stalled);
}

GoTo::Answer NewRpgBaseAction::Approach(ObjectGuid guid, float distance, bool endsStatus, bool quiet,
                                        std::vector<std::array<float, 3>> const& avoid, bool* stalled)
{
    if (!approachWalk)
        approachWalk = std::make_unique<GoToWalk>();
    GoToWalk& walk = *approachWalk;
    walk.spent = false;
    WorldObject* const object = botAI->GetWorldObject(guid);
    if (!object || !object->IsInWorld() || object->GetMapId() != bot->GetMapId())
        return ::GoTo::Answer::Failed;
    // A walk that waits on a trip belongs to the object it was asked for
    if (walk.byTrip && walk.object != guid)
        walk = GoToWalk{};
    FreshWalk(walk);
    // The status's own trip under way to the target (pathing PA188, GoTo::AwaitsTrip)
    auto const awaitsTrip = [&]
    {
        BotTravel& travel = botAI->GetTravel();
        HeldTrip const* const held = travel.Trip();
        return held &&
               ::GoTo::AwaitsTrip(travel.TripHolder() == walk.status, held->dest.GetMapId() == object->GetMapId(),
                                  bot->GetExactDist(held->dest), held->dest.GetExactDist2d(object));
    };
    // An approach waiting for that trip asks no search until it is over
    if (walk.awaited == guid && awaitsTrip())
        return ::GoTo::Answer::Going;
    walk.awaited = ObjectGuid();
    // The region (pathing PA.40, StandRules.h), searched once per object and reach (GoTo::RepickStand) from where the
    // bot stands: the walk's own ring between the least and the greatest distance, the target's floor, apart from the
    // bots standing or headed there, on whichever side of the target the bot's way brings it (questing QU.16). The
    // search reaches only floor joined to the bot's; its end is claimed and walked to, and the approach arrives on it
    // (StandRules::PointYards within ARRIVE_YARDS), then answers There only where the core's own check passes from the
    // bot, on its end's floor (StandRules::Arrive, PA96): on its end without it the approach ends no_path (row `stand
    // none short`). A target not reachable from here ends no_path at once. The caller's avoided points count as
    // occupants (QS29: a quest use refused there for sight). Pathing PA161: the ring is drawn near
    // (StandRules::VisitDraw), and on its end the bot turns to the target. Pathing PA207 (PA.55): the region's ends are
    // the sighted floor's points (SightFloor::Build, once per re-pick), and the arrival asks sight from where the bot
    // stands; a blind arrival asks the region once more from there (StandRules::AfterArrival, DropBlind) on the next
    // tick. Pathing PA208b (PA.55 item 8): a target no floor sees, or none of whose seeing floor can be walked to (no
    // way to it, or the trip to it failed: StandRules::FallsBack), is asked without sight; a cooking fire is not: no
    // floor sees it, it is refused before any search, none walkable, it ends no_path
    bool const repick = !walk.byTrip && ::GoTo::RepickStand(walk.object == guid && walk.avoided == avoid.size(),
                                                            walk.reach, distance, object->GetExactDist(walk.anchor));
    bool const askAgain = !walk.byTrip && !repick && walk.askAgain && walk.sighted;
    if (repick || askAgain)
    {
        // A taxi or a vessel carries the bot: no world floor to search from, and the walk waits until it is off
        if (bot->IsInFlight() || bot->GetTransport() || bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT))
            return ::GoTo::Answer::Going;
        // A live entry of the record refuses the object, or a start here, before any search (pathing PA199c); then a
        // listed unreached spawn at its spawn point (PA199e): row `trip unreached_spawn` (reason the list's cause,
        // value the unit's yards from its spawn point, ref the spawn id), its Stuck row and its place entry
        std::string_view const listed = UnreachedSpawns::CauseOf(object);
        float const offSpawn = listed.empty() ? 0.0f : UnreachedSpawns::YardsFromSpawn(object);
        ::GoTo::BeforeSearch const refused = ::GoTo::RefusedBeforeSearch(
            FailedAttempts::Refusal(botAI->GetTravel().Failures(), SightOf(WorldPosition(object)),
                                    SightOf(WorldPosition(bot)), getMSTime()),
            listed, offSpawn);
        if (refused.listed && ::GoTo::MarksFailure(quiet))
        {
            uint32 const spawn = UnreachedSpawns::SpawnOf(object);
            LOG_DEBUG("playerbots",
                      "[Route] {} approach to {} spawn {} refused: an unreached spawn ({}), {:.1f} yd from its spawn "
                      "point, {:.0f} yd away",
                      bot->GetName(), object->GetEntry(), spawn, listed, offSpawn, bot->GetExactDist(object));
            // ref 0: the row names no trip; the spawn id is an alternative (pathing-2 PB10)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "unreached_spawn", listed, offSpawn,
                               {{"bot_yd", bot->GetExactDist(object)},
                                {"entry", static_cast<float>(object->GetEntry())},
                                {"spawn", static_cast<float>(spawn)}},
                               0);
            EventLog::Emit(bot, EventLog::EventType::Stuck, refused.word,
                           static_cast<uint32>(botAI->rpgInfo.GetStatus()));
            NoteLocalFailure(refused.word, WorldPosition(object));
        }
        if (refused.word)
            return FailGoTo(walk, endsStatus, refused.listed ? refused.word : ::GoTo::RefusedWord(refused.word),
                            ::GoTo::OutcomeOf(refused.word));
        SightFloor::Live const liveTarget = SightFloor::Of(object, bot->GetObjectSize(), distance);
        StandRules::Target target = liveTarget.target;
        // an object's floor (pathing PA161d): its base may lie under the floor it rises through (a smithy's forge)
        if (object->ToGameObject())
            target.lift = NavMeshSnap::ObjectLift(bot->GetMap(), target);
        uint32 const now = getMSTime();
        std::array<float, 3> const from{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
        std::vector<std::array<float, 3>> occupants = NewRpgInternal::StandOccupants(bot, target, now);
        occupants.insert(occupants.end(), avoid.begin(), avoid.end());
        // the near draw is a visit's (a talk, a trade, a station): a creature hostile to the bot (a beast to tame, a
        // ranged quest use on a mob) is approached anywhere within the caller's reach, not walked up to; a neutral
        // town's vendor is no such creature. The ask again keeps the re-pick's draw
        Unit* const unit = object->ToUnit();
        float const draw = askAgain ? walk.draw
                           : unit && bot->IsHostileTo(unit)
                               ? static_cast<float>(rand_norm())
                               : StandRules::VisitDraw(target, static_cast<float>(rand_norm()));
        // The sighted floor (PA.55): the whole ring's floor points in the target's band that see the target from the
        // bot's eye on foot, the grid at an offset drawn for this approach, the bot's own place one point; the ask
        // again reuses the set less the points round its blind place. One ask again per approach, across its re-picks
        // (askedAgain clears at its There), so it asks its region at most once per re-pick and once more
        if (repick)
        {
            float const offsetX = StandRules::GridOffset(rand_norm());
            float const offsetY = StandRules::GridOffset(rand_norm());
            // under water the stand is in open water round the target (water-movement WM8a)
            std::optional<SightFloor::Floor> water;
            if (!liveTarget.body.fire && bot->GetMap()->IsUnderWater(bot->GetPhaseMask(), target.x, target.y, target.z,
                                                                     bot->GetCollisionHeight()))
                water = SightFloor::BuildWater(bot->GetMap(), bot->GetPhaseMask(), target, liveTarget.body,
                                               StandRules::WholeRing(target), SightFloor::EyeOnFoot(bot));
            walk.sighted = std::make_shared<SightFloor::Floor>(
                water ? std::move(*water)
                      : SightFloor::Build(bot->GetMap(), bot->GetPhaseMask(), target, liveTarget.body,
                                          StandRules::WholeRing(target), SightFloor::EyeOnFoot(bot), &from, offsetX,
                                          offsetY));
        }
        walk.askAgain = false;
        walk.draw = draw;
        walk.lift = target.lift;
        std::vector<PathRegion::Point> const& seen = walk.sighted->seen;
        walk.fire = liveTarget.body.fire;
        // A fire's room floor, built only where it decides (PB.13)
        auto const hasRoom = [&] { return walk.fire && SightFloor::HasRoom(bot->GetMap(), target, *walk.sighted); };
        StandRules::SightVerdict verdict =
            StandRules::JudgeSight(walk.sighted->asked, seen.size(), walk.fire, walk.sighted->room.size());
        // none of the seeing floor could be walked to earlier in this approach: without sight again
        if (walk.unsighted == guid && StandRules::FallsBack(StandRules::BySight(verdict), walk.fire, hasRoom()))
            verdict = StandRules::SightVerdict::Unsighted;
        walk.bySight = StandRules::BySight(verdict);
        if (botAI->testConstraints)
            LOG_INFO("playerbots",
                     "[Probe] {} approach sight {} from ({:.1f}, {:.1f}, {:.1f}): asked {} seen {} verdict {} "
                     "again {}",
                     bot->GetName(), object->GetEntry(), from[0], from[1], from[2], walk.sighted->asked, seen.size(),
                     static_cast<int>(verdict), askAgain ? 1 : 0);
        // The row's counts: the floor points that see the target, the floor points asked for sight
        float const seenCount = static_cast<float>(seen.size());
        float const asked = static_cast<float>(walk.sighted->asked);
        if (verdict == StandRules::SightVerdict::Refused)
        {
            // No floor sees a fire and its room has none (PA.55 item 8, PB.13): refused before any search or trip, the
            // object's place for a while (pathing PA199c), row `stand none out_of_sight`
            LOG_DEBUG(
                "playerbots",
                "[Route] {} approach to fire {} at ({:.1f}, {:.1f}, {:.1f}) refused: none of {} floor points sees "
                "it",
                bot->GetName(), object->GetEntry(), target.x, target.y, target.z, walk.sighted->asked);
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Stand, "none", "out_of_sight", 0.0f,
                               {{"seen", 0.0f}, {"pts", asked}, {"deg", 0.0f}, {"fire", 1.0f}}, object->GetEntry());
            if (::GoTo::MarksFailure(quiet))
            {
                EventLog::Emit(bot, EventLog::EventType::Stuck, "no_path",
                               static_cast<uint32>(botAI->rpgInfo.GetStatus()));
                NoteLocalFailure("no_path", WorldPosition(object));
            }
            return FailGoTo(walk, endsStatus, "no_path", StatusEnd::Outcome::Abandoned);
        }
        // One region search (the ladder's rungs, AskLadder) with the seen points as its only ends; without sight with
        // every floor point asked (all within the target's reach, StandRules::SightedFloor; a fire: its room's points),
        // a region without floor points with none. No way to any seen point (NoPath): a target is asked once more,
        // without
        // sight, for the rest of the approach (StandRules::FallsBack), where floor no ray saw makes it another list
        // (the same list from the same place answers the same). The ask again keeps the approach's bound
        auto const askRegion = [&](bool bySight)
        {
            std::vector<PathRegion::Point> points = seen;
            if (!bySight)
            {
                auto const& more = walk.fire ? walk.sighted->room : walk.sighted->blind;
                points.insert(points.end(), more.begin(), more.end());
            }
            float const bound = askAgain ? walk.bound : 0.0f;
            if (walk.sighted->water)
                return AskWaterStand(bot, from, target, occupants, points, bound);
            return NewRpgInternal::AskRegion(bot, from, target, occupants, draw, points, bound);
        };
        NewRpgInternal::RegionEnd region = askRegion(walk.bySight);
        bool found = region.step == StandRules::RegionStep::Take;
        StandRules::AskStep next = StandRules::AfterAsk(found, region.tooLong, walk.tripped == guid, awaitsTrip);
        if (next == StandRules::AskStep::NoPath && walk.bySight &&
            StandRules::FallsBack(walk.bySight, walk.fire, hasRoom()) && (walk.fire || !walk.sighted->blind.empty()))
        {
            verdict = StandRules::SightVerdict::Unsighted;
            walk.bySight = false;
            walk.unsighted = guid;
            region = askRegion(false);
            found = region.step == StandRules::RegionStep::Take;
            next = StandRules::AfterAsk(found, region.tooLong, walk.tripped == guid, awaitsTrip);
        }
        // The row: the end's side of the target, near (within 90 degrees of where the bot came from along its way:
        // StandRules::CameFrom, SideWord) or far (round the target), and how it was found (StandRules::SightedWord: ok,
        // wide: in the whole region, crowded: asked again without the occupants, nearest: the region's nearest point,
        // never with listed points; out_of_sight: without sight, where no floor sees the target (seen 0) or none of the
        // seen points could be walked to (seen over 0), or a fire refused above), or none: on_trip (the status's trip
        // under way leads to the target), unreachable (no way to the region, or none within GoTo::ApproachBound after
        // the approach's own trip; with seen over 0 a fire passed for sight) or trip (none within it yet: the approach
        // goes by a trip first, not a failure); value the end's yards across from the target, then the floor points
        // that see the target, the floor points asked for sight and the end's bearing from the target in degrees (the
        // spread is read from the rows)
        float const dx = region.end[0] - target.x;
        float const dy = region.end[1] - target.y;
        float const bearing = StandRules::Bearing(target, region.end[0], region.end[1]);
        bool const trip = next == StandRules::AskStep::Trip;
        bool const awaits = next == StandRules::AskStep::Await;
        char const* side = "none";
        char const* how = trip ? "trip" : (awaits ? "on_trip" : "unreachable");
        if (found)
        {
            std::vector<std::array<float, 3>> way;
            way.reserve(region.way.points.size());
            for (TravelWalk::ProbePoint const& point : region.way.points)
                way.push_back({point.x, point.y, point.z});
            side = StandRules::SideWord(StandRules::CameFrom(way, target), bearing);
            how = StandRules::SightedWord(verdict, region.shortOf, region.alone, region.wide);
        }
        WorldLog::Decision(
            bot, WorldLogFormat::DecisionKind::Stand, side, how, found ? std::sqrt(dx * dx + dy * dy) : 0.0f,
            {{"seen", seenCount}, {"pts", asked}, {"deg", found ? bearing : 0.0f}, {"fire", walk.fire ? 1.0f : 0.0f}},
            object->GetEntry());
        if (trip)
        {
            // A way far round (GoTo::ApproachBound: across a lift, round a wall) is the travel graph's: the trip's
            // route walks directly only where the mesh finds the way within the same bound (RouteRules' DirectChoice),
            // so it takes the graph's links, and the region is asked again where the trip arrives (pathing PA115e)
            LOG_DEBUG(
                "playerbots",
                "[Route] {} approach to {} at ({:.1f}, {:.1f}, {:.1f}), {:.0f} yd: no way within the bound, a trip "
                "first",
                bot->GetName(), object->GetEntry(), target.x, target.y, target.z, bot->GetExactDist(object));
            // under the sighted floor to the seen point nearest the target (StandRules::TripAim), arrived within
            // TRIP_AIM_YARDS; without sight: to the target's place
            std::size_t const aim = walk.bySight ? StandRules::TripAim(seen, target, PlaceOf) : seen.size();
            walk.point = aim < seen.size()
                             ? WorldPosition(object->GetMapId(), seen[aim].at.x, seen[aim].at.y, seen[aim].at.z)
                             : WorldPosition();
            walk.byTrip = true;
            walk.there = false;
            walk.state = {};
            walk.object = guid;
            walk.anchor = WorldPosition(object);
            walk.reach = distance;
            walk.avoided = avoid.size();
            return ::GoTo::Answer::Going;
        }
        if (awaits)
        {
            walk.awaited = guid;
            walk.object = ObjectGuid();
            return ::GoTo::Answer::Going;
        }
        if (!found)
        {
            // No end of the region: the object's place is refused for a while (pathing PA199c, INTERFACE 9), under
            // water with the water's word
            char const* const dive = TravelWalk::DiveWord(region.way.why);
            char const* const word = dive ? dive : ::GoTo::NOT_CARRIED;
            if (::GoTo::MarksFailure(quiet))
            {
                EventLog::Emit(bot, EventLog::EventType::Stuck, word, static_cast<uint32>(botAI->rpgInfo.GetStatus()));
                NoteLocalFailure(word, WorldPosition(object));
            }
            return FailGoTo(walk, endsStatus, word, StatusEnd::Outcome::Abandoned);
        }
        NewRpgInternal::ClaimStand(bot, region.end[0], region.end[1], region.end[2], now);
        walk.there = false;
        walk.object = guid;
        walk.anchor = WorldPosition(object);
        walk.point = WorldPosition(object->GetMapId(), region.end[0], region.end[1], region.end[2]);
        walk.reach = distance;
        walk.avoided = avoid.size();
        walk.searched = std::move(region.way);
        walk.searchedFrom = from;
        walk.bound = region.bound;
    }
    // The trip first (a way far round): to its seen point within StandRules::TRIP_AIM_YARDS, else to the target's place
    // within its region's widest ring; there the set is built and the region asked again. A trip to a seen point that
    // fails is none of the seeing floor walkable (StandRules::FallsBack, pathing PA208b): quiet and not ending the
    // status, it goes on to the target's place, where the region is asked without sight; a fire's fails as any
    if (walk.byTrip)
    {
        bool const toSeen = walk.point != WorldPosition();
        bool const room = toSeen && walk.fire && walk.sighted &&
                          SightFloor::HasRoom(bot->GetMap(), StandTargetOf(bot, object, distance), *walk.sighted);
        bool const fallsBack = toSeen && StandRules::FallsBack(true, walk.fire, room);
        // what FailGoTo clears and the trip to the place keeps
        uint32 const status = walk.status;
        uint32 const statusStart = walk.statusStart;
        WorldPosition const tripAnchor = walk.anchor;
        float const reach = walk.reach;
        std::size_t const avoided = walk.avoided;
        ObjectGuid const askedAgain = walk.askedAgain;
        ::GoTo::Answer const trip = !toSeen
                                        ? JudgedWalk(walk, walk.anchor, walk.anchor,
                                                     StandRules::GreatestAcross(StandTargetOf(bot, object, distance)),
                                                     true, endsStatus, quiet, stalled)
                                        : JudgedWalk(walk, walk.point, walk.point, StandRules::TRIP_AIM_YARDS, true,
                                                     endsStatus && !fallsBack, quiet || fallsBack, stalled);
        if (trip == ::GoTo::Answer::Failed && fallsBack)
        {
            LOG_DEBUG("playerbots",
                      "[Route] {} approach to {}: the trip to a seen point failed, on to its place without sight",
                      bot->GetName(), object->GetEntry());
            walk.status = status;
            walk.statusStart = statusStart;
            walk.object = guid;
            walk.anchor = tripAnchor;
            walk.reach = reach;
            walk.avoided = avoided;
            walk.askedAgain = askedAgain;
            walk.unsighted = guid;
            walk.byTrip = true;
            walk.point = WorldPosition();
            return ::GoTo::Answer::Going;
        }
        if (trip != ::GoTo::Answer::There)
            return trip;

        walk.byTrip = false;
        walk.tripped = walk.object;
        walk.object = ObjectGuid();
        walk.state = {};
        return ::GoTo::Answer::Going;
    }
    WorldPosition const anchor = walk.anchor;
    WorldPosition const point = walk.point;
    // The arrival (PA96): on its end, then the core's check and the end's floor from where the bot stands, with the
    // live object's target, built only when the bot is on its end
    std::array<float, 3> const at{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    std::array<float, 3> const on{point.GetPositionX(), point.GetPositionY(), point.GetPositionZ()};
    std::array<float, 3> const objectAt{object->GetPositionX(), object->GetPositionY(), object->GetPositionZ()};
    // A There already granted from here to the object there (StandRules::StillThere): no check and no ray again
    bool const still = walk.there && StandRules::StillThere(at, walk.thereAt, objectAt, walk.thereObject);
    walk.there = still;
    StandRules::Target live;
    SightFloor::Live current;
    bool asked = false;
    bool reaches = false;
    auto const reachesNow = [&]
    {
        current = SightFloor::Of(object, bot->GetObjectSize(), distance);
        live = current.target;
        asked = true;
        reaches = StandRules::Reaches(live, on, at);
        return reaches;
    };
    // In sight (PA.55): one ray from the bot's eye on foot where it stands, as the set's points were asked
    auto const seesNow = [&]
    {
        StandRules::Target aimed = current.target;
        aimed.lift = walk.lift;
        return SightFloor::Sees(bot->GetMap(), bot->GetPhaseMask(), aimed, current.body, SightFloor::EyeOnFoot(bot),
                                at);
    };
    // The arrival's row: value the bot's core distance, the core's reach, its height over the target, on its point's
    // floor (1) or not (0)
    auto const arrivalRow = [&](char const* reason)
    {
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Stand, "none", reason,
                           StandRules::CoreYards(live, at[0], at[1], at[2]),
                           {{"reach", StandRules::ReachYards(live)},
                            {"dz", at[2] - live.z},
                            {"floor", StandRules::OnFloor(on[0], on[1], on[2], at[0], at[1], at[2]) ? 1.0f : 0.0f}},
                           object->GetEntry());
    };
    StandRules::Arrival const arrival =
        still ? StandRules::Arrival::There
              : StandRules::Arrive(StandRules::PointYards(at[0], at[1], at[2], on[0], on[1], on[2]), reachesNow,
                                   walk.bySight && walk.sighted, seesNow);
    if (arrival == StandRules::Arrival::Blind)
    {
        // In reach, out of sight (pathing PA207): the first asks the region once more from here with the seen points
        // round it dropped (StandRules::DropBlind), on the next tick. A second, or none left, uses the target without
        // sight (pathing PA208b, PD8b): a person from here, a fire from its room's floor; a fire without room ends
        arrivalRow("blind");
        bool const room = walk.fire && walk.sighted &&
                          SightFloor::HasRoom(bot->GetMap(), StandTargetOf(bot, object, distance), *walk.sighted);
        bool const fallsBack = StandRules::FallsBack(walk.bySight, walk.fire, room);
        StandRules::ArrivalStep step = StandRules::AfterArrival(arrival, walk.askedAgain == guid, 0.0f, fallsBack);
        if (step == StandRules::ArrivalStep::AskAgain)
        {
            if (StandRules::DropBlind(walk.sighted->seen, at, PlaceOf))
            {
                walk.askedAgain = guid;
                walk.askAgain = true;
                return ::GoTo::Answer::Going;
            }
            step = StandRules::AfterArrival(arrival, true, 0.0f, fallsBack);
        }
        if (step == StandRules::ArrivalStep::Unsighted)
        {
            walk.unsighted = guid;
            walk.bySight = false;
            walk.askAgain = walk.fire;
            return ::GoTo::Answer::Going;
        }
        LOG_DEBUG("playerbots", "[Route] {} approach to {} blind on its point at ({:.1f}, {:.1f}, {:.1f}): no_path",
                  bot->GetName(), object->GetEntry(), at[0], at[1], at[2]);
        if (::GoTo::MarksFailure(quiet))
        {
            EventLog::Emit(bot, EventLog::EventType::Stuck, "no_path", static_cast<uint32>(botAI->rpgInfo.GetStatus()));
            NoteLocalFailure("no_path", anchor);
        }
        return FailGoTo(walk, endsStatus, "no_path", StatusEnd::Outcome::Abandoned);
    }
    if (arrival == StandRules::Arrival::Short)
    {
        // A target that walked off is picked again, and no failure of its place (pathing PD8b, PD.4)
        if (StandRules::AfterArrival(arrival, false, object->GetExactDist(anchor)) == StandRules::ArrivalStep::Repick)
        {
            walk.object = ObjectGuid();
            return ::GoTo::Answer::Going;
        }
        arrivalRow("short");
        LOG_DEBUG("playerbots",
                  "[Route] {} approach to ({:.1f}, {:.1f}, {:.1f}) short on its point: core {:.1f} yd of {:.1f}, "
                  "{:.1f} yd over the target; asked from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, {:.1f})",
                  bot->GetName(), live.x, live.y, live.z, StandRules::CoreYards(live, at[0], at[1], at[2]),
                  StandRules::ReachYards(live), at[2] - live.z, at[0], at[1], at[2], on[0], on[1], on[2]);
        if (::GoTo::MarksFailure(quiet))
        {
            EventLog::Emit(bot, EventLog::EventType::Stuck, "no_path", static_cast<uint32>(botAI->rpgInfo.GetStatus()));
            NoteLocalFailure("no_path", anchor);
        }
        return FailGoTo(walk, endsStatus, "no_path", StatusEnd::Outcome::Abandoned);
    }
    ::GoTo::Answer const answer =
        JudgedWalk(walk, anchor, point, StandRules::ARRIVE_YARDS, false, endsStatus, quiet, stalled);
    // An arrival ends the approach: the next one to this object has its own trip
    if (answer == ::GoTo::Answer::There)
    {
        walk.tripped = ObjectGuid();
        walk.askedAgain = ObjectGuid();
        walk.unsighted = ObjectGuid();
        if (arrival == StandRules::Arrival::There)
        {
            walk.there = true;
            walk.thereAt = at;
            walk.thereObject = objectAt;
        }
    }
    // The guard (check approach_there_out_of_reach): a There the arrival did not grant
    if (answer == ::GoTo::Answer::There && !still && !(asked ? reaches : reachesNow()))
        arrivalRow("there_short");
    // On its end the bot turns to its target (pathing PA161), once: then the target lies in the arc
    if (answer == ::GoTo::Answer::There && !bot->HasInArc(StandRules::FACE_DEGREES * StandRules::PI / 180.0f, object))
    {
        if (bot->isMoving())
            BotMotion::Stop(botAI, *bot);
        if (!Steering::Refuses(botAI, Steering::Raw::Turn))
            botAI->Face(TurnGoal::At(object), TurnSnapSite::Arrive);
    }
    return answer;
}

GoTo::Answer NewRpgBaseAction::JudgedWalk(GoToWalk& walk, WorldPosition const& place, WorldPosition const& target,
                                          float reach, bool trips, bool endsStatus, bool quiet, bool* stalled)
{
    using ::GoTo::Answer;
    using ::GoTo::Step;
    walk.spent = false;
    if (place == WorldPosition())
        return Answer::Going;

    BotTravel& travel = botAI->GetTravel();
    uint32 const status = static_cast<uint32>(botAI->rpgInfo.GetStatus());
    uint32 const now = getMSTime();
    ::GoTo::Place const at{place.GetMapId(), place.GetPositionX(), place.GetPositionY(), place.GetPositionZ()};
    // The memory is fresh with each status, the local piece's with each place
    FreshWalk(walk);
    if (!(walk.place == at))
    {
        walk.place = at;
        walk.progress = {};
        walk.ordered = false;
    }
    walk.spent = true;

    ::GoTo::Facts facts;
    facts.place = at;
    facts.sameMap = place.GetMapId() == bot->GetMapId();
    // An approach arrives at its region's end (PA47 G350, PA.40): it measures the bot and the path's end to the end,
    // across the floor (StandRules::PointYards); a local piece to the place, in 3D
    bool const atPoint = !trips;
    auto const yardsTo = [&](float x, float y, float z)
    {
        return atPoint ? StandRules::PointYards(x, y, z, target.GetPositionX(), target.GetPositionY(),
                                                target.GetPositionZ())
                       : place.GetExactDist(x, y, z);
    };
    facts.yards = facts.sameMap ? yardsTo(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) : 0.0f;
    facts.reach = reach;
    facts.localRange = trips ? ::GoTo::LOCAL_RANGE_YARDS : ::GoTo::APPROACH_RANGE_YARDS;
    facts.tripAllowed = trips;
    facts.tripHeld = trips && travel.Trip() != nullptr && travel.TripHolder() == status;
    if (!facts.tripHeld)
    {
        // A taxi or a vessel owns the bot's movement: no query, no request and no order until it is off
        if (bot->IsInFlight() || bot->GetTransport() || bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT))
            return Answer::Going;
        // Step 2, the record of failed attempts: a live place entry refuses the place with its cause, a live entry
        // that refuses a start where the bot stands (off_mesh, takeoff, a walk refused at its start: PA56) refuses
        // the start with its cause; no path query and no request. One that refuses only a start asking a route
        // (no_start, PA160) refuses the trip's ask alone (Decide). Not read while the status's trip is under way: the
        // follower's ends are its own, and the trip's end tells
        FailedAttempts::Record const& record = travel.Failures();
        WorldTravel::SightPoint const here = SightOf(WorldPosition(bot));
        std::string_view const refused = FailedAttempts::Refusal(record, SightOf(place), here, now);
        if (!refused.empty())
            facts.refused = ::GoTo::RefusedWord(refused);
        else if (std::string_view const route = FailedAttempts::StartRefusedBy(record, here, now, true); !route.empty())
            facts.routeRefused = ::GoTo::RefusedWord(route);
        // Water-movement WM8b: the dive ahead waits for a full breath
        if (BotMotion::FillsBreath(*botAI, *bot))
            return Answer::Going;
    }

    // The move stamp changes when the bot's motion is no longer the local order given here (another action moved
    // it, the motion ended, the piece was not served for a while), never by that order itself
    auto const read = [&] { return travel.ReadTravelWalk(true); };
    // A long gap between two passes was somebody else's (a fight): the move is no longer the local order's
    TravelProgress::SkipGap(walk.progress, now, walk.lastMs, LOCAL_GAP_MS);
    if (walk.ordered)
    {
        TravelProgress::Motion const motion = read();
        if (!motion.Active || !walk.progress.SameGenerator(motion))
        {
            walk.progress.Suspend();
            walk.ordered = false;
            ++walk.moveSeq;
        }
    }
    facts.moveStamp = walk.moveSeq;

    // The judge: one path query, asked by step 4 alone and only for a new place or a changed move: one search (pathing
    // PA5, PA115b). An approach orders the furthest point of that path within the follower's lookahead
    // (TravelWalk::OrderPoint); a local piece asks and orders as before
    // endX, endY, endZ: the walk's own end, the judged way's end where an approach orders a point within its lookahead
    struct
    {
        float x, y, z;
        uint32 type;
        float lastStep;
        float endX, endY, endZ;
        float beyond;  // yards from x, y, z along the way to its end and on to the target
    } order{};
    std::optional<float> yardsToDive;  // of the way judged now: to where it goes under water
    auto const judge = [&]
    {
        TravelWalk::ProbePoint const from{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
        TravelWalk::ProbePoint const to{target.GetPositionX(), target.GetPositionY(), target.GetPositionZ()};
        // Count and time of the judges, one search each (pathing PA5, PA115b; until PA115b the wide ones only)
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "Travel::ApproachJudge")
                                                        : nullptr);
        // An approach's first judge where its region search started reads that search's way (PA.40: one search)
        bool const searched =
            !trips && walk.searched &&
            TravelWalk::Distance(from, TravelWalk::ProbePoint{walk.searchedFrom[0], walk.searchedFrom[1],
                                                              walk.searchedFrom[2]}) <= StandRules::ARRIVE_YARDS;
        TravelWalk::StepAnswer answer =
            searched
                ? std::move(*walk.searched)
                : NewRpgInternal::AskTravelPath(
                      bot, from, to,
                      ::GoTo::JudgeBound(trips ? 0.0f : walk.bound,
                                         TravelWalk::Distance(from, TravelWalk::ProbePoint{walk.anchor.GetPositionX(),
                                                                                           walk.anchor.GetPositionY(),
                                                                                           walk.anchor.GetPositionZ()}),
                                         TravelWalk::Distance(from, to)));
        walk.searched.reset();
        // A place off the joined floor (pathing PA129, GoTo::AsksPlaceRegion): the region round it within the reach,
        // searched from the bot; a region end taken is the walk's (its way judged and ordered below as the place's)
        TravelWalk::ProbePoint const pointEnd = answer.points.empty() ? from : answer.points.back();
        bool const pointCarried = ::GoTo::Carried(answer.type, yardsTo(pointEnd.x, pointEnd.y, pointEnd.z), reach);
        if (::GoTo::AsksPlaceRegion(trips, pointCarried, answer.why) &&
            NewRpgInternal::NavTileLoaded(
                bot, {place.GetMapId(), place.GetPositionX(), place.GetPositionY(), place.GetPositionZ()}))
        {
            NewRpgInternal::RegionEnd region = NewRpgInternal::AskRegion(
                bot, {from.x, from.y, from.z},
                StandRules::ForPlace(place.GetPositionX(), place.GetPositionY(), place.GetPositionZ(), reach), {},
                static_cast<float>(rand_norm()));
            bool const taken = region.step == StandRules::RegionStep::Take;
            LOG_DEBUG("playerbots",
                      "[Route] {} local piece to ({:.1f}, {:.1f}, {:.1f}), reach {:.1f}: the place's own search {}, "
                      "the region round it {} (step {}), end ({:.1f}, {:.1f}, {:.1f})",
                      bot->GetName(), place.GetPositionX(), place.GetPositionY(), place.GetPositionZ(), reach,
                      TravelWalk::WhyWord(answer.why), taken ? "taken" : "not taken", static_cast<int>(region.step),
                      region.end[0], region.end[1], region.end[2]);
            if (taken)
                answer = std::move(region.way);
        }
        TravelWalk::ProbePoint const end = answer.points.empty() ? from : answer.points.back();
        float const lastStep = MeshMove::LastStep(answer.points);
        float const endYards = yardsTo(end.x, end.y, end.z);
        bool carried = ::GoTo::Carried(answer.type, endYards, reach);
        walk.diveWord = carried ? nullptr : TravelWalk::DiveWord(answer.why);
        if (auto const dive = std::find_if(answer.dives.begin(), answer.dives.end(), [](uint8 wet) { return wet; });
            dive != answer.dives.end())
            yardsToDive = TravelWalk::Distance(from, answer.points[dive - answer.dives.begin()]);
        order = {end.x, end.y, end.z, answer.type, lastStep, end.x, end.y, end.z, TravelWalk::Distance(end, to)};
        // A local piece's move ends at the holder's reach (pathing PA47, TravelWalk::ReachCut): its approach takes the
        // last yards to its stand point. Out of a liquid that hurts the way counts from the shore: no move ends in it
        if (carried && trips)
        {
            TravelWalk::ProbePoint const cut = TravelWalk::ReachCut(
                std::span<TravelWalk::ProbePoint const>(answer.points).subspan(answer.lake ? 1 : 0),
                {place.GetPositionX(), place.GetPositionY(), place.GetPositionZ()}, reach,
                std::span<std::uint8_t const>(answer.dives).subspan(answer.lake && !answer.dives.empty() ? 1 : 0));
            order.x = cut.x;
            order.y = cut.y;
            order.z = cut.z;
            order.endX = cut.x;
            order.endY = cut.y;
            order.endZ = cut.z;
            order.beyond = TravelWalk::Distance(cut, to);
        }
        // An approach orders the furthest point of the judged way within the follower's lookahead
        // (TravelWalk::OrderPoint). The judged call is the point move's own (one search, pathing PA115b; until then a
        // second judge asked the point move's path of 1,024 nodes)
        char const* const refusedBy = "judged path";
        if (carried && !trips && answer.points.size() >= 2)
        {
            std::uint32_t const at = TravelWalk::OrderPoint(answer.points, TravelWalk::LOOKAHEAD_YARDS);
            TravelWalk::ProbePoint const point = answer.points[at];
            order.beyond += TravelWalk::YardsFrom(answer.points, at);
            order.x = point.x;
            order.y = point.y;
            order.z = point.z;
        }
        // The judge's refusal with its inputs (debug level), as the follower's "refused by the navmesh" line: the
        // place is near and a trip is asked instead, or the approach ends; then the search's reason word (PA4's) and
        // the points count, which tell a search that ran out from one over the engine's point limit
        if (!carried)
        {
            // PA29: the refusal's reason in the world log, once per judge (the end in alt1/alt2, no probe steps)
            WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip,
                               TravelWalk::RefusalChoice(trips ? TravelWalk::RefusalCaller::LocalPiece
                                                               : TravelWalk::RefusalCaller::Approach),
                               TravelWalk::RefusalReason(TravelWalk::Probe::PathType, answer.why),
                               TravelWalk::Distance(from, to), {{"to_x", to.x}, {"to_y", to.y}, {"steps", 0.0f}}, 0);
            LOG_DEBUG("playerbots",
                      "[Route] {} {} to ({:.1f}, {:.1f}, {:.1f}) {:.0f} yd, reach {:.1f}: type 0x{:x}, last step "
                      "{:.1f} yd, end ({:.1f}, {:.1f}, {:.1f}) {:.1f} yd from the place: not carried; search {}, {} "
                      "points; refused by the {} (type 0x{:x}, last step {:.1f} yd); asked from ({:.1f}, {:.1f}, "
                      "{:.1f}) to ({:.1f}, {:.1f}, {:.1f})",
                      bot->GetName(), trips ? "local piece" : "approach", place.GetPositionX(), place.GetPositionY(),
                      place.GetPositionZ(), facts.yards, reach, answer.type, lastStep, end.x, end.y, end.z, endYards,
                      TravelWalk::WhyWord(answer.why), answer.points.size(), refusedBy, order.type, order.lastStep,
                      from.x, from.y, from.z, to.x, to.y, to.z);
        }
        return carried;
    };
    ::GoTo::Decision const decision =
        ::GoTo::Decide(facts, walk.state, [&] { return RpgStatus::TakeTripEnd(botAI); }, judge);

    // The local piece's typed end in the record of failed attempts (the trip's own ends are noted by the follower)
    // A failed end that is read here and not by a give-up of the mover: its Stuck row and, for a local piece, its
    // entry in the record (step 2 refuses the place for a while); a quiet order's failure writes neither
    auto const failed = [&](char const* word, StatusEnd::Outcome fallback, bool local)
    {
        // The judge was refused in the water: its word says more
        if (local && walk.diveWord)
            word = walk.diveWord;
        if (::GoTo::MarksFailure(quiet))
        {
            if (WorldTravel::EndWritesStuckRow(word ? word : StatusEnd::Word(fallback)))
                EventLog::Emit(bot, EventLog::EventType::Stuck, word ? word : StatusEnd::Word(fallback), status);
            if (local && word)
                NoteLocalFailure(word, place);
        }
        return FailGoTo(walk, endsStatus, word, fallback);
    };
    // walkflush (a test's constraint): a local piece's MeshMiss rows are written at its end
    auto const localEnded = [&]
    {
        if (walk.local)
            TravelOrders::FlushWalk(botAI);
        walk.local = false;
    };
    switch (decision.step)
    {
        case Step::There:
            WalkWatch::Drop(walk.watch);
            localEnded();
            BotMotion::NoteDiveReached(*botAI);
            return Answer::There;
        case Step::Refused:
            // No row: the refusal's Stuck row was written when the place was given up
            return FailGoTo(walk, endsStatus, decision.word, decision.outcome);
        case Step::EndRead:
            if (decision.answer == Answer::There)
                return Answer::There;
            return failed(decision.word, decision.outcome, false);
        case Step::Local:
        {
            if (decision.answer == Answer::Failed)
            {
                // An approach whose stand point the mesh does not carry: a typed end, no trip and no other move
                localEnded();
                return failed(decision.word, decision.outcome, true);
            }
            // No way round a creature, and the caller did not ask first (WalkBlocked): the next status update ends the
            // status with the danger outcome. A walk that is no status's own fails
            std::vector<BlockedWay::Spot> shut;
            if (WalkWatch::ReadBlocked(walk.watch, botAI, &shut))
            {
                localEnded();
                NewRpgHelpers::NoteOrderShutBy(botAI, shut);
                NewRpgStatus const now = botAI->rpgInfo.GetStatus();
                if (now != RPG_IDLE && now != RPG_DO_QUEST && now != RPG_DO_GATHER && !travel.Trip())
                {
                    WalkWatch::Drop(walk.watch);
                    botAI->rpgInfo.wayBlockedAt = botAI->rpgInfo.startT;
                    return Answer::Going;
                }
                Awareness::RaiseWalkDanger(botAI);
                return FailGoTo(walk, endsStatus, "way_blocked", StatusEnd::Outcome::Danger);
            }
            // The walk's record (WalkRules.h): 30 s in which its way got no 5 yd shorter, or two orders in a row that
            // moved nothing, end it; the executor's ticks are its looks
            walk.lastMs = now;
            WalkWatch::Walk seen;
            seen.goal = WalkWatch::GoalAt(trips ? ObjectGuid::Empty : walk.object, target);
            seen.who = WalkWatch::WhoHas(botAI, now);
            seen.beyond = walk.beyond;
            seen.gaps = true;
            WalkRules::Result const walked = WalkWatch::Look(walk.watch, botAI, seen);
            if (walked == WalkRules::Result::Stalled || walked == WalkRules::Result::NoWay)
            {
                WalkWatch::GaveUpRow(walk.watch, bot, trips ? "local" : "approach", status);
                // The mover's give-up: the Stuck row with its classified cause, the record's entry, the off-mesh
                // recovery (which notes its own spot); a quiet order's writes none, nor one its caller acts on
                WorldTravel::StuckCause cause = WorldTravel::StuckCause::Other;
                char const* const word = ::GoTo::GiveUpWord(quiet || stalled,
                                                            [&]
                                                            {
                                                                cause = GiveUpWalk(place);
                                                                return WorldTravel::StuckCauseWord(cause);
                                                            });
                if (word && cause != WorldTravel::StuckCause::OffMesh)
                    NoteLocalFailure(word, place);
                localEnded();
                if (stalled)
                    *stalled = true;
                return FailGoTo(walk, endsStatus && !stalled, word, StatusEnd::Outcome::Stuck);
            }
            if (decision.orderLocal)
            {
                if (yardsToDive && BotMotion::FillFirst(*botAI, *bot, *yardsToDive))
                {
                    ++walk.moveSeq;  // judged again with the full breath
                    return Answer::Going;
                }
                // Counted as kind other (WT71): only a carried path is ordered, so it adds no miss
                bool const moved = TravelProgress::ContinueWalk(
                    walk.progress, read,
                    [&]
                    {
                        Steering::WalkGoesTo(botAI, target);
                        if (!MoveCounted(bot->GetMapId(), order.x, order.y, order.z, MeshMove::Kind::Other, order.type,
                                         order.lastStep))
                            return false;
                        // AT61b: the walk's choice judges on to the walk's own end (an approach's way's end)
                        Steering::NoteWalkEnd(botAI, order.x, order.y, order.endX, order.endY, order.endZ, target);
                        WalkWatch::Ordered(walk.watch, botAI);
                        return true;
                    },
                    [](char const*) {});
                walk.ordered = moved && walk.progress.HasMotion();
                if (moved)
                    walk.beyond = order.beyond;
                walk.local = walk.local || walk.ordered;
                if (!walk.ordered)
                    ++walk.moveSeq;  // not taken: judged again at the next tick
            }
            return Answer::Going;
        }
        case Step::Trip:
            if (facts.tripHeld)
            {
                // One stepper, the follower's action: an executor that runs ahead of it hands it the tick
                walk.spent = NewRpgTravelAction(botAI).StepHeld();
                return Answer::Going;
            }
            // No second trip to a place a trip arrived at (GoToRules.h): its Stuck row and the record's entry
            if (decision.answer == Answer::Failed)
                return failed(decision.word, decision.outcome, true);
            if (decision.askTrip)
            {
                // Another holder's trip is held: an end with its word and no wait (GoToRules.h AfterBegin). No Stuck
                // row and no refusal of the place, which is not at fault
                ::GoTo::Decision const begun =
                    ::GoTo::AfterBegin(decision, walk.state, RpgStatus::BeginTrip(botAI, place));
                if (begun.answer == Answer::Failed)
                    return FailGoTo(walk, endsStatus, begun.word, begun.outcome);
            }
            return Answer::Going;
    }
    return Answer::Going;
}

NewRpgBaseAction::TaxiStart NewRpgBaseAction::TaxiWalk(WorldPosition const& to, float reach)
{
    return Away(to, reach).value_or(true) ? TaxiStart::Moving : TaxiStart::Stalled;
}

std::optional<bool> NewRpgBaseAction::Away(WorldPosition const& place, float reach, ::GoTo::Answer* answer,
                                           bool endsStatus, bool* stalled)
{
    ::GoTo::Answer const walked = GoTo(place, reach, endsStatus, stalled);
    if (answer)
        *answer = walked;
    if (walked == ::GoTo::Answer::There)
        return std::nullopt;
    return goTo->spent;
}
