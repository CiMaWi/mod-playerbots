/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_MOVEMENTACTIONS_H
#define PLAYERBOTS_MOVEMENTACTIONS_H

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

#include "Action.h"
#include "DiveRules.h"
#include "LastMovementValue.h"
#include "MeshMoveRules.h"
#include "MoveToLootRules.h"
#include "PlayerbotAIConfig.h"
#include "SearchBound.h"
#include "SteeringRaw.h"
#include "WalkWatch.h"

class PathGenerator;
class Player;
class PlayerbotAI;
class Unit;
class WorldObject;

struct Position;

namespace Steering
{
enum class FightRow : std::uint8_t;
}

#define ANGLE_45_DEG (static_cast<float>(M_PI) / 4.f)
#define ANGLE_90_DEG M_PI_2
#define ANGLE_120_DEG (2.f * static_cast<float>(M_PI) / 3.f)

class MovementAction : public Action
{
public:
    MovementAction(PlayerbotAI* botAI, std::string const name);

    // FP2: the last Execute only switched a row of the fight source on: the layer moves the bot, the engine asks this
    // action's multipliers about the row while it stays on, and its pass goes on to casts and attacks
    bool Granted() const { return granted; }
    Steering::FightRow GrantedRow() const { return grantedRow; }
    // Whether an Execute now would only do that, as far as it can be told before: false for a move of its own
    virtual bool MayGrant() { return false; }
    // What this action's walks are to a stance (positioning INTERFACE.md §1.8): an order ends it. A walk of the AI's
    // own for the fight says Own; one nobody thought of gets through as an order, and the stance's `end order` row
    // names it
    virtual Steering::Raw WalkKind() const { return Steering::Raw::Order; }

protected:
    // FP2: in a fight, switches the row on (anchor 0 keeps the reach's) instead of a move; nothing outside a fight and
    // where the layer orders nothing (Steering's cannot-order facts), and the caller moves as before. Else the action's
    // answer (AX16): false when the last step moved nothing for the row and no path to its point begins
    std::optional<bool> GrantFightRow(Steering::FightRow row, std::uint64_t anchorId);
    // AX16: a path to a point that satisfies the place or the back row
    bool PathForFightRow(Steering::FightRow row);
    // The layer runs the bot's fight and can order it
    bool FightLayerOrders() const;
    bool granted = false;
    Steering::FightRow grantedRow{};
    // CF.326: why the last ReachCombatTo, MoveToLOS or MoveTo gave no move (the heal reach's casttrace row reads it)
    enum class Refusal : std::uint8_t
    {
        None,
        Map,         // the target is on another map
        CannotMove,  // PlayerbotAI::CanMove says no
        Sees,        // ReachCombatTo: in reach and the layer's sight memo sees the target
        Range,       // ReachCombatTo: the target is over the search bound's range (SearchBound.h)
        Mesh,        // the path's type (refusalDetail) is not one the call walks
        NoLos,       // MoveToLOS: no point of the path (refusalDetail: their count) sees the target
        Refused,     // MoveTo: the steering layer holds the bot's raw moves back
        Duplicate,   // MoveTo: the last move's point again
        Waiting,     // MoveTo: the last move of this priority or above still runs
        Passenger,   // MoveTo: a vehicle seat that does not steer
        NoHeight,    // MoveTo: no ground at the point has a way (lastSearch)
        Here,        // MoveTo: the bot stands at the point
        DiveBlocked  // MoveTo: the bot or the point is under water, and no way leads there
    };
    Refusal refusal = Refusal::None;
    // The last MoveTo found no way to its point, on the ground or through water
    bool FoundNoWay() const { return refusal == Refusal::NoHeight || refusal == Refusal::DiveBlocked; }
    std::size_t refusalDetail = 0;
    bool tooDeep = false;        // ReachCombatTo's Mesh: no way there under water fits into the bot's breath
    uint32 refusalPathType = 0;  // NoLos: the path's type
    float refusalYards = 0.0f;   // NoLos: the path's last point to the target (yd)
    bool JumpTo(uint32 mapId, float x, float y, float z, MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);
    bool MoveNear(uint32 mapId, float x, float y, float z, float distance = sPlayerbotAIConfig.ContactDistance,
                  MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);
    bool MoveToLOS(WorldObject* target, bool ranged = false);
    bool MoveTo(uint32 mapId, float x, float y, float z, bool idle = false, bool react = false,
                bool normal_only = false, bool exact_waypoint = false,
                MovementPriority priority = MovementPriority::MOVEMENT_NORMAL, bool lessDelay = false,
                bool backwards = false);
    // PB15a: MoveTo that hands back the path it searched for the order (left empty where it searched none)
    bool MoveKeepingPath(uint32 mapId, float x, float y, float z, Movement::PointsArray& path);
    // MoveTo of a point the caller's own path found (exact_waypoint, no search of its own), the move counted on that
    // path's answer when it is ordered (WT71, BotTravel::NoteMeshMove; lastStep is for the trace line of a miss)
    bool MoveCounted(uint32 mapId, float x, float y, float z, MeshMove::Kind kind, uint32 pathType, float lastStep,
                     MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);
    bool MoveCounted(uint32 mapId, float x, float y, float z, MeshMove::Kind kind, PathGenerator const& path,
                     MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);
    bool MoveTo(WorldObject* target, float distance = 0.0f,
                MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);
    // tries: the failed MoveTo calls (each a path search) before it gives up; points out of sight cost none
    bool MoveNear(WorldObject* target, float distance = sPlayerbotAIConfig.ContactDistance,
                  MovementPriority priority = MovementPriority::MOVEMENT_NORMAL,
                  uint32 tries = std::numeric_limits<uint32>::max());
    // A flyer's straight line to a point (a fly leg, its descent): MoveTo's order without a search of the mesh
    bool FlyTo(uint32 mapId, float x, float y, float z);
    float GetFollowAngle();
    bool Follow(Unit* target, float distance = sPlayerbotAIConfig.FollowDistance);
    bool Follow(Unit* target, float distance, float angle);
    bool ChaseTo(WorldObject* obj, float distance = 0.0f);
    bool ReachCombatTo(Unit* target, float distance = 0.0f);
    // One path search, the one ReachCombatTo makes and with its test: whether the approach to the target finds a way.
    // True also where the bot itself stands off the floor (NoWay::HasWay)
    bool FindsFightWay(Unit* target);
    float MoveDelay(float distance, bool backwards = false);
    void WaitForReach(float distance);
    void SetNextMovementDelay(float delayMillis);
    bool IsMovingAllowed(WorldObject* target);
    bool IsDuplicateMove(float x, float y, float z);
    // Whether the last walk is still under way, or a wait lasts: for an action that orders nothing until then
    bool IsWaitingForLastMove(MovementPriority priority);
    // Whether a move to another place would be refused now: a walk of the same priority holds it back for
    // MaxWaitForMove at the most
    bool LaunchWaits(MovementPriority priority);
    bool IsMovingAllowed();
    void ClearIdleState();
    void UpdateMovementState();
    bool MoveAway(Unit* target, float distance = sPlayerbotAIConfig.FleeDistance, bool backwards = false);
    bool MoveFromGroup(float distance);
    bool Move(float angle, float distance);
    bool GetRandomPointInCone(Position const& origin, float orientation, float halfArc, float minDistance,
                              float maxDistance, Position& out, float maxBelow = 3.0f, float maxAbove = 3.0f,
                              uint8 attempts = 8);
    bool MoveInside(uint32 mapId, float x, float y, float z, float distance = sPlayerbotAIConfig.FollowDistance,
                    MovementPriority priority = MovementPriority::MOVEMENT_NORMAL);
    void CreateWp(Player* wpOwner, float x, float y, float z, float o, uint32 entry, bool important = false);
    Position BestPositionForMeleeToFlee(Position pos, float radius);
    Position BestPositionForRangedToFlee(Position pos, float radius);
    bool FleePosition(Position pos, float radius, uint32 minInterval = 1000);
    void RecordFlee(Position const& pos, float radius, float angle);
    bool CheckLastFlee(float curAngle, std::list<FleeInfo>& infoList);

protected:
    struct CheckAngle
    {
        float angle;
        bool strict;
    };

private:
    // float SearchBestGroundZForPath(float x, float y, float z, bool generatePath, float range = 20.0f, bool
    // normal_only = false, float step = 8.0f);
    // How a move with the bot or its point under water goes on; way holds the way found through the water (WM7b)
    DiveRules::Course CourseThroughWater(float x, float y, float z, bool botUnder, bool pointUnder,
                                         std::optional<PathGenerator>& way);
    // Whether a search from here to the point was refused in the water a moment ago: it is not asked again now. bound:
    // the dearest way that search takes, 0 for any. The refusal's word (WaterWay::RefusalOf), nullptr for none
    char const* DiveRefusedLately(float x, float y, float z, float bound) const;
    // Keeps the search's refusal in the water, and writes its row; false: it was no such refusal
    bool KeepDiveRefusal(PathGenerator const& path, float x, float y, float z, float bound);
    // The shortest way to a ground at x, y near z: modified_z is that ground and best holds the way's search;
    // INVALID_HEIGHT when no ground has a way. Its searches take no way dearer than wayBound
    void SearchForBestPath(float x, float y, float z, float& modified_z, std::optional<PathGenerator>& best,
                           int maxSearchCount = 5, float step = 8.0f);
    // The kind a move counts as in MoveTo(Unit*) and MoveTo (WT71): MoveToLOS sets Combat around its own move
    MeshMove::Kind meshKind = MeshMove::Kind::Other;
    bool meshSkip = false;  // the caller counted this move itself: MoveTo does not count it again
    // The way a caller of MoveTo judged for this move, set around that call alone (ReachCombatTo, MoveCounted): the
    // move walks it to its end and nothing searches again. MoveTo's own search has a height probe that finds the lake
    // floor under a target on water (FP8)
    PathGenerator const* ownWay = nullptr;
    bool airLine = false;  // set around FlyTo's MoveTo alone
    // The unit the walk goes to, named in its order (ReachCombatTo, set around its moves): 0 for a walk to a place
    std::uint64_t walkTarget = 0;
    // PB15a: where set, MoveTo writes the path it searched for the order it gives (MoveKeepingPath)
    Movement::PointsArray* keptPath = nullptr;
    bool wasMovementRestricted = false;
    // way: a search the caller has at hand; walked as it is where it leads the bot from its place to the point
    void DoMovePoint(Unit* unit, float x, float y, float z, bool generatePath, bool backwards,
                     PathGenerator const* way = nullptr);
    void NoteWalk(Unit const& mover, uint32 mapId, float x, float y, float z, MovementPriority priority, uint32 leadMs);

protected:
    // Who SearchForBestPath's searches count for (SearchBound.h): an action of its own walk sets its word
    Acore::CornerPath::Caller pathCaller = Acore::CornerPath::Caller::MoveTo;
    // The dearest way (the search's cost in yards) MoveTo's own search takes, 0 for any: set around the calls it is for
    float wayBound = 0.0f;
    // MoveTo passes the walk under way of its own priority, no hold and no higher one: the walk after a moving target is
    // due for a new point (ReachCombatTo), or loot goes before a trip (MoveToLootAction). Set around those calls alone
    bool renewsWalk = false;
    // The yards the bot may swim under water in one breath, set around a MoveTo; none: by the breath it has
    std::optional<float> swimLimit;
    // How the last MoveTo's own search ended; empty when that call searched nothing
    struct SearchEnd
    {
        uint32 pathType = 0;     // of the way walked, or of the search to the point's own ground when none has a way
        bool nodeLimit = false;  // that search ended at the node limit
    };
    SearchEnd lastSearch;
};

