/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_BOTTRAVEL_H
#define _PLAYERBOT_BOTTRAVEL_H

#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "BlockedWayRules.h"
#include "Define.h"
#include "FailedAttemptRules.h"
#include "FollowRules.h"
#include "GroundRules.h"
#include "HeldTrip.h"
#include "MeshMoveRules.h"
#include "NewRpgInfo.h"
#include "ObjectGuid.h"
#include "StatusEndRules.h"
#include "TravelLegTypes.h"
#include "TravelLifecycleTypes.h"
#include "TravelProgressState.h"
#include "WorldTravelRules.h"

class LootObjectStack;
class Player;
class PlayerbotAI;
class Transport;
struct Position;
struct TravelTraceIdentity;  // BotTravelInternal.h

// The bot's travel block (CS5 design 4.1): the passenger check's cadence, a test's aboard placement, the loot
// interaction travel waits on, the route request ids, the held trip (WT64f) and the travel trace. Made by
// PlayerbotAI's constructors, never null (PlayerbotAI::GetTravel); bodies in BotTravel.cpp
class BotTravel
{
public:
    enum class MountPath : uint8
    {
        None,
        Timer
    };

    BotTravel(PlayerbotAI* botAI, Player* bot);
    BotTravel(BotTravel const&) = delete;
    BotTravel& operator=(BotTravel const&) = delete;

    // A follower at its master's vessel (WT70d): boards or leaves by the stored rows of the stop the vessel stands at.
    // None: nothing to do; Walk: the follow action walks to walkTo (a boarding row's dock point)
    TravelLegs::FollowAct FollowAboard(Position& walkTo);
    TravelLegs::FollowCrossing& FollowState() { return followCrossing; }
    TravelLegs::FollowCrossing const& FollowState() const { return followCrossing; }
    // The bot's step onto or off a vessel under way, whoever began it; its owner gives it up
    TravelLegs::VesselStep& StepInHand() { return vesselStep; }
    TravelLegs::VesselStep const& StepInHand() const { return vesselStep; }
    void DiscardStep(TravelLegs::CrossFor owner);
    // An owner's business ends: a step that has begun is finished without it (TravelLegs::LeaveStep; PreGate)
    void LeaveStep(TravelLegs::CrossFor owner);
    // A step onto or off a vessel is under way: the bot's turn waits for its end (TravelLegs::StepRuns)
    bool StepHoldsTurn() const;
    // Whose steps a get-off's are: the held trip's, or those of the get-off without a trip (VesselOff)
    TravelLegs::CrossFor OwnerOf(HeldTrip const& data) const
    {
        return &data == &vesselOff ? TravelLegs::CrossFor::GetOff : TravelLegs::CrossFor::Trip;
    }
    // The follow code's memory (pathing PA170, FollowRules.h): its near search's cadence
    FollowFar::Memo& FollowMemo() { return followMemo; }
    bool HasLootInteraction() const { return activeLootInteraction != nullptr; }
    uint32 CompletedLootInteractions() const { return completedLootInteractions; }
    bool LootInteractionExpired() const;
    bool ConsumeLootExpiry();
    void CancelLootInteraction(std::string_view reason);
    void TraceTravelInteraction(std::string_view event, std::string_view detail, ObjectGuid loot = ObjectGuid::Empty,
                                uint32 interaction = 0, std::string_view path = "none", float yards = 0.0f,
                                std::optional<std::pair<uint32, uint32>> leg = std::nullopt);
    TravelProgress::Motion ReadTravelWalk(bool checkPosition = false) const;
    void TraceTravelMount(MountPath path, char const* veto);

    // The held trip (WT64f): begun with its holder's status, ended before it (RpgStatusCore); null: none. O(1)
    HeldTrip* Trip() { return hold.Held(); }
    HeldTrip const* Trip() const { return hold.Held(); }
    // The get-off of a bot aboard a vessel with no trip (PA39b, NewRpgInternal::VesselLeaveStep): its trip without
    // legs, and its debug trace's last step (pa39b_step: when, and the state it showed)
    struct VesselOffTrace
    {
        uint32 stepMs = 0;
        uint32 key = 0;
    };
    HeldTrip& VesselOff() { return vesselOff; }
    HeldTrip const& VesselOff() const { return vesselOff; }
    VesselOffTrace& VesselOffTraced() { return vesselOffTrace; }
    // DeckMove's refusal trace (G414, debug log only): when it last wrote one, 0 never
    uint32& DeckRefusalTracedMs() { return deckRefusalTracedMs; }
    // PA76 (G414): the bound of a rider that cannot get off (TravelLegs::StrandedStep), across trips
    TravelLegs::Stranded& StrandedRider() { return strandedRider; }
    uint32 TripHolder() const { return hold.Holder(); }
    // The held trip is a ghost's (RpgStatus::BeginGhostTrip): the dead engine steps it, and the dead's own walk and
    // reclaim yield to it. O(1)
    bool HoldsGhostTrip() const { return Trip() && TripHolder() == StatusEnd::GHOST_HOLDER; }
    // UpdateAI's travel hook ahead of the AI's delays: passenger check, aboard placement, pending dismount, loot
    // interaction and trip progress, mount trace
    void PreGate(uint32 maintenanceMs, HeldTrip* travel, std::optional<TravelTraceIdentity> const& traceTravel);

