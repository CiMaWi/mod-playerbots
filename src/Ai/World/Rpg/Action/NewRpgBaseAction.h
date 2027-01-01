/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_NEWRPGBASEACTION_H
#define PLAYERBOTS_NEWRPGBASEACTION_H

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "GoToRules.h"
#include "LastMovementValue.h"
#include "MovementActions.h"
#include "NewRpgInfo.h"
#include "NewRpgStrategy.h"
#include "Object.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "PlayerbotAI.h"
#include "QuestDef.h"
#include "TravelMgr.h"
#include "TravelProgressState.h"
#include "WalkWatch.h"

namespace SightFloor
{
struct Floor;  // RpgSightFloor.h
}  // namespace SightFloor

namespace WorldTravel
{
enum class StuckCause : uint8_t;       // WorldTravelRules.h
enum class OffMeshRecovery : uint8_t;  // WorldTravelRules.h
}  // namespace WorldTravel

namespace Ground
{
enum class Origin : std::uint8_t;
}

namespace TravelLegs
{
struct RescueMove;  // TravelLegTypes.h
}

/// A base (composition) class for all new rpg actions
/// All functions that may be shared by multiple actions should be declared here
/// And we should make all actions composable instead of inheritable
class NewRpgBaseAction : public MovementAction
{
public:
    NewRpgBaseAction(PlayerbotAI* botAI, std::string name) : MovementAction(botAI, name) {}

    // A bot gets to ground before it plans (pathing PA31, GroundRules.h): in the air it flies down on its flying mount
    // or falls without one, on the flyer just above the floor it lands; on its floor off the mesh it makes no move.
    // Each use is one `grounded` trip decision row (ref tripId). True: it moves the bot down or waits for its landing,
    // and the caller neither picks nor asks for a route this tick. O(1): flags, then at most one floor read and one
    // navmesh query per second (a trip's end always reads)
    bool GetToGround(Ground::Origin origin, uint32 tripId = 0);