class FleeAction : public MovementAction
{
public:
    FleeAction(PlayerbotAI* botAI) : MovementAction(botAI, "flee")
    {
    }

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;
    bool isUseful() override;
    bool MayGrant() override { return FightLayerOrders(); }
};

// The old raw path out of harmful ground, now an identity (CF.115): it moves nothing. The steering layer's danger
// rule moves the bot; the layer asks the combat engine's multipliers about this action while areas are near, and the
// encounter code's multipliers (dynamic_cast<AvoidAoeAction*>) answer for it.
class AvoidAoeAction : public MovementAction
{
public:
    AvoidAoeAction(PlayerbotAI* botAI) : MovementAction(botAI, "avoid aoe") {}

    bool isUseful() override { return false; }
    bool Execute(Event /*event*/) override { return false; }
};

class CombatFormationMoveAction : public MovementAction
{
public:
    CombatFormationMoveAction(PlayerbotAI* botAI, std::string name = "combat formation move", int moveInterval = 1000)
        : MovementAction(botAI, name), moveInterval(moveInterval)
    {
    }

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool isUseful() override;
    bool Execute(Event event) override;

protected:
    Position AverageGroupPos(float dis = sPlayerbotAIConfig.SightDistance, bool ranged = false, bool self = false);
    Player* NearestGroupMember(float dis = sPlayerbotAIConfig.SightDistance);
    float AverageGroupAngle(Unit* from, bool ranged = false, bool self = false);
    Position GetNearestPosition(std::vector<Position> const& positions);
    int lastMoveTimer = 0;
    int moveInterval;
};