    // A test placed the bot on a transport's deck (`route aboard`): the passenger check probes that vessel (guid) every
    // pass until it rides it (`Aboard placed`) or the deadline passes (`Aboard failed`)
    void BeginAboard(uint32 entry, uint64 guid);
    // UpdateAI's asks: a passenger recheck at the next pass, the mount trace's end, the loot cast check's interaction
    void RequestRecheck() { passengerCadence.Revalidate = true; }
    void ForgetMountTrace();
    LootObjectStack* ActiveLootInteraction() const { return activeLootInteraction; }
    void LogPreGateMisses(uint32 work) const;

    // One move the bot ordered (WT71; MeshMoveRules.h): kind, PathType bits. PreGate flushes once per
    // MeshMove::MISS_INTERVAL_MS
    void NoteMeshMove(MeshMove::Kind kind, uint32 pathType);
    // The MeshMiss rows of the moves counted so far, written now (PreGate's flush; `route flush`)
    void FlushMeshMoves(uint32 nowMs);
    // The check interval travel sets out of combat (GetReactDelay): a transport leg's scan, the loot's pace
    std::optional<uint32> PaceMs() const;

    // The next route request id (Snapshot::requestId): ids run on across trips and resets (no old answer passes Judge)
    uint32 NextRouteRequest() { return ++routeRequests; }
    // The record of failed attempts (WT64c): memory only, a reset keeps it (StatusEnd::ResetOf); GoTo reads
    // it, the route request and planner a copy (LiveEntries)
    FailedAttempts::Record const& Failures() const { return failures; }
    void ResetFailures(StatusEnd::ResetEffect effect)
    {
        StatusEnd::ApplyReset(effect, failures);
        StatusEnd::ApplyReset(effect, blocked);
    }
    // AV5a: what shut a walk's way, noted by the trip at the walk's give-up; read by the route request and the way
    // round
    void NoteBlocked(std::vector<BlockedWay::Spot> const& spots);
    // Awareness-6 AY4: the notes are first set right by what the bot sees now (BlockedWay::Seen)
    std::vector<BlockedWay::Spot> BlockedSpots();
    // A rescue moved the bot off a spot no route started at (pathing-2 PB13b)
    void ForgetStart(WorldTravel::SightPoint const& spot) { FailedAttempts::ForgetStart(failures, spot); }
    // The last jump an off-mesh recovery ordered (jump-movement JM12a); a trip asks no route while it runs
    WorldTravel::RescueJump& LastRescueJump() { return rescueJump; }
    bool RescueJumpRuns() const;
    // Its one writer, at the typed end of a leg, a trip or GoTo's local piece: the cause word's row picks the entry;
    // a stuck book cause on a graph link of a bot on the mesh also goes to the book. How the entry took it; none for a
    // word that writes nothing
    std::optional<FailedAttempts::Noted> NoteFailure(std::string_view word, FailedAttempts::Failure const& failure,
                                                     uint32 tripId);
    // Planner-8 PQ14: every way out of the spot is refused until opensMs (FailedAttempts::NoteShutIn). True: a new
    // entry
    bool NoteShutIn(WorldTravel::SightPoint const& spot, uint32 opensMs);
    // The ground bound's memory (pathing PA31, GroundRules.h): its way down under way, its last floor read and its
    // last `none` spot
    Ground::Memo& GroundMemo() { return ground; }
    // The last target whose fight approach or line-of-sight search the search bound ended and the core told
    // (PathGenerator::SetCaller, pathing PA158): the bot asks again each tick, the row is told once per target
    ObjectGuid& BoundToldTarget() { return boundToldTarget; }

private:
    bool FreedFromStep() const;
    void FinishLeftStep(bool departed);
    BlockedWay::Sight SightOf(BlockedWay::Spot const& spot);
    friend class LootObjectStack;  // the one writer of activeLootInteraction and completedLootInteractions
    friend struct RpgStatusCore;   // the one that begins and ends the held trip

    PlayerbotAI* const botAI;
    Player* const bot;
    LootObjectStack* activeLootInteraction = nullptr;
    uint32 completedLootInteractions = 0;
    MountPath tracedMount = MountPath::None;
    uint32 tracedMountAt = 0;
    TravelLifecycle::Cadence passengerCadence;
    uint32 aboardEntry = 0;                     // BeginAboard's transport; 0 = none pending
    uint64 aboardGuid = 0;                      // that transport's guid (the passenger check's boarding intent)
    uint32 aboardSinceMs = 0;                   // getMSTime() of the placement
    uint32 routeRequests = 0;                   // the bot's route request ids, across trips
    MeshMove::Counters meshMoves;               // the moves ordered and not carried by the navmesh since the last flush
    TravelLegs::FollowCrossing followCrossing;  // a follower's crossing at its master's vessel (FollowAboard)
    FollowFar::Memo followMemo;                 // the follow code's memory (FollowMemo)
    TravelLegs::VesselStep vesselStep;          // StepInHand, judged by the passenger check
    StatusEnd::TripHold<HeldTrip> hold;         // the held trip, its holder and its last end
    HeldTrip vesselOff;                         // the trip-less get-off (VesselOff)
    VesselOffTrace vesselOffTrace;              // its debug trace (VesselOffTraced)
    uint32 deckRefusalTracedMs = 0;             // DeckMove's refusal trace (DeckRefusalTracedMs)
    TravelLegs::Stranded strandedRider;         // StrandedRider
    WorldTravel::RescueJump rescueJump;
    FailedAttempts::Record failures;  // the record of failed attempts (NoteFailure)
    BlockedWay::Notes blocked;        // NoteBlocked
    Ground::Memo ground;              // the ground bound's memory (GroundMemo)
    ObjectGuid boundToldTarget;       // BoundToldTarget
};

#endif