    // Dungeons WD28: every quest the bot holds complete handed in at the ender within its reach, by the giver visit's
    // own turn-in (HandInQuest); the count handed in. For a driver outside the rpg actions (mod-dungeon-clear's run):
    // the bot's own rpg action carries the rule
    static uint32 HandInAt(PlayerbotAI* botAI, ObjectGuid guid);

protected:
    /* MOVEMENT RELATED */
    // A status's walk to its place (WT64b; GoToRules.h, NewRpgGoTo.cpp): There (within reach: do the work; also the
    // tick its trip arrived), Going (a local piece the mesh carries is ordered, or the status's trip is asked for or
    // under way) or Failed (a typed end, read here: its Stuck row is written and the status has ended with the cause
    // word's outcome). O(1) but one path query when the place or the bot's move changed. The route follower's legs
    // have their own judged walk (NewRpgTravelAction::MoveFarTo), which no status can call
    // stalled, when given: the caller acts on a walk its record gave up (WalkRules.h: 30 s, the held trip's 90 s, or
    // two still orders): it is set, the status goes on, and the local piece's give-up marks nothing (no Stuck row, no
    // place refused). A held trip goes on too, unless the caller ends the status or the trip
    ::GoTo::Answer GoTo(WorldPosition const& place, float reach, bool endsStatus = true, bool* stalled = nullptr);
    // GoTo for an executor, one line per site: nothing when the bot is there, else what Execute returns this tick
    // (false: the held trip's follower did nothing this tick, so the lower actions run as under travel's own status).
    // answer, when given: GoTo's own, for a caller that ends its work on a failed walk
    std::optional<bool> Away(WorldPosition const& place, float reach, ::GoTo::Answer* answer = nullptr,
                             bool endsStatus = true, bool* stalled = nullptr);
    // The word of the last way that Failed (a literal), for a caller whose status goes on; null: none, or no word
    char const* LostWayWord() const { return goTo ? goTo->lost : nullptr; }
    // go_grind's and go_camp's reach: inside the 10 yd at which the status update takes them as arrived
    static constexpr float PLACE_REACH_YARDS = 8.0f;
    // The mover gives dest up: the Stuck row (ClassifyGiveUp) and, off the mesh, the recovery; quiet (OffMesh, no row
    // and no recovery) at a live off_mesh spot of the record. The cause; the typed end writes the record
    WorldTravel::StuckCause GiveUpWalk(WorldPosition const& dest);
    // The Stuck event of a give-up (cause, status, bot and destination): its classified cause
    WorldTravel::StuckCause ClassifyGiveUp(WorldPosition const& dest);
    // The bot on the ground stands where no walkable poly is near (NavMeshSnap); false when the mesh cannot tell
    bool BotOffMesh();
    // The bot stands still on ground of the map itself: no vessel, lift or other object under it, no fall, no water
    bool StandsOnSolidGround();
    // An off-mesh bot's way back onto the mesh (WorldTravel::OffMeshNext): a jump onto the nearest floor that joins the
    // graph (else onto the nearest), else hearth, else an unseen short move there; which one it took. snapOnly (a
    // start's first refusal, pathing-2 PB.10): joined floor and no hearth. move: what the jump or the short move did
    WorldTravel::OffMeshRecovery RecoverOffMesh(bool snapOnly = false, TravelLegs::RescueMove* move = nullptr);
    // Sends the bot on one jump or run-off to a place near it, or off its perch onto the map's main floor beside it
    // (the core's near move); how far off it lands, none where no arc leads there
    std::optional<float> JumpsOffTo(float x, float y, float z);
    // Casts the hearthstone (UseHearthStone leaves the mount and form first). On a refusal `refusal` holds the
    // reason word (WorldTravel::HearthRefusalWord) and `castResult` the core's SpellCastResult for cast_failed
    bool CastHearth(char const*& refusal, float& castResult);
    // The last yards to an object (WT64g; PLAN 3.20 (8), sites 12-14): a vendor, a quest giver or ender, a trainer, a
    // banker. A stand point within `distance` of the object, toward the bot, is picked once per object (again when the
    // object moved beyond `distance` of where it was picked) and judged as GoTo judges a local piece, at any distance:
    // the carried path's end within `distance` of the object is ordered and watched by the one progress observer.
    // Else the approach ends no_path (GoToRules.h NOT_CARRIED: its Stuck row, the object's place refused for a while)
    // and asks no trip. There: within `distance`; Going: under way; Failed: a typed end, or the object is gone (no
    // row). endsStatus: a Failed also ends the status with the word's outcome (the object is the status's goal); else
    // the caller skips the object. quiet: a Failed writes no Stuck row and refuses no place (GoTo::MarksFailure; an
    // errand's sight step, whose failure its caller passes over)
    // avoid (questing-2 QS29): points the stand pick treats as occupied (where the object's use was refused for
    // sight); a list of another length than the last pick's picks the stand point again. stalled: as GoTo's
    ::GoTo::Answer Approach(ObjectGuid guid, float distance = INTERACTION_DISTANCE, bool endsStatus = false,
                            bool quiet = false, std::vector<std::array<float, 3>> const& avoid = {},
                            bool* stalled = nullptr);
    // The roams (WT64g, site 15): up to ROAM_SAMPLES points drawn, each judged (GoTo::RoamCarried); one the mesh does
    // not carry, in water or behind a wall is dropped and the next drawn. Counted as kind other: a roam adds no miss.
    // Off the mesh the bot takes RecoverOffMesh's way back first
    bool MoveRandomNear(float moveStep = 50.0f, MovementPriority priority = MovementPriority::MOVEMENT_NORMAL,
                        WorldObject* center = nullptr);
    static constexpr int ROAM_SAMPLES = 8;
    // What a roam sample is for. Spot: a place the caller names, on the bot's own floor (the core's slope check), the
    // step to it may be short. Wander: anywhere the mesh leads, GoTo::ROAM_STEP_YARDS or more away
    enum class RoamKind : uint8
    {
        Spot,
        Wander
    };
    // One roam sample: valid coords, no water, a carried path (GoTo::RoamCarried), then the order
    bool OrderRoamSample(float x, float y, float z, MovementPriority priority, RoamKind kind = RoamKind::Spot);
    bool ForceToWait(uint32 duration, MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);