class TankFaceAction : public CombatFormationMoveAction
{
public:
    TankFaceAction(PlayerbotAI* botAI) : CombatFormationMoveAction(botAI, "tank face") {}

    bool Execute(Event event) override;
    bool MayGrant() override { return FightLayerOrders(); }
};

class RearFlankAction : public MovementAction
{
    // 90 degree minimum angle prevents any frontal cleaves/breaths and avoids parry-hasting the current target.
    // 120 degree maximum angle leaves a 120 degree symmetrical cone at the tail end which is usually enough to avoid
    // tail swipes. Some dragons or mobs may have different danger zone angles, override if needed.
public:
    RearFlankAction(PlayerbotAI* botAI, float distance = 0.0f, float minAngle = ANGLE_90_DEG,
                    float maxAngle = ANGLE_120_DEG, std::string const& name = "rear flank")
        : MovementAction(botAI, name)
    {
        this->distance = distance;
        this->minAngle = minAngle;
        this->maxAngle = maxAngle;
    }

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    std::string const GetTargetName() override { return "current target"; };
    bool Execute(Event event) override;
    bool isUseful() override;

protected:
    float distance, minAngle, maxAngle;
};

class BossRearFlankAction : public RearFlankAction
{
public:
    BossRearFlankAction(PlayerbotAI* botAI, std::string bossName, float distance = 0.0f, float minAngle = ANGLE_90_DEG,
                        float maxAngle = ANGLE_120_DEG)
        : RearFlankAction(botAI, distance, minAngle, maxAngle, bossName + " rear flank"),
          bossName(std::move(bossName)) {}

    Unit* GetTarget() override;

protected:
    const std::string bossName;
};

class DisperseSetAction : public Action
{
public:
    DisperseSetAction(PlayerbotAI* botAI, std::string const name = "disperse set") : Action(botAI, name) {}

    bool Execute(Event event) override;
    float DEFAULT_DISPERSE_DISTANCE_RANGED = 5.0f;
    float DEFAULT_DISPERSE_DISTANCE_MELEE = 2.0f;
};

class MoveToLootAction : public MovementAction
{
public:
    MoveToLootAction(PlayerbotAI* botAI) : MovementAction(botAI, "move to loot")
    {
        pathCaller = Acore::CornerPath::Caller::Loot;
    }

    bool Execute(Event event) override;

private:
    // AV5b (AV.39): the walk to a loot target found no way round: that target is deferred (a chest left for the stay).
    // True once, and only for the walk this action ordered. PQ9: a walk to a chest or a node ends the same way when the
    // layer waits or attacked for it
    bool TakeGiveUp();

    // No walk to a loot target runs: its record and its target are forgotten
    void ForgetWalk();

    // The record of the walk to the loot target `lootGoal` (WalkRules.h)
    WalkWatch::Watch lootWatch;
    ObjectGuid lootGoal;
    // AV5b (AV.39): the target of this action's last ordered walk and the order's point, whose give-up is its own
    ObjectGuid walkLoot;
    Position walkPoint;
    uint32 walkMs{0};      // when the walk to that target was first ordered
    uint32 walkLaunch{0};  // of its last order (Steering::HearsBlocked)
};