    /* QUEST RELATED CHECK */
    bool InteractWithNpcOrGameObjectForQuest(ObjectGuid guid);
    bool IsWithinInteractionDist(Object* object);
    uint32 BestRewardIndex(Quest const* quest);
    // questing WQ43: room before a hand-in; true when the quest's reward fits now
    bool MakeRoomForHandIn(Quest const* quest);

    /* QUEST RELATED ACTION */
    bool SearchQuestGiverAndAcceptOrReward();
    // Questing-coverage (`ender_by_script`, `giver_by_script`): no giver in reach offers anything, but one of the
    // bot's quests ends at, or is given by, a person that an item in its bags or an object near it calls. True: the bot
    // walks to the object, or stands and waits for the person, whom the giver search finds then (NewRpgQuestCall.cpp)
    bool CallQuestPerson();
    // Whether the bot called somebody within the last minute: a rider lands and a fight ends before the bot can reach
    // the person
    bool AwaitsCalled() const;
    // QT38 review: whether the giver search's approach waits on a trip, its own (a stand only reached far round) or the
    // status's (pathing PA188), neither of which a held trip can walk off; and the skip of that giver as a failed
    // approach's: its walk dropped, the giver value read again
    bool GiverApproachByTrip() const
    {
        return approachWalk && (approachWalk->byTrip || !approachWalk->awaited.IsEmpty());
    }
    void SkipApproachedGiver();
    // Awareness-6 AY5: whether the approach to this giver gave up at a creature (WalkWatch::ReadBlocked), true once;
    // the creatures go to the travel's record. Another walk's give-up is left for its caller
    bool TakeGiverGiveUp(ObjectGuid guid);
    // The giver search skipped the order's own ender for that: the order's step of the same check ends it `danger`
    bool enderShut{false};
    // Planner PN48 fix: the same for the approach to this object (the order's held target), its own trip or the
    // status's
    bool ApproachByTrip(ObjectGuid guid) const
    {
        return approachWalk &&
               ((approachWalk->byTrip && approachWalk->object == guid) || approachWalk->awaited == guid);
    }
    bool AcceptQuest(Quest const* quest, ObjectGuid guid);
    // Questing-4 QU25 (QU.10): the held quest dropped and taken again at the giver in one call (the start of a beaten
    // giver's event); true when it is back in the log
    bool RestartQuest(Quest const* quest, ObjectGuid giver);
    // Why the game would refuse that take, a word for the trace; null when it would not
    char const* RestartRefusal(Quest const* quest, ObjectGuid giver);
    bool TurnInQuest(Quest const* quest, ObjectGuid guid);
    // A complete quest handed in at the giver beside the bot: room first (MakeRoomForHandIn), the reward by
    // BestRewardIndex, the rows; true when rewarded
    bool HandInQuest(Quest const* quest, ObjectGuid guid);
    bool OrganizeQuestLog();

protected:
    static WorldPosition SelectRandomGrindPos(Player* bot);
    static WorldPosition SelectRandomCampPos(Player* bot);
    bool SelectRandomFlightTaxiNode(uint32& flightMasterEntry, WorldPosition& flightMasterPos,
                                    std::vector<uint32>& path);
    // reason: the rpg_status row's reason word for a started pick ("weights", or a planner bot's fallback word); ref:
    // the row's ref (a fallback's note, Planner::IdleStep)
    bool RandomChangeStatus(std::vector<NewRpgStatus> candidateStatus, char const* reason = "weights", uint32 ref = 0);
    bool CheckRpgStatusAvailable(NewRpgStatus status);
    // What wander npc may walk to now, asked by its start and by the pick's test (QS31): of the quest giver found and
    // of the NPCs in view, those still in the world that the record of failed attempts offers
    GuidVector OfferedNpcGiver();
    GuidVector OfferedNpcTargets();

    /* FLIGHTS (the random flight status and RPG_TRAVEL's flight legs) */
    enum class TaxiStart : uint8
    {
        Moving,        // walking to the flight master
        Stalled,       // the walk did not move this tick
        NoMaster,      // no living flight master of that entry near masterPos
        Undiscovered,  // a persistent bot does not know the path's nodes
        Refused,       // Player::ActivateTaxiPathTo refused (fare, node not usable)
        Started        // the taxi is taken and the fare paid
    };
    // Walks to the flight master, learns its node as a player does there, and takes the taxi along nodes. approach:
    // the caller's walk to a spot, Moving or Stalled: the follower's leg walk; none, a status's GoTo (TaxiWalk) into
    // the search reach of the master's spawn, then its approach to the master's stand point (pathing PA47)
    using TaxiApproach = std::function<TaxiStart(WorldPosition const&)>;
    TaxiStart StartTaxi(uint32 masterEntry, WorldPosition const& masterPos, std::vector<uint32> const& nodes,
                        TaxiApproach const& approach = {});
    // A status's walk to its flight master by GoTo: a failed end has ended the status there, and the tick is spent
    TaxiStart TaxiWalk(WorldPosition const& to, float reach);
    // While in flight: a flight whose next node lies on another map continues there
    void ContinueCrossMapTaxi();

protected:
    /* FOR MOVE FAR */
    const float pathFinderDis = 70.0f;