class MoveOutOfEnemyContactAction : public MovementAction
{
public:
    MoveOutOfEnemyContactAction(PlayerbotAI* botAI) : MovementAction(botAI, "move out of enemy contact") {}

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;
    bool isUseful() override;
};

class SetFacingTargetAction : public Action
{
public:
    SetFacingTargetAction(PlayerbotAI* botAI) : Action(botAI, "set facing") {}

    bool Execute(Event event) override;
    bool isUseful() override;
    bool isPossible() override;
};

// Whether the bot can step behind `target` now (SetBehindRules.h): the trigger "can go behind target" and "set behind"
bool CanGoBehindTarget(Player* bot, Unit* target);

class SetBehindTargetAction : public CombatFormationMoveAction
{
public:
    SetBehindTargetAction(PlayerbotAI* botAI) : CombatFormationMoveAction(botAI, "set behind") {}

    bool Execute(Event event) override;
    bool MayGrant() override { return FightLayerOrders(); }
};

class MoveOutOfCollisionAction : public MovementAction
{
public:
    MoveOutOfCollisionAction(PlayerbotAI* botAI) : MovementAction(botAI, "move out of collision") {}

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;
    bool isUseful() override;
};

class MoveRandomAction : public MovementAction
{
public:
    MoveRandomAction(PlayerbotAI* botAI) : MovementAction(botAI, "move random") {}

    Steering::Raw WalkKind() const override { return Steering::Raw::Own; }
    bool Execute(Event event) override;
    bool isUseful() override;
};

class MoveInsideAction : public MovementAction
{
public:
    MoveInsideAction(PlayerbotAI* botAI, float x, float y, float distance = 5.0f) : MovementAction(botAI, "move inside")
    {
        this->x = x;
        this->y = y;
        this->distance = distance;
    }
    virtual bool Execute(Event event);

protected:
    float x, y, distance;
};

class RotateAroundTheCenterPointAction : public MovementAction
{
public:
    RotateAroundTheCenterPointAction(PlayerbotAI* botAI, std::string name, float center_x, float center_y,
                                     float radius = 40.0f, uint32 intervals = 16, bool clockwise = true,
                                     float start_angle = 0)
        : MovementAction(botAI, name)
    {
        this->center_x = center_x;
        this->center_y = center_y;
        this->radius = radius;
        this->intervals = intervals;
        this->clockwise = clockwise;
        this->call_counters = 0;
        for (uint32 i = 0; i < intervals; i++)
        {
            float angle = start_angle + 2 * M_PI * i / intervals;
            waypoints.push_back(std::make_pair(center_x + cos(angle) * radius, center_y + sin(angle) * radius));
        }
    }
    virtual bool Execute(Event event);

protected:
    virtual uint32 GetCurrWaypoint() { return 0; }
    uint32 FindNearestWaypoint();
    float center_x, center_y, radius;
    uint32 intervals, call_counters;
    bool clockwise;
    std::vector<std::pair<float, float>> waypoints;
};

class MoveFromGroupAction : public MovementAction
{
public:
    MoveFromGroupAction(PlayerbotAI* botAI, std::string const name = "move from group") : MovementAction(botAI, name) {}

    bool Execute(Event event) override;
};

class MoveAwayFromCreatureAction : public MovementAction
{
public:
    MoveAwayFromCreatureAction(PlayerbotAI* botAI, std::string name, uint32 creatureId, float range, bool alive = true)
        : MovementAction(botAI, name), creatureId(creatureId), range(range), alive(alive)
    {
    }

    bool Execute(Event event) override;
    bool isPossible() override;

private:
    uint32 creatureId;
    float range;
    bool alive;
};

class MoveAwayFromPlayerWithDebuffAction : public MovementAction
{
public:
    MoveAwayFromPlayerWithDebuffAction(PlayerbotAI* botAI, std::string name, uint32 spellId, float range)
        : MovementAction(botAI, name), spellId(spellId), range(range)
    {
    }

    bool Execute(Event event) override;
    bool isPossible() override;

private:
    uint32 spellId;
    float range;
};

#endif