    // What the approach walk is doing, for a caller's trace row (planner-3 PV4): read only
    struct ApproachView
    {
        bool byTrip = false;
        ObjectGuid object;
        ObjectGuid awaited;
    };
    ApproachView ApproachState() const
    {
        return approachWalk ? ApproachView{approachWalk->byTrip, approachWalk->object, approachWalk->awaited}
                            : ApproachView{};
    }
    // Whether this executor's own walk, its GoTo or its approach, found no way round a creature: true once, `shut` gets
    // the creatures. `target`: the creature the status works on, whose attack orders are its walk too. Asked before the
    // walk is ordered again; without that GoTo ends the status `danger`
    bool WalkBlocked(ObjectGuid target, std::vector<BlockedWay::Spot>* shut = nullptr);
    // The local piece's typed end at a place in the record of failed attempts
    void NoteLocalFailure(char const* word, WorldPosition const& place);
    // Planner-3 PV5: the approach walk dropped, as SkipApproachedGiver does for a skipped giver
    void DropApproach() { approachWalk.reset(); }
    // A new walk begins: the count of the one before is over, also to the same target or place
    void DropApproachWatch()
    {
        if (approachWalk)
            WalkWatch::Drop(approachWalk->watch);
    }
    void DropPlaceWatch()
    {
        if (goTo)
            WalkWatch::Drop(goTo->watch);
    }
    // How long the walk to the approach's object has got no nearer: its own record's count, or its trip's
    uint32 ApproachClockMs() const;

private:
    // GoTo's memory of this executor, fresh with each status: the rules' state, the local piece's owned move, its
    // record (30 s, two strikes) and its move stamp
    struct GoToWalk
    {
        ::GoTo::State state;
        TravelProgress::State progress;
        WalkWatch::Watch watch;
        float beyond{0.0f};  // the yards from the last order's end to the walk's goal (WalkWatch::Walk)
        ::GoTo::Place place;
        uint32 status{0};
        uint32 statusStart{0};
        uint32 moveSeq{0};          // the move stamp: counts the ends of the local orders given
        uint32 lastMs{0};           // the last tick the local piece was served
        bool ordered{false};        // a local order is under way
        bool local{false};          // a local piece was ordered and its end is not seen yet (walkflush)
        bool spent{false};          // Away's answer for the last tick
        char const* lost{nullptr};  // the word of the last Failed (a literal), kept over its reset
        ObjectGuid object;          // an approach's object, the place its region was searched at and the search's end
        WorldPosition anchor;
        WorldPosition point;
        float reach{0.0f};       // the reach the region was asked for (GoTo::RepickStand)
        std::size_t avoided{0};  // the avoid list's length at the pick (QS29)
        // The region search's way (PA.40), the judge's first answer while the bot still stands at its start: one
        // search, not a second one to its end
        std::optional<TravelWalk::StepAnswer> searched;
        std::array<float, 3> searchedFrom{};
        char const* diveWord{nullptr};  // the last judge was refused in the water: the word (TravelWalk::DiveWord)
        float bound{0.0f};              // the region search's bound, the approach's one (GoTo::JudgeBound)
        bool byTrip{false};  // the region's way is far round (GoTo::ApproachBound): a trip to the target first
        ObjectGuid tripped;  // the object whose trip has arrived: no second one (StandRules::TripFirst)
        ObjectGuid awaited;  // no way to it yet: the status's trip under way leads there (GoTo::AwaitsTrip)
        // The approach's sighted floor (pathing PA207, SightFloor::Build), built once per re-pick: its seen points are
        // the region's ends, and a blind arrival's ask again uses them less those round where the bot stands
        std::shared_ptr<SightFloor::Floor> sighted;
        bool bySight{false};  // the ends were seen points: the arrival asks sight (StandRules::BySight)
        bool fire{false};     // the target is a cooking fire: never used without sight (StandRules::FIRE_FOCUS)
        // the object none of whose seeing floor could be walked to (StandRules::FallsBack, pathing PA208b): its asks
        // go without sight until the approach ends
        ObjectGuid unsighted;
        bool askAgain{false};   // a blind arrival: the next tick asks the region again from where the bot stands
        ObjectGuid askedAgain;  // the object whose blind arrival asked again: no second one (StandRules::AfterArrival)
        float draw{0.0f};       // the re-pick's ring draw, which the ask again keeps
        float lift{0.0f};       // the object's lift (NavMeshSnap::ObjectLift), for the arrival's ray
        // The last There the arrival granted on this end: the bot's and the object's place then
        // (StandRules::StillThere)
        bool there{false};
        std::array<float, 3> thereAt{};
        std::array<float, 3> thereObject{};
    };
    std::unique_ptr<GoToWalk> goTo;
    std::unique_ptr<GoToWalk> approachWalk;  // apart from goTo: a status walks to its place and approaches in turn
    // GoTo's and Approach's one walk: place, the reach's centre; target, where the path is asked to (a stand point);
    // trips, a GoTo (else an approach); endsStatus, a Failed ends the status; quiet, a Failed writes no marks;
    // stalled, the caller's word for a walk given up (GoTo)
    ::GoTo::Answer JudgedWalk(GoToWalk& walk, WorldPosition const& place, WorldPosition const& target, float reach,
                              bool trips, bool endsStatus, bool quiet, bool* stalled);
    void FreshWalk(GoToWalk& walk);
    ::GoTo::Answer FailGoTo(GoToWalk& walk, bool endsStatus, char const* word, StatusEnd::Outcome fallback);

protected:
    /* FOR QUEST GIVER */
    // Time on one giver, walking and interacting, after which it is skipped until the next IDLE.
    // A pause longer than QuestExec::GIVER_HELD_MS (combat, eating) starts the timer over; a stretch in which the bot
    // opened loot adds nothing (QuestExec::GiverSpent).
    const uint32 questGiverGiveUpTime = 60 * IN_MILLISECONDS;
    static constexpr uint32 GOAL_GIVER_ASK_MS = 2 * IN_MILLISECONDS;
};

#endif
