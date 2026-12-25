/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MovementActions.h"

#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <optional>
#include <string>
#include <vector>

#include "ArenaStart.h"
#include "Battleground.h"
#include "BattlegroundDS.h"
#include "BotMotion.h"
#include "BotTactics.h"
#include "BotTravel.h"
#include "CheckMountStateAction.h"
#include "Corpse.h"
#include "Event.h"
#include "EventLog.h"
#include "FleeRules.h"
#include "G3D/Vector3.h"
#include "GameObject.h"
#include "GoToRules.h"
#include "GroupPlaces.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSplineInit.h"
#include "MoveSplineInitArgs.h"
#include "MovementGenerator.h"
#include "NaturalMove.h"
#include "NaturalPath.h"
#include "NaturalTurn.h"
#include "NewRpgInternal.h"
#include "NewRpgStatusEnd.h"
#include "NoWayRules.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "PathGenerator.h"
#include "PerfMonitor.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotRepository.h"
#include "Playerbots.h"
#include "Position.h"
#include "PositionValue.h"
#include "PvpCover.h"
#include "PvpTestCounters.h"
#include "PvpValues.h"
#include "Random.h"
#include "ReachRule.h"
#include "ServerFacade.h"
#include "SharedDefines.h"
#include "SpellAuraEffects.h"
#include "SpellInfo.h"
#include "Steering.h"
#include "SteeringStore.h"
#include "Timer.h"
#include "TravelLegRules.h"
#include "Tune.h"
#include "Unit.h"
#include "Vehicle.h"
#include "WaypointMovementGenerator.h"
#include "WorldLog.h"

namespace
{
// A fight's search for its target (the approach, the line of sight): the core's search bound and its range
// (SearchBound.h, pathing PA158). A bot asks again each tick, so the core tells a search the bound ended once per
// target (BotTravel::BoundToldTarget); its count rows hold every one
void AskBoundedPath(PathGenerator& path, BotTravel& travel, ObjectGuid target, Acore::CornerPath::Caller caller,
                    float x, float y, float z)
{
    ObjectGuid& toldTarget = travel.BoundToldTarget();
    bool told = toldTarget == target;
    path.SetCaller(caller, &told);
    path.CalculatePath(x, y, z, false);
    path.SetCaller(caller);  // the mark lives here only
    if (told)
        toldTarget = target;
}

// The answers an approach walks
constexpr int FIGHT_WAY = PATHFIND_NORMAL | PATHFIND_INCOMPLETE | PATHFIND_SHORTCUT;

// SearchForBestPath's second and third searches (its probes above and below the point), by caller
void CountSearchProbe(Acore::CornerPath::Caller caller)
{
    if (!PerfMonitor::IsEnabled())
        return;

    static std::atomic<PerformanceData*> rows[Acore::CornerPath::CALLER_COUNT]{};
    std::atomic<PerformanceData*>& kept = rows[std::size_t(caller)];
    PerformanceData* data = kept.load(std::memory_order_acquire);
    if (!data)
    {
        data = PerfMonitor::instance().acquire(
            PERF_MON_TOTAL, std::string("SearchForBestPath probe by ") + Acore::CornerPath::CallerWord(caller));
        kept.store(data, std::memory_order_release);
    }

    if (data)
        data->Record(0);
}

// Orders the bot to a point over the ground: the way at hand is walked as it is when the corner search found it from
// the bot's place to that point (pathing-cost PC4); else the point generator searches its own
void OrderGroundPoint(MotionMaster& mm, Player const& bot, float x, float y, float z, ForcedMovement forced,
                      PathGenerator const* way)
{
    constexpr float SAME_PLACE_SQ = 0.1f * 0.1f;
    if (way && way->IsCornerSearch() && !(way->GetPathType() & PATHFIND_NOPATH) && way->GetPath().size() >= 2 &&
        bot.GetExactDistSq(way->GetStartPosition().x, way->GetStartPosition().y, way->GetStartPosition().z) <
            SAME_PLACE_SQ &&
        (way->GetPath().back() - G3D::Vector3(x, y, z)).squaredLength() < SAME_PLACE_SQ)
        mm.MoveCornerWay(0, *way, forced);
    else
        mm.MovePoint(0, x, y, z, forced, 0.0f, 0.0f, true, false);
}

BotMotionRules::Order PlaceOrder(BotMotionRules::Word word, float x, float y, float z, MovementPriority priority)
{
    BotMotionRules::Order order;
    order.word = word;
    order.place = {x, y, z};
    order.priority = priority;
    return order;
}

BotMotionRules::Order UnitOrder(BotMotionRules::Word word, WorldObject const* target, float distance, float angle)
{
    BotMotionRules::Order order;
    order.word = word;
    order.target = target ? target->GetGUID().GetRawValue() : 0;
    order.distance = distance;
    order.angle = angle;
    return order;
}

// Tells the door what a wrapper launched (BotMotion.h), after the launch: the order's number is then the new one
void NoteLaunch(PlayerbotAI* botAI, MovementAction& action, Unit const& mover, BotMotionRules::Order order)
{
    order.owner = BotMotionRules::Owner::Action;
    order.kind = action.WalkKind();
    BotMotion::NoteLaunch(botAI, mover, order, action.getName());
}
}  // namespace

MovementAction::MovementAction(PlayerbotAI* botAI, std::string const name) : Action(botAI, name)
{
    bot = botAI->GetBot();
}

void MovementAction::CreateWp(Player* wpOwner, float x, float y, float z, float o, uint32 entry, bool important)
{
    float dist = wpOwner->GetDistance(x, y, z);
    float delay = IN_MILLISECONDS * dist / wpOwner->GetSpeed(MOVE_RUN) + sPlayerbotAIConfig.ReactDelay;

    // if (!important)
    // delay *= 0.25;

    Creature* wpCreature = wpOwner->SummonCreature(entry, x, y, z - 1, o, TEMPSUMMON_TIMED_DESPAWN, delay);
    botAI->GetBot()->AddAura(246, wpCreature);

    if (!important)
        wpCreature->SetObjectScale(0.5f);
}

bool MovementAction::JumpTo(uint32 mapId, float x, float y, float z, MovementPriority priority)
{
    if (Steering::RefusesOrder(botAI, WalkKind(), getName()))
        return false;
    UpdateMovementState();
    if (!IsMovingAllowed())
        return false;

    if (IsDuplicateMove(x, y, z))
        return false;

    if (IsWaitingForLastMove(priority))
        return false;
    Steering::NoteMade(botAI, WalkKind());

    float speed = bot->GetSpeed(MOVE_RUN);
    MotionMaster& mm = *bot->GetMotionMaster();
    mm.Clear();
    mm.MoveJump(x, y, z, speed, speed, 1);
    NoteLaunch(botAI, *this, *bot, PlaceOrder(BotMotionRules::Word::Jump, x, y, z, priority));
    AI_VALUE(LastMovement&, "last movement").Set(mapId, x, y, z, bot->GetOrientation(), 1000, priority);
    return true;
}

bool MovementAction::MoveNear(uint32 mapId, float x, float y, float z, float distance, MovementPriority priority)
{
    float angle = GetFollowAngle();
    return MoveTo(mapId, x + cos(angle) * distance, y + sin(angle) * distance, z, false, false, false, false, priority);
}

bool MovementAction::MoveNear(WorldObject* target, float distance, MovementPriority priority, uint32 tries)
{
    if (!target)
        return false;

    distance += target->GetCombatReach();

    float followAngle = GetFollowAngle();

    for (float angle = followAngle; angle <= followAngle + static_cast<float>(2 * M_PI);
         angle += static_cast<float>(M_PI / 4.f))
    {
        float x = target->GetPositionX() + cos(angle) * distance;
        float y = target->GetPositionY() + sin(angle) * distance;
        float z = target->GetPositionZ();
        // Clamp Z to the terrain under the offset point so we don't
        // hand PointMovementGenerator a Z that matches the target's
        // floor but not the sampled (x,y) — avoids straight-line
        // fallbacks through geometry.
        bot->UpdateAllowedPositionZ(x, y, z);

        if (!bot->IsWithinLOS(x, y, z))
            continue;

        bool moved = MoveTo(target->GetMapId(), x, y, z, false, false, false, false, priority);
        if (moved)
            return true;
        if (--tries == 0)
            return false;
    }

    return false;
}

bool MovementAction::MoveToLOS(WorldObject* target, bool ranged)
{
    if (!target)
        return false;

    float x = target->GetPositionX();
    float y = target->GetPositionY();
    float z = target->GetPositionZ();

    // Use standard PathGenerator to find a route.
    PathGenerator path(bot);
    AskBoundedPath(path, botAI->GetTravel(), target->GetGUID(), Acore::CornerPath::Caller::LineOfSight, x, y, z);
    PathType type = path.GetPathType();
    if (type != PATHFIND_NORMAL && type != PATHFIND_INCOMPLETE)
    {
        // WT71: the order the mesh refused (the moves made are counted where they are ordered, as Combat)
        botAI->GetTravel().NoteMeshMove(MeshMove::Kind::Combat, type);
        refusal = Refusal::Mesh;
        refusalDetail = type;
        return false;
    }

    // WT71: the move below counts as Combat
    struct KindScope
    {
        MeshMove::Kind& kind;
        MeshMove::Kind const saved;
        explicit KindScope(MeshMove::Kind& k) : kind(k), saved(k) { kind = MeshMove::Kind::Combat; }
        ~KindScope() { kind = saved; }
    } const kindScope(meshKind);

    if (!ranged)
        return MoveTo((Unit*)target, target->GetCombatReach());

    float dist = FLT_MAX;
    PositionInfo dest;
    // CF.323, CF.330: a point is judged by the sight from the bot's eye there to the target's, with the flags of the
    // check that judges the arrival (Steering::ActsByCast); IsWithinLOS(x, y, z) would add a second height to the point
    Unit const* unit = target->ToUnit();
    bool const castSight = unit && Steering::ActsByCast(bot, unit);

    if (!path.GetPath().empty())
    {
        for (auto& point : path.GetPath())
        {
            if (botAI->HasStrategy("debug move", BOT_STATE_NON_COMBAT))
                CreateWp(bot, point.x, point.y, point.z, 0.0, 2334);

            float distPoint = target->GetDistance(point.x, point.y, point.z);
            if (distPoint < dist && Steering::SeesFromPoint(bot, point.x, point.y, point.z, target, castSight))
            {
                dist = distPoint;
                dest.Set(point.x, point.y, point.z, target->GetMapId());

                if (ranged)
                    break;
            }
        }
    }

    if (dest.isSet())
        return MoveTo(dest.mapId, dest.x, dest.y, dest.z);
    else
        botAI->TellError("All paths not in LOS");

    refusal = Refusal::NoLos;
    refusalDetail = path.GetPath().size();
    refusalPathType = type;
    refusalYards = path.GetPath().empty()
                       ? 0.0f
                       : target->GetDistance(path.GetPath().back().x, path.GetPath().back().y, path.GetPath().back().z);
    return false;
}

namespace
{
constexpr uint32 NATURAL_HOP_RETRY_MS = 1000;      // a refused hop is tried again this soon (not at every move)
constexpr float NATURAL_MOVED_BACK_YARDS = 0.25f;  // a moved point the navmesh ray stops this short of is refused

// G2c (NaturalPath.h): the ground under a point (false: none), searched from a little above it
bool NaturalGround(Unit* bot, float x, float y, float zHint, float& z)
{
    z = bot->GetMapHeight(x, y, zHint + PATH_MAX_DZ);
    return z > INVALID_HEIGHT;
}

// A moved point: the collision check from the point it came from (a navmesh ray that stops short of it, at a wall or
// the mesh's edge, refuses it; game objects too), the ground under it within PATH_MAX_DZ (the point takes the
// navmesh height), no edge within PATH_OFFSET_EDGE_YARDS (4 probes)
bool NaturalPointValid(Player* bot, PathVec const& from, PathVec& to)
{
    float x = to.X;
    float y = to.Y;
    float z = to.Z;
    if (!bot->GetMap()->CheckCollisionAndGetValidCoords(bot, from.X, from.Y, from.Z, x, y, z) ||
        PathDistance2d(PathVec{x, y, z}, to) > NATURAL_MOVED_BACK_YARDS || std::fabs(z - from.Z) > PATH_MAX_DZ)
        return false;

    float ground = 0.0f;
    if (!NaturalGround(bot, x, y, z, ground) || std::fabs(ground - z) > PATH_MAX_DZ)
        return false;

    to = PathVec{x, y, z};
    return PathEdgeClear(to, PATH_OFFSET_EDGE_YARDS, 4, 1, PATH_EDGE_DROP,
                         [bot](float hx, float hy, float hz, float& out)
                         { return NaturalGround(bot, hx, hy, hz, out); });
}

// A ray between two points, lift yards above them (as the spell check: static and game-object LOS)
bool NaturalRayClear(Player* bot, PathVec const& a, PathVec const& b, float lift)
{
    return bot->GetMap()->isInLineOfSight(a.X, a.Y, a.Z + lift, b.X, b.Y, b.Z + lift, bot->GetPhaseMask(),
                                          LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::M2);
}

// The bot's first look at a started arena match (per check, from FollowNaturalPath; the hop reads it): Ring of Valor's
// wait runs from here, so it does not wait for the first due hop
void NaturalArenaSeen(Player* bot, PathBotState& state, uint32 nowMs)
{
    if (!bot->InArena())
        return;

    Battleground* bg = bot->GetBattleground();
    if (bg && bg->GetStatus() == STATUS_IN_PROGRESS && state.ArenaInstance != bg->GetInstanceID())
    {
        state.ArenaInstance = bg->GetInstanceID();
        state.ArenaSinceMs = nowMs;
    }
}

// No hop before an arena starts, in Dalaran Sewers while the waterfall warns or is on, or in Ring of Valor's first
// RING_OF_VALOR_IDLE_MS (from the bot's first look at the started match: late rather than early)
bool NaturalHopArenaOk(Player* bot, PathBotState& state, uint32 nowMs)
{
    Battleground* bg = bot->InArena() ? bot->GetBattleground() : nullptr;
    if (!bg)
        return true;

    if (bg->GetStatus() != STATUS_IN_PROGRESS)
        return false;

    NaturalArenaSeen(bot, state, nowMs);

    if (bg->GetMapId() == ARENA_MAP_RING_OF_VALOR)
        return getMSTimeDiff(state.ArenaSinceMs, nowMs) >= RING_OF_VALOR_IDLE_MS;

    if (bg->GetMapId() == PATH_MAP_DALARAN_SEWERS)
        for (uint32 water : {BG_DS_OBJECT_WATER_1, BG_DS_OBJECT_WATER_2})
            if (GameObject* fall = bg->GetBGObject(water))
                if (fall->GetGoState() == GO_STATE_READY)
                    return false;

    return true;
}

// The walk flag a walked leg left (the next spline would keep it)
void EndNaturalWalk(PlayerbotAI* botAI, Player* bot)
{
    PathBotState& state = botAI->GetTactics().GetPathState();
    if (!state.Walking)
        return;

    state.Walking = false;
    bot->RemoveUnitMovementFlag(MOVEMENTFLAG_WALKING);
}

// G2c: MoveTo's natural path where NaturalPathHere says so: a walked short leg out of combat, a hop along a run in a
// fight (the chase or the kite repeats its move after the landing), or the wandering (and curved) path, sent through
// MoveSplinePath; false sends the straight mmap path as before. A hop makes `order` the jump that it launched
bool NaturalPathMove(PlayerbotAI* botAI, Player* bot, AiObjectContext* context, PathGenerator const& way, uint32 mapId,
                     float x, float y, float z, float distance, MovementPriority priority, bool lessDelay,
                     BotMotionRules::Order& order)
{
    uint32 const nowMs = getMSTime();
    if (!NaturalPathHere(botAI, nowMs))
        return false;

    PathConfig const& config = sPlayerbotAIConfig.NaturalPath;
    PathBotState& state = botAI->GetTactics().GetPathState();
    MotionMaster& mm = *bot->GetMotionMaster();
    LastMovement& lastMove = context->GetValue<LastMovement&>("last movement")->Get();
    uint64 const guid = bot->GetGUID().GetCounter();
    bool const inCombat = bot->IsInCombat();
    auto const delayMs = [&](float yards, float speed)
    {
        float delay = IN_MILLISECONDS * yards / std::max(speed, 0.1f);
        if (lessDelay)
            delay -= botAI->GetReactDelay();

        return std::min(std::max(delay, 0.0f), static_cast<float>(sPlayerbotAIConfig.MaxWaitForMove));
    };

    if (PathWalkLeg(config, inCombat, distance))
    {
        mm.Clear();
        OrderGroundPoint(mm, *bot, x, y, z, FORCED_MOVEMENT_WALK, &way);
        state.Walking = true;
        ++state.Walks;
        lastMove.Set(mapId, x, y, z, bot->GetOrientation(), delayMs(distance, bot->GetSpeed(MOVE_WALK)), priority);
        return true;
    }

    // The path as found, from the bot to the destination (else the straight move)
    Movement::PointsArray const& found = way.GetPath();
    if (found.size() < 2 || bot->GetExactDist2d(found.front().x, found.front().y) > PATH_FRONT_YARDS ||
        std::hypot(found.back().x - x, found.back().y - y) > PATH_FRONT_YARDS)
        return false;

    std::vector<PathVec> path;
    path.reserve(found.size());
    for (G3D::Vector3 const& point : found)
        path.push_back(PathVec{point.x, point.y, point.z});

    path.front() = PathVec{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    path.back() = PathVec{x, y, z};
    auto const height = [bot](float hx, float hy, float hz, float& out) { return NaturalGround(bot, hx, hy, hz, out); };

    if (config.HopsEnable && inCombat && state.Params.Hops && PathHopCastGapOk(state.LastCastMs, nowMs) &&
        PathDueNow(state.NextHopMs, nowMs, state.Params.HopEveryMs, PathHash(guid, nowMs, 1)))
    {
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalPath::Hop")
                                                        : nullptr);
        PathHop hop;
        if (NaturalHopArenaOk(bot, state, nowMs))
            hop =
                PlanNaturalHop(path, bot->GetSpeed(MOVE_RUN), config, height,
                               [bot](PathVec const& a, PathVec const& b) { return NaturalRayClear(bot, a, b, 0.0f); });
        else
            hop.Why = PathHopWhy::Arena;

        state.LastHopWhy = hop.Why;
        if (hop.Ok())
        {
            mm.Clear();
            mm.MoveJump(hop.Land.X, hop.Land.Y, hop.Land.Z, hop.SpeedXY, hop.SpeedZ);
            order = PlaceOrder(BotMotionRules::Word::Jump, hop.Land.X, hop.Land.Y, hop.Land.Z, priority);
            lastMove.Set(mapId, hop.Land.X, hop.Land.Y, hop.Land.Z, bot->GetOrientation(),
                         static_cast<float>(hop.AirMs), priority);
            state.NextHopMs = PathNextDueMs(nowMs, state.Params.HopEveryMs, PathHash(guid, nowMs, 2));
            ++state.Hops;
            botAI->CountTactic(TacticCounter::PathHops);
            LOG_TRACE("playerbots", "NaturalPath: {} hops {:.1f} yd ({} ms in the air), at {} ms", bot->GetName(),
                      hop.Yards, hop.AirMs, nowMs);
            return true;
        }

        if (hop.Why != PathHopWhy::Short)
        {
            state.NextHopMs = std::max(nowMs + NATURAL_HOP_RETRY_MS, 1u);
            ++state.HopsRefused;
            botAI->CountTactic(TacticCounter::PathHopsRefused);
        }
    }

    if (!config.OffsetsEnable && !config.CurvesEnable)
        return false;

    PathShape shape;
    {
        PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalPath::Shape")
                                                        : nullptr);
        shape = ShapeNaturalPath(
            path, state.Params, config, PathSeed(guid, nowMs, x, y), config.CurvesEnable,
            [bot](PathVec const& from, PathVec& to) { return NaturalPointValid(bot, from, to); },
            [bot](PathVec const& a, PathVec const& b)
            { return NaturalRayClear(bot, a, b, bot->GetCollisionHeight()); });
    }

    state.Dropped += shape.Dropped;
    if (!shape.Changed)
        return false;

    Movement::PointsArray points;
    points.reserve(shape.Points.size());
    for (PathVec const& point : shape.Points)
        points.emplace_back(point.X, point.Y, point.Z);

    mm.Clear();
    mm.MoveSplinePath(&points);
    lastMove.Set(mapId, x, y, z, bot->GetOrientation(), delayMs(PathLength2d(shape.Points), bot->GetSpeed(MOVE_RUN)),
                 priority);
    ++state.Paths;
    state.OffsetPoints += shape.Offsets;
    state.Curves += shape.Curved ? 1 : 0;
    state.LastShapeMs = nowMs;
    if (shape.Offsets)
        botAI->CountTactic(TacticCounter::PathOffsets, shape.Offsets);

    return true;
}
}  // namespace

// G2c: per check after the bot's action, while Natural.Path.Enable and a Strafe, Hops or Walk flag are on: a walked
// leg's walk flag goes once the bot stops, a cast is noted for the hops' 3 s gap, and a ranged bot in a fight that is
// neither casting nor moving steps 2-4 yards sideways facing its target when a strafe is due (a raw spline with a
// facing; any move or cast the next check chooses replaces it). Cost when nothing is due: a few flag tests.
void FollowNaturalPath(PlayerbotAI* botAI, Player* bot, uint32 nowMs)
{
    PathConfig const& config = sPlayerbotAIConfig.NaturalPath;
    PathBotState& state = botAI->GetTactics().GetPathState();
    // The walk flag goes when the walked leg is over, or when another action took the bot over (a follow or a chase
    // replaces the point move) before MoveTo could clear it
    if (state.Walking &&
        (!bot->isMoving() || bot->GetMotionMaster()->GetCurrentMovementGeneratorType() != POINT_MOTION_TYPE))
        EndNaturalWalk(botAI, bot);

    NaturalArenaSeen(bot, state, nowMs);
    bool const casting = bot->GetCurrentSpell(CURRENT_GENERIC_SPELL) || bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL);
    if (casting)
        state.LastCastMs = std::max(nowMs, 1u);

    // Auto Shot and wand shooting keep a spell slot of their own: no strafe in the middle of them (the hop gap is
    // about real casts only)
    bool const shooting = casting || bot->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL);
    if (!config.StrafeEnable || !state.Params.Strafe || shooting || !bot->IsInCombat() || bot->isMoving() ||
        !botAI->CanMove() || !PlayerbotAI::IsRanged(bot) || !NaturalPathHere(botAI, nowMs))
        return;

    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    if (!target || target == bot || !target->IsInWorld() || !target->IsInMap(bot) || !target->IsAlive() ||
        bot->IsFriendlyTo(target))
        return;

    uint64 const guid = bot->GetGUID().GetCounter();
    if (!PathStrafeAllowed(state.Params, shooting, false, bot->GetExactDist2d(target),
                           sPlayerbotAIConfig.SpellDistance) ||
        !PathDueNow(state.NextStrafeMs, nowMs, state.Params.StrafeEveryMs, PathHash(guid, nowMs, 3)))
        return;

    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalPath::Strafe")
                                                    : nullptr);
    PathVec const self{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    PathStrafe const strafe =
        PlanNaturalStrafe(self, PathVec{target->GetPositionX(), target->GetPositionY(), target->GetPositionZ()}, config,
                          state.LastStrafeSide, PathHash(guid, nowMs, 4));
    PathVec end = strafe.End;
    bool const ok = strafe.Yards > 0.0f && NaturalPointValid(bot, self, end) &&
                    PathEdgeClear(end, PATH_STRAFE_EDGE_YARDS, PATH_EDGE_DIRECTIONS, 1, PATH_EDGE_DROP,
                                  [bot](float hx, float hy, float hz, float& out)
                                  { return NaturalGround(bot, hx, hy, hz, out); }) &&
                    Steering::SeesFromPoint(bot, end.X, end.Y, end.Z, target, true);  // a ranged bot
    // A refused strafe is tried again after half an interval
    state.NextStrafeMs = PathNextDueMs(nowMs, ok ? state.Params.StrafeEveryMs : state.Params.StrafeEveryMs / 2,
                                       PathHash(guid, nowMs, 5));
    if (!ok)
    {
        ++state.StrafesRefused;
        return;
    }

    if (Steering::Refuses(botAI))
        return;
    bot->GetMotionMaster()->Clear();
    Movement::MoveSplineInit init(bot);
    init.MoveTo(end.X, end.Y, end.Z, false, false);
    init.SetFacing(target);
    init.Launch();
    state.LastStrafeSide = strafe.Side;
    ++state.Strafes;
    botAI->CountTactic(TacticCounter::PathStrafes);
    // Held as a wander move: every other move replaces it at once
    LastMovement& lastMove = botAI->GetAiObjectContext()->GetValue<LastMovement&>("last movement")->Get();
    lastMove.Set(bot->GetMapId(), end.X, end.Y, end.Z, bot->GetOrientation(),
                 IN_MILLISECONDS * strafe.Yards / std::max(bot->GetSpeed(MOVE_RUN), 0.1f),
                 MovementPriority::MOVEMENT_WANDER);
    LOG_TRACE("playerbots", "NaturalPath: {} strafes {:.1f} yd ({}) facing {}, at {} ms", bot->GetName(), strafe.Yards,
              strafe.Side > 0 ? "left" : "right", target->GetName(), nowMs);
}

namespace
{
// Pathing PA56 (G371): a move of kind other the navmesh did not carry while the bot holds a trip (a MeshMiss `other`
// row in a walk names no caller): which action ordered it, to where, the path's type and its last step. Debug log only,
// on a miss of that kind only
void TraceOtherMiss(Player* bot, BotTravel const& travel, std::string const& caller, MeshMove::Kind kind,
                    uint32 pathType, float lastStep, float x, float y, float z)
{
    if (kind != MeshMove::Kind::Other || !sLog->ShouldLog("playerbots", LOG_LEVEL_DEBUG))
        return;
    HeldTrip const* const trip = travel.Trip();
    if (!trip || MeshMove::Classify(pathType) == MeshMove::Class::Carried)
        return;
    LOG_DEBUG("playerbots",
              "[Route] {} mesh miss other by {} in trip {}: from ({:.1f}, {:.1f}, {:.1f}) to ({:.1f}, {:.1f}, {:.1f}) "
              "{:.1f} yd, path type 0x{:x}, last step {:.1f} yd",
              bot->GetName(), caller, trip->tripId, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), x, y,
              z, bot->GetExactDist(x, y, z), pathType, lastStep);
}
}  // namespace

bool MovementAction::MoveTo(uint32 mapId, float x, float y, float z, bool /*idle*/, bool /*react*/,
                            bool /*normal_only*/, bool exact_waypoint, MovementPriority priority, bool lessDelay,
                            bool backwards)
{
    lastSearch = SearchEnd{};
    if (Steering::RefusesOrder(botAI, WalkKind(), getName()))
    {
        refusal = Refusal::Refused;
        return false;
    }
    UpdateMovementState();
    if (!IsMovingAllowed())
    {
        return false;
    }
    if (IsDuplicateMove(x, y, z))
    {
        NoteHeldPlace(x, y);
        refusal = Refusal::Duplicate;
        return false;
    }
    if (IsWaitingForLastMove(priority))
    {
        NoteHeldPlace(x, y);
        refusal = Refusal::Waiting;
        return false;
    }

    // G2c: a walked leg's walk flag goes before any other move (NaturalPath.h)
    if (sPlayerbotAIConfig.NaturalPath.WalkEnable)
        EndNaturalWalk(botAI, bot);

    bool generatePath = !bot->IsFlying() && !bot->isSwimming();
    bool disableMoveSplinePath =
        sPlayerbotAIConfig.DisableMoveSplinePath >= 2 ||
        (sPlayerbotAIConfig.DisableMoveSplinePath == 1 && bot->InBattleground());
    if (Vehicle* vehicle = bot->GetVehicle())
    {
        VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
        Unit* vehicleBase = vehicle->GetBase();
        generatePath = !vehicleBase || !vehicleBase->CanFly();
        if (!vehicleBase || !seat || !seat->CanControl())  // is passenger and cant move anyway
        {
            refusal = Refusal::Passenger;
            return false;
        }

        float distance = vehicleBase->GetExactDist(x, y, z);  // use vehicle distance, not bot
        if (distance > 0.01f)
        {
            Steering::NoteMade(botAI, WalkKind());
            DoMovePoint(vehicleBase, x, y, z, generatePath, backwards);
            NoteLaunch(botAI, *this, *vehicleBase, PlaceOrder(BotMotionRules::Word::Move, x, y, z, priority));
            float speed = backwards ? vehicleBase->GetSpeed(MOVE_RUN_BACK) : vehicleBase->GetSpeed(MOVE_RUN);
            float delay = IN_MILLISECONDS * (distance / speed);
            if (lessDelay)
            {
                delay -= botAI->GetReactDelay();
            }
            delay = std::max(.0f, delay);
            delay = std::min((float)sPlayerbotAIConfig.MaxWaitForMove, delay);
            AI_VALUE(LastMovement&, "last movement").Set(mapId, x, y, z, bot->GetOrientation(), delay, priority);
            return true;
        }
    }
    else if (exact_waypoint || disableMoveSplinePath || !generatePath)
    {
        float distance = bot->GetExactDist(x, y, z);
        if (distance > 0.01f)
        {
            if (bot->IsSitState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);

            // bot->CastStop();

            Steering::NoteMade(botAI, WalkKind());
            DoMovePoint(bot, x, y, z, generatePath, backwards, ownWay);
            NoteLaunch(botAI, *this, *bot, PlaceOrder(BotMotionRules::Word::Move, x, y, z, priority));
            float delay = IN_MILLISECONDS * MoveDelay(distance, backwards);
            if (lessDelay)
            {
                delay -= botAI->GetReactDelay();
            }
            delay = std::max(.0f, delay);
            delay = std::min((float)sPlayerbotAIConfig.MaxWaitForMove, delay);
            AI_VALUE(LastMovement&, "last movement").Set(mapId, x, y, z, bot->GetOrientation(), delay, priority);
            return true;
        }
    }
    else
    {
        float modifiedZ = z;
        std::optional<PathGenerator> best;
        PathGenerator const* way = ownWay;
        if (!way)
        {
            SearchForBestPath(x, y, z, modifiedZ, best, sPlayerbotAIConfig.MaxMovementSearchTime);
            lastSearch.pathType = best->GetPathType();
            lastSearch.nodeLimit = dtStatusDetail(best->GetSearchStatus(), DT_OUT_OF_NODES);
            if (modifiedZ == INVALID_HEIGHT)
            {
                refusal = Refusal::NoHeight;
                return false;
            }
            way = &*best;
        }
        float distance = bot->GetExactDist(x, y, modifiedZ);
        if (distance > 0.01f)
        {
            if (keptPath)
                *keptPath = way->GetPath();
            if (!meshSkip)
            {
                uint32 const pathType = way->GetPathType();
                float const lastStep = MeshMove::LastStep(way->GetPath());
                botAI->GetTravel().NoteMeshMove(meshKind, pathType);
                TraceOtherMiss(bot, botAI->GetTravel(), getName(), meshKind, pathType, lastStep, x, y, modifiedZ);
            }
            if (bot->IsSitState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);

            // bot->CastStop();

            Steering::NoteMade(botAI, WalkKind());
            BotMotionRules::Order order = PlaceOrder(BotMotionRules::Word::Move, x, y, modifiedZ, priority);
            // G2c: the natural path (a walked leg, a hop or the wandering path) where NaturalPathHere says so
            if (!backwards && sPlayerbotAIConfig.NaturalPath.Enable &&
                NaturalPathMove(botAI, bot, context, *way, mapId, x, y, modifiedZ, distance, priority, lessDelay,
                                order))
            {
                NoteLaunch(botAI, *this, *bot, order);
                return true;
            }

            DoMovePoint(bot, x, y, modifiedZ, generatePath, backwards, way);
            NoteLaunch(botAI, *this, *bot, order);
            float delay = IN_MILLISECONDS * MoveDelay(distance, backwards);
            if (lessDelay)
            {
                delay -= botAI->GetReactDelay();
            }
            delay = std::max(.0f, delay);
            delay = std::min((float)sPlayerbotAIConfig.MaxWaitForMove, delay);
            AI_VALUE(LastMovement&, "last movement")
                .Set(mapId, x, y, modifiedZ, bot->GetOrientation(), delay, priority);
            return true;
        }
    }

    refusal = Refusal::Here;
    return false;
}

bool MovementAction::MoveKeepingPath(uint32 mapId, float x, float y, float z, Movement::PointsArray& path)
{
    keptPath = &path;
    bool const moved = MoveTo(mapId, x, y, z);
    keptPath = nullptr;
    return moved;
}

bool MovementAction::MoveCounted(uint32 mapId, float x, float y, float z, MeshMove::Kind kind, uint32 pathType,
                                 float lastStep, MovementPriority priority)
{
    bool const moved = MoveTo(mapId, x, y, z, false, false, false, true, priority);
    if (moved)
    {
        botAI->GetTravel().NoteMeshMove(kind, pathType);
        TraceOtherMiss(bot, botAI->GetTravel(), getName(), kind, pathType, lastStep, x, y, z);
    }
    return moved;
}

bool MovementAction::MoveCounted(uint32 mapId, float x, float y, float z, MeshMove::Kind kind,
                                 PathGenerator const& path, MovementPriority priority)
{
    ownWay = &path;
    bool const moved =
        MoveCounted(mapId, x, y, z, kind, path.GetPathType(), MeshMove::LastStep(path.GetPath()), priority);
    ownWay = nullptr;
    return moved;
}

bool MovementAction::FlyTo(uint32 mapId, float x, float y, float z)
{
    airLine = true;
    bool const moved = MoveTo(mapId, x, y, z, false, false, false, true, MovementPriority::MOVEMENT_NORMAL, true);
    airLine = false;
    return moved;
}

bool MovementAction::MoveTo(WorldObject* target, float distance, MovementPriority priority)
{
    if (!IsMovingAllowed(target))
        return false;

    float bx = bot->GetPositionX();
    float by = bot->GetPositionY();
    float bz = bot->GetPositionZ();

    float tz = target->GetPositionZ();

    float distanceToTarget = bot->GetDistance(target);
    float angle = bot->GetAngle(target);
    float needToGo = distanceToTarget - distance;

    float maxDistance = sPlayerbotAIConfig.SpellDistance;
    if (needToGo > 0 && needToGo > maxDistance)
        needToGo = maxDistance;
    else if (needToGo < 0 && needToGo < -maxDistance)
        needToGo = -maxDistance;

    float dx = cos(angle) * needToGo + bx;
    float dy = sin(angle) * needToGo + by;
    // Start from a seed Z between bot and target, then clamp to the
    // terrain under (dx,dy). Linear interpolation alone ignores hills
    // between the two units and fed PointMovementGenerator a Z that
    // could be well above/below ground, triggering straight-line
    // fallbacks through walls.
    float dz;
    if (distanceToTarget > CONTACT_DISTANCE)
        dz = bz + (tz - bz) * (needToGo / distanceToTarget);
    else
        dz = tz;
    bot->UpdateAllowedPositionZ(dx, dy, dz);
    return MoveTo(target->GetMapId(), dx, dy, dz, false, false, false, false, priority);
}

namespace
{
// G2b (NaturalMove.h): the point a chaser runs to where NaturalTrackHere says so. Every call puts the target's true
// position into the bot's ring; the point is the target as the bot saw it, predicted by its Foresight, moved back to
// the seen point when a wall lies between the two (as the old lead rule). False (the true position) while the bot is
// stuck (StuckMs: out of reach, neither closing nor running) or has nothing seen yet.
bool TrackChasePoint(PlayerbotAI* botAI, Player* bot, Unit* target, float reach, uint32 nowMs, float& x, float& y,
                     float& z, TrackPrediction& prediction)
{
    PerfMonitorScope scope(PerfMonitor::IsEnabled() ? sPerfMonitor.acquire(PERF_MON_TOTAL, "NaturalMove::Track")
                                                    : nullptr);
    TrackConfig const& config = sPlayerbotAIConfig.NaturalTrack;
    TrackBotState& state = botAI->GetTactics().GetTrackState();
    TrackObserve(state, config, target->GetGUID().GetRawValue(), nowMs, x, y, z);
    if (TrackAimTrue(state, bot->GetExactDist(target), reach, bot->GetPositionX(), bot->GetPositionY(), nowMs,
                     config.StuckMs))
        return false;

    prediction = TrackPredict(state.Ring, state.Params, config, nowMs,
                              TrackHash(bot->GetGUID().GetCounter(), nowMs, state.Calls++));
    if (prediction.Mode == TrackMode::None)
        return false;

    float px = prediction.Point.X;
    float py = prediction.Point.Y;
    float pz = prediction.Point.Z;
    if (TrackDistance2d(prediction.Point, prediction.Seen) > TRACK_SAME_YARDS &&
        !target->GetMap()->CheckCollisionAndGetValidCoords(target, prediction.Seen.X, prediction.Seen.Y,
                                                           prediction.Seen.Z, px, py, pz))
    {
        px = prediction.Seen.X;
        py = prediction.Seen.Y;
        pz = prediction.Seen.Z;
    }

    x = px;
    y = py;
    z = pz;
    return true;
}
}  // namespace

bool MovementAction::ReachCombatTo(Unit* target, float distance)
{
    if (!IsMovingAllowed(target) || IsHiddenEnemyPlayer(bot, target))
        return false;

    float tx = target->GetPositionX();
    float ty = target->GetPositionY();
    float tz = target->GetPositionZ();

    float const reach = distance + (bot->GetCombatReach() + target->GetCombatReach());

    // G2b: with the natural tracking the lagged, predicted point, and no 3-yard lead (SkipLeadRule); combat chases
    // only (a friendly target, the heal and resurrect reach, keeps the exact point and stays out of the counters)
    uint32 const nowMs = getMSTime();
    TrackPrediction prediction;
    bool const tracked = sPlayerbotAIConfig.NaturalTrack.Enable && !bot->IsFriendlyTo(target) &&
                         NaturalTrackHere(botAI, nowMs) &&
                         TrackChasePoint(botAI, bot, target, reach, nowMs, tx, ty, tz, prediction);
    float const baseX = tx;
    float const baseY = ty;
    float const baseZ = tz;

    float targetOrientation = target->GetOrientation();

    float deltaAngle = Position::NormalizeOrientation(targetOrientation - target->GetAngle(bot));
    if (deltaAngle > M_PI)
        deltaAngle -= 2.0f * M_PI;  // -PI..PI
    // if target is moving forward and moving far away, predict the position
    bool behind = fabs(deltaAngle) > M_PI_2;
    if (target->HasUnitMovementFlag(MOVEMENTFLAG_FORWARD) && behind &&
        (!tracked || !sPlayerbotAIConfig.NaturalTrack.SkipLeadRule))
    {
        float predictDis = std::min(3.0f, target->GetObjectSize() * 2);
        tx += cos(target->GetOrientation()) * predictDis;
        ty += sin(target->GetOrientation()) * predictDis;
        if (!target->GetMap()->CheckCollisionAndGetValidCoords(target, baseX, baseY, baseZ, tx, ty, tz))
        {
            tx = baseX;
            ty = baseY;
            tz = baseZ;
        }
    }
    distance = reach;

    // G2b: the bot runs to the tracked point but measures its reach (the early return, the path's end) from the
    // target's true position, so a lagging chaser does not stop lag x speed short of a runner
    float const reachX = tracked ? target->GetPositionX() : tx;
    float const reachY = tracked ? target->GetPositionY() : ty;
    float const reachZ = tracked ? target->GetPositionZ() : tz;
    // CF13f (FP4): in reach but out of sight, the path goes to the first of its points that sees the target (melee
    // range: to the target)
    if (bot->GetExactDist(reachX, reachY, reachZ) <= distance)
    {
        if (!Steering::Sees(botAI, target))
            return MoveToLOS(target, !bot->IsWithinMeleeRange(target));
        refusal = Refusal::Sees;
        return false;
    }

    PathGenerator path(bot);
    AskBoundedPath(path, botAI->GetTravel(), target->GetGUID(), Acore::CornerPath::Caller::FightApproach, tx, ty, tz);
    PathType type = path.GetPathType();
    if (!(type & FIGHT_WAY))
    {
        refusal = Refusal::Mesh;
        refusalDetail = type;
        return false;
    }
    float shortenTo = distance;

    // Avoid walking too far when moving towards each other
    float disToGo = bot->GetExactDist(reachX, reachY, reachZ) - distance;
    if (disToGo >= 6.0f)
        shortenTo = disToGo / 2 + distance;

    // if (bot->GetExactDist(tx, ty, tz) <= shortenTo)
    //     return false;

    // WT71: the path as the mesh answered it, before it is shortened (a shortcut is a straight line, accepted still)
    uint32 const meshType = type;
    path.ShortenPathUntilDist(G3D::Vector3(reachX, reachY, reachZ), shortenTo);
    G3D::Vector3 endPos = path.GetPath().back();
    // G2b (13e-decide, Natural.Track.RefreshMs): a tracked chase may set a new point while the bot still waits for its
    // last tracked move (the destination hold, IsWaitingForLastMove) once that move is RefreshMs old and the point
    // moved more than TRACK_REFRESH_YARDS; every other move keeps the hold
    bool refreshed = false;
    float heldDelay = 0.0f;
    if (tracked && IsWaitingForLastMove(MovementPriority::MOVEMENT_COMBAT))
    {
        LastMovement& lastMove = AI_VALUE(LastMovement&, "last movement");
        if (lastMove.msTime == botAI->GetTactics().GetTrackState().IssueMs &&
            lastMove.priority == MovementPriority::MOVEMENT_COMBAT &&
            TrackRefreshDue(nowMs, lastMove.msTime, lastMove.lastMoveShort.GetExactDist(endPos.x, endPos.y, endPos.z),
                            sPlayerbotAIConfig.NaturalTrack.RefreshMs))
        {
            heldDelay = lastMove.lastdelayTime;
            lastMove.lastdelayTime = 0.0f;
            refreshed = true;
        }
    }

    bool const skipWas = meshSkip;
    meshSkip = true;
    ownWay = &path;
    bool const moved = MoveTo(target->GetMapId(), endPos.x, endPos.y, endPos.z, false, false, false, false,
                              MovementPriority::MOVEMENT_COMBAT, true);
    ownWay = nullptr;
    meshSkip = skipWas;
    if (moved)
        botAI->GetTravel().NoteMeshMove(meshKind == MeshMove::Kind::Other ? MeshMove::Kind::Follow : meshKind, meshType);
    // The refresh issued nothing: the old tracked move keeps its hold (the last movement is still that move)
    if (refreshed && !moved)
    {
        LastMovement& lastMove = AI_VALUE(LastMovement&, "last movement");
        if (lastMove.msTime == botAI->GetTactics().GetTrackState().IssueMs)
            lastMove.lastdelayTime = heldDelay;
    }

    if (moved && tracked)
    {
        TrackBotState& track = botAI->GetTactics().GetTrackState();
        track.IssueMs = AI_VALUE(LastMovement&, "last movement").msTime;
        if (refreshed)
        {
            ++track.Refreshes;
            LOG_TRACE("playerbots", "Track: {} refreshes its chase of {} (the last move waited for), at {} ms",
                      bot->GetName(), target->GetName(), nowMs);
        }

        float const offYards = std::hypot(tx - target->GetPositionX(), ty - target->GetPositionY());
        botAI->GetTactics().GetTrackState().NoteChase(prediction, offYards, nowMs);
        botAI->CountTactic(TacticCounter::TrackChases);
        botAI->CountTactic(TacticCounter::TrackLagMs, prediction.SeenAgeMs);
        LOG_TRACE("playerbots",
                  "Track: {} chases {} ({}), saw it {} ms ago (lag {} ms), lead {:.1f} yd, {:.1f} yd off its true "
                  "position, skill {}, at {} ms",
                  bot->GetName(), target->GetName(), TrackModeName(prediction.Mode), prediction.SeenAgeMs,
                  prediction.LagMs, TrackDistance2d(prediction.Point, prediction.Seen), offYards, botAI->GetPvpSkill(),
                  nowMs);
    }

    return moved;
}

bool MovementAction::FindsFightWay(Unit* target)
{
    PathGenerator path(bot);
    AskBoundedPath(path, botAI->GetTravel(), target->GetGUID(), Acore::CornerPath::Caller::FightApproach,
                   target->GetPositionX(), target->GetPositionY(), target->GetPositionZ());
    PathType const type = path.GetPathType();
    return NoWay::HasWay((type & FIGHT_WAY) != 0, (type & PATHFIND_FARFROMPOLY_START) != 0);
}

float MovementAction::GetFollowAngle()
{
    Player* master = GetMaster();
    Group* group = master ? master->GetGroup() : bot->GetGroup();
    if (!group)
        return 0.0f;

    // Prevent bots with orphaned raid groups from dividing by 0, which freezes the server.
    uint32 memberCount = group->GetMembersCount();
    if (memberCount <= 1)
        return 0.0f;

    uint32 index = 1;
    for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
    {
        if (ref->GetSource() == master)
            continue;

        if (ref->GetSource() == bot)
            return 2 * M_PI / (memberCount - 1) * index;

        ++index;
    }

    return 0;
}

bool MovementAction::IsMovingAllowed(WorldObject* target)
{
    if (!target)
        return false;

    if (bot->GetMapId() != target->GetMapId())
    {
        refusal = Refusal::Map;
        return false;
    }

    // float distance = ServerFacade::instance().GetDistance2d(bot, target);
    // if (!bot->InBattleground() && distance > sPlayerbotAIConfig.ReactDistance)
    //     return false;

    return IsMovingAllowed();
}

void MovementAction::NoteHeldPlace(float x, float y)
{
    LastMovement const& lastMove = AI_VALUE(LastMovement&, "last movement");
    if (lastMove.lastMoveShort.GetExactDist2d(x, y) <= CONTACT_DISTANCE && bot->GetExactDist2d(x, y) > CONTACT_DISTANCE)
        Steering::NoteMade(botAI, WalkKind());
}

bool MovementAction::IsDuplicateMove(float x, float y, float z)
{
    LastMovement& lastMove = *context->GetValue<LastMovement&>("last movement");

    // heuristic 5s
    if (lastMove.msTime + sPlayerbotAIConfig.MaxWaitForMove < getMSTime() ||
        lastMove.lastMoveShort.GetExactDist(x, y, z) > 0.01f)
        return false;

    return true;
}

bool MovementAction::IsWaitingForLastMove(MovementPriority priority)
{
    LastMovement& lastMove = *context->GetValue<LastMovement&>("last movement");

    if (priority > lastMove.priority)
        return false;

    // heuristic 5s
    if (lastMove.lastdelayTime + lastMove.msTime > getMSTime())
        return true;

    return false;
}

bool MovementAction::IsMovingAllowed()
{
    if (botAI->CanMove())
        return true;
    refusal = Refusal::CannotMove;
    return false;
}

bool MovementAction::Follow(Unit* target, float distance) { return Follow(target, distance, GetFollowAngle()); }

void MovementAction::UpdateMovementState()
{
    const bool isCurrentlyRestricted =  // see if the bot is currently slowed, rooted, or otherwise unable to move
        bot->HasUnitState(UNIT_STATE_LOST_CONTROL) || bot->IsRooted() || bot->isFrozen() || bot->IsPolymorphed();

    // no update movement flags while movement is current restricted.
    if (!isCurrentlyRestricted && bot->IsAlive())
    {
        // state flags
        // A master beyond the reach is unread (map chunks MC24): as without one
        Player* const master = botAI && ReachRule::InReach(bot, botAI->GetMaster()) ? botAI->GetMaster() : nullptr;
        const auto liquidState = bot->GetLiquidData().Status;
        const float gZ = bot->GetMapWaterOrGroundLevel(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
        const bool onGroundZ = bot->GetPositionZ() < gZ + 1.f;
        const bool wantsSwim = liquidState == LIQUID_MAP_IN_WATER || liquidState == LIQUID_MAP_UNDER_WATER;
        const bool wantsFly = bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura();
        const bool canWaterWalk = bot->HasWaterWalkAura();
        const bool isMasterFlying = master ? master->HasUnitMovementFlag(MOVEMENTFLAG_FLYING) : true;
        const bool isMasterSwimming = master ? master->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING) : true;
        const bool isFlying = bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING);
        const bool isSwimming = bot->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING);
        const bool isWaterWalking = bot->HasUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
        const bool hasGravityDisabled = bot->HasUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
        // A follower flies when its leader does; a fly aura without a mount (an encounter's) lifts the bot where it is
        const bool ownFlyer = !master && bot->HasIncreaseMountedFlightSpeedAura();
        const TravelLegs::FlyFlag ownFlag =
            TravelLegs::FlyFlagOf(isFlying, airLine, !bot->movespline->Finalized(), bot->GetPositionZ(), gZ);
        bool movementFlagsUpdated = false;

        // handle water (fragile logic do not alter without testing every detail, animation and transition)
        if (liquidState != LIQUID_MAP_NO_WATER && !isFlying)
        {
            if (canWaterWalk && !isMasterSwimming && !isWaterWalking)
            {
                bot->SetSwim(false);
                bot->AddUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
                movementFlagsUpdated = true;
            }
            else if ((!canWaterWalk || isMasterSwimming) && isWaterWalking)
            {
                bot->RemoveUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
                if (wantsSwim)
                    bot->SetSwim(true);
                movementFlagsUpdated = true;
            }
            else if (!wantsSwim && isSwimming)
            {
                bot->SetSwim(false);
                movementFlagsUpdated = true;
            }
        }

        // reset when not around water while swimming or water walking
        if (liquidState == LIQUID_MAP_NO_WATER && (isSwimming || isWaterWalking))
        {
            bot->SetSwim(false);
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
            movementFlagsUpdated = true;
        }

        // handle flying
        if (wantsFly && !isFlying && (ownFlyer ? ownFlag == TravelLegs::FlyFlag::Set : isMasterFlying))
        {
            bot->AddUnitMovementFlag(MOVEMENTFLAG_CAN_FLY);
            bot->AddUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
            bot->AddUnitMovementFlag(MOVEMENTFLAG_FLYING);
            movementFlagsUpdated = true;
        }
        else if (!wantsFly && !isWaterWalking && (isFlying || hasGravityDisabled))
        {
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_CAN_FLY);
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_FLYING);
            movementFlagsUpdated = true;
        }
        else if (!isMasterFlying && isFlying && onGroundZ)
        {
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_CAN_FLY);
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_FLYING);
            movementFlagsUpdated = true;
        }
        else if (ownFlyer && ownFlag == TravelLegs::FlyFlag::Clear)
        {
            // CAN_FLY stays: the mount can lift off again
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
            bot->RemoveUnitMovementFlag(MOVEMENTFLAG_FLYING);
            movementFlagsUpdated = true;
        }

        // detect if movement/CC restrictions have been ended, refresh movement state for animations.
        if (wasMovementRestricted)
            movementFlagsUpdated = true;

        // movement flags should only be updated between state changes, if not it will break certain effects.
        if (movementFlagsUpdated)
            bot->SendMovementFlagUpdate();
    }

    // Save current state for the next check
    wasMovementRestricted = isCurrentlyRestricted;

    // Temporary speed increase in group
    // if (botAI->HasGameClientMaster())
    //     bot->SetSpeedRate(MOVE_RUN, 1.1f);
    // else
    //     bot->SetSpeedRate(MOVE_RUN, 1.0f);

    // check if target is not reachable (from Vmangos)
    // if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == CHASE_MOTION_TYPE && bot->CanNotReachTarget() &&
    // !bot->InBattleground())
    // {
    //     if (Unit* pTarget = ServerFacade::instance().GetChaseTarget(bot))
    //     {
    //         if (!bot->IsWithinMeleeRange(pTarget) && pTarget->IsCreature())
    //         {
    //             float angle = bot->GetAngle(pTarget);
    //             float distance = 5.0f;
    //             float x = bot->GetPositionX() + cos(angle) * distance;
    //             float y = bot->GetPositionY() + sin(angle) * distance;
    //             float z = bot->GetPositionZ();

    //             z += CONTACT_DISTANCE;
    //             bot->UpdateAllowedPositionZ(x, y, z);

    //             bot->StopMoving();
    //             bot->GetMotionMaster()->Clear();
    //             bot->NearTeleportTo(x, y, z, bot->GetOrientation());
    //             //bot->GetMotionMaster()->MovePoint(bot->GetMapId(), x, y, z, FORCED_MOVEMENT_RUN, false);
    //             return;
    //             /*if (pTarget->IsCreature() && !bot->isMoving() && bot->IsWithinDist(pTarget, 10.0f))
    //             {
    //                 // Cheating to prevent getting stuck because of bad mmaps.
    //                 bot->StopMoving();
    //                 bot->GetMotionMaster()->Clear();
    //                 bot->GetMotionMaster()->MovePoint(bot->GetMapId(), pTarget->GetPosition(), FORCED_MOVEMENT_RUN,
    //                 false); return;
    //             }*/
    //         }
    //     }
    // }

    // if ((bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE ||
    //     bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == POINT_MOTION_TYPE) && bot->CanNotReachTarget()
    //     && !bot->InBattleground())
    // {
    //     if (Unit* pTarget = ServerFacade::instance().GetChaseTarget(bot))
    //     {
    //         if (pTarget != botAI->GetGroupLeader())
    //             return;

    //         if (!bot->IsWithinMeleeRange(pTarget))
    //         {
    //             if (!bot->isMoving() && bot->IsWithinDist(pTarget, 10.0f))
    //             {
    //                 // Cheating to prevent getting stuck because of bad mmaps.
    //                 float angle = bot->GetAngle(pTarget);
    //                 float distance = 5.0f;
    //                 float x = bot->GetPositionX() + cos(angle) * distance;
    //                 float y = bot->GetPositionY() + sin(angle) * distance;
    //                 float z = bot->GetPositionZ();

    //                 z += CONTACT_DISTANCE;
    //                 bot->UpdateAllowedPositionZ(x, y, z);

    //                 bot->StopMoving();
    //                 bot->GetMotionMaster()->Clear();
    //                 bot->NearTeleportTo(x, y, z, bot->GetOrientation());
    //                 //bot->GetMotionMaster()->MovePoint(bot->GetMapId(), x, y, z, FORCED_MOVEMENT_RUN, false);
    //                 return;
    //             }
    //         }
    //     }
    // }
}

bool MovementAction::Follow(Unit* target, float distance, float angle)
{
    if (Steering::Refuses(botAI, WalkKind(), getName()))
        return false;
    UpdateMovementState();

    // The member as the bot may read it (map chunks MC35): the live unit within the reach on the bot's map, else the
    // list of whereabouts' entry by its id; its live object is never read beyond the reach. None (logged out): the
    // far rule ends a follow trip held
    std::optional<GroupPlaces::Place> const place =
        target ? GroupPlaces::PlaceOf(bot, target->GetGUID()) : std::nullopt;
    if (!place)
    {
        std::optional<Position> none;
        NewRpgInternal::FollowFarStep(botAI, bot, FollowFar::Seen{}, distance, none);
        return false;
    }
    target = place->live;

    // A master beyond the reach or on another map is the far rule's alone. Beside it counts height (pathing PA170b
    // way-round): a master below a ledge, a few yards off on the map, is followed
    bool const sameMap = target != nullptr;
    auto const beside = [&]()
    {
        return ServerFacade::instance().IsDistanceLessOrEqualThan(bot->GetDistance(target),
                                                                  sPlayerbotAIConfig.FollowDistance);
    };
    // A follow trip held is stepped and ended by the far rule, also beside the master (PA170b way-round)
    bool const followTrip = botAI->GetTravel().Trip() && botAI->GetTravel().TripHolder() == RpgStatus::FOLLOW_HOLDER;
    if (sameMap && !bot->InBattleground() && !followTrip && beside())
    {
        // botAI->TellError("No need to follow");
        return false;
    }

    // Move to target corpse if alive (a far one's corpse is not read: the far rule takes the bot to the member)
    if (sameMap && !target->IsAlive() && bot->IsAlive() && target->GetGUID().IsPlayer())
    {
        Player* pTarget = (Player*)target;

        Corpse* corpse = pTarget->GetCorpse();

        if (corpse)
        {
            WorldPosition botPos(bot);
            WorldPosition cPos(corpse);

            if (botPos.fDist(cPos) > sPlayerbotAIConfig.SpellDistance)
                return MoveTo(cPos.GetMapId(), cPos.GetPositionX(), cPos.GetPositionY(), cPos.GetPositionZ());
        }
    }

    // The far rule (pathing PA170, PA.53): with no near way the follow code's trip carries the bot to its master's
    // spot (a taxi master's: its flight's end), planned at once; the follow generator walks only a way it finds
    std::optional<Position> walkTo;
    if (NewRpgInternal::FollowFarStep(botAI, bot, place->seen, distance, walkTo))
    {
        if (!walkTo)
            return true;
        // A hold's point is one a way reaches (the region search, the near search): moved to as it is, since the map
        // height under a water surface is the sea floor (PA170b sea-ratchet: the best-path search refused it)
        if (MoveTo(bot->GetMapId(), walkTo->GetPositionX(), walkTo->GetPositionY(), walkTo->GetPositionZ(), false,
                   false, false, true))
            return true;
        LOG_DEBUG("playerbots", "[Route] follow_walk_refused bot={} to={:.1f},{:.1f},{:.1f} yards={:.1f}",
                  bot->GetGUID().GetCounter(), walkTo->GetPositionX(), walkTo->GetPositionY(), walkTo->GetPositionZ(),
                  bot->GetExactDist(*walkTo));
        return false;
    }
    if (!sameMap)
        return false;

    if (beside())
    {
        // botAI->TellError("No need to follow");
        return false;
    }

    if (!bot->InBattleground() && beside())
    {
        // botAI->TellError("No need to follow");
        return false;
    }

    bot->HandleEmoteCommand(0);

    if (bot->IsSitState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);

    bot->CastStop();

    // AI_VALUE(LastMovement&, "last movement").Set(target);
    ClearIdleState();

    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
    {
        Unit* currentTarget = ServerFacade::instance().GetChaseTarget(bot);
        if (currentTarget && currentTarget->GetGUID() == target->GetGUID())
            return false;
    }

    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() != FOLLOW_MOTION_TYPE)
        bot->GetMotionMaster()->Clear();

    bot->GetMotionMaster()->MoveFollow(target, distance, angle);
    NoteLaunch(botAI, *this, *bot, UnitOrder(BotMotionRules::Word::Follow, target, distance, angle));
    return true;
}

bool MovementAction::ChaseTo(WorldObject* obj, float distance)
{
    if (Steering::RefusesOrder(botAI, WalkKind(), getName()))
        return false;
    if (!IsMovingAllowed())
    {
        return false;
    }

    if (Vehicle* vehicle = bot->GetVehicle())
    {
        VehicleSeatEntry const* seat = vehicle->GetSeatForPassenger(bot);
        if (!seat || !seat->CanControl())
            return false;

        Steering::NoteMade(botAI, WalkKind());
        // vehicle->GetMotionMaster()->Clear();
        vehicle->GetBase()->GetMotionMaster()->MoveChase((Unit*)obj, 30.0f);
        NoteLaunch(botAI, *this, *vehicle->GetBase(), UnitOrder(BotMotionRules::Word::Chase, obj, 30.0f, 0.0f));
        return true;
    }

    Steering::NoteMade(botAI, WalkKind());
    UpdateMovementState();

    if (!bot->IsStandState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);

    bot->CastStop();

    // bot->GetMotionMaster()->Clear();
    bot->GetMotionMaster()->MoveChase((Unit*)obj, distance);
    NoteLaunch(botAI, *this, *bot, UnitOrder(BotMotionRules::Word::Chase, obj, distance, 0.0f));

    // TODO shouldnt this use "last movement" value?
    WaitForReach(bot->GetExactDist2d(obj) - distance);
    return true;
}

float MovementAction::MoveDelay(float distance, bool backwards)
{
    float speed;
    if (bot->isSwimming())
    {
        speed = backwards ? bot->GetSpeed(MOVE_SWIM_BACK) : bot->GetSpeed(MOVE_SWIM);
    }
    else if (bot->IsFlying())
    {
        speed = backwards ? bot->GetSpeed(MOVE_FLIGHT_BACK) : bot->GetSpeed(MOVE_FLIGHT);
    }
    else
    {
        speed = backwards ? bot->GetSpeed(MOVE_RUN_BACK) : bot->GetSpeed(MOVE_RUN);
    }
    float delay = distance / speed;
    return delay;
}

// TODO should this be removed? (or modified to use "last movement" value?)
void MovementAction::WaitForReach(float distance)
{
    float delay = IN_MILLISECONDS * MoveDelay(distance);

    if (delay > sPlayerbotAIConfig.MaxWaitForMove)
        delay = sPlayerbotAIConfig.MaxWaitForMove;

    Unit* target = *botAI->GetAiObjectContext()->GetValue<Unit*>("current target");
    Unit* player = *botAI->GetAiObjectContext()->GetValue<Unit*>("enemy player target");
    if ((player || target) && delay > sPlayerbotAIConfig.GlobalCoolDown)
        delay = sPlayerbotAIConfig.GlobalCoolDown;

    if (delay < 0)
        delay = 0;

    botAI->SetNextCheckDelay((uint32)delay);
    if (IsReaction())
        SetDuration((uint32)delay);
}

// similiar to botAI->SetNextCheckDelay() but only stops movement
void MovementAction::SetNextMovementDelay(float delayMillis)
{
    AI_VALUE(LastMovement&, "last movement")
        .Set(bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), bot->GetOrientation(),
             delayMillis, MovementPriority::MOVEMENT_FORCED);
}

void MovementAction::ClearIdleState()
{
    context->GetValue<time_t>("stay time")->Set(0);
    context->GetValue<PositionMap&>("position")->Get()["random"].Reset();
}

bool MovementAction::MoveAway(Unit* target, float distance, bool backwards)
{
    if (!target)
    {
        return false;
    }
    float init_angle = target->GetAngle(bot);
    for (float delta = 0; delta <= M_PI / 2; delta += M_PI / 8)
    {
        float angle = init_angle + delta;
        float dx = bot->GetPositionX() + cos(angle) * distance;
        float dy = bot->GetPositionY() + sin(angle) * distance;
        float dz = bot->GetPositionZ();
        bool exact = true;
        if (!bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                            bot->GetPositionZ(), dx, dy, dz))
        {
            // disable prediction if position is invalid
            dx = bot->GetPositionX() + cos(angle) * distance;
            dy = bot->GetPositionY() + sin(angle) * distance;
            dz = bot->GetPositionZ();
            exact = false;
        }
        if (MoveTo(target->GetMapId(), dx, dy, dz, false, false, true, exact, MovementPriority::MOVEMENT_COMBAT, false,
                   backwards))
        {
            return true;
        }
        if (delta == 0)
        {
            continue;
        }
        exact = true;
        angle = init_angle - delta;
        dx = bot->GetPositionX() + cos(angle) * distance;
        dy = bot->GetPositionY() + sin(angle) * distance;
        dz = bot->GetPositionZ();
        if (!bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                            bot->GetPositionZ(), dx, dy, dz))
        {
            // disable prediction if position is invalid
            dx = bot->GetPositionX() + cos(angle) * distance;
            dy = bot->GetPositionY() + sin(angle) * distance;
            dz = bot->GetPositionZ();
            exact = false;
        }
        if (MoveTo(target->GetMapId(), dx, dy, dz, false, false, true, exact, MovementPriority::MOVEMENT_COMBAT, false,
                   backwards))
        {
            return true;
        }
    }
    return false;
}

// just calculates average position of group and runs away from that position
bool MovementAction::MoveFromGroup(float distance)
{
    if (Group* group = bot->GetGroup())
    {
        float closestDist = FLT_MAX;
        float x = 0.0f;
        float y = 0.0f;
        uint32 count = 0;

        for (GroupReference* gref = group->GetFirstMember(); gref; gref = gref->next())
        {
            Player* player = gref->GetSource();
            if (!player || player == bot || !ReachRule::InReach(bot, player) || !player->IsAlive())
                continue;
            float dist = bot->GetDistance2d(player);
            if (closestDist > dist)
                closestDist = dist;
            x += player->GetPositionX();
            y += player->GetPositionY();
            count++;
        }

        if (count && closestDist < distance)
        {
            x /= count;
            y /= count;
            // x and y are now average position of the group members
            float angle = bot->GetAngle(x, y) + M_PI;
            return Move(angle, distance - closestDist);
        }
    }
    return false;
}

bool MovementAction::Move(float angle, float distance)
{
    float x = bot->GetPositionX() + cos(angle) * distance;
    float y = bot->GetPositionY() + sin(angle) * distance;

    // TODO do we need GetMapWaterOrGroundLevel() if we're using CheckCollisionAndGetValidCoords() ?
    float z = bot->GetMapWaterOrGroundLevel(x, y, bot->GetPositionZ());
    if (z == -100000.0f || z == -200000.0f)
        z = bot->GetPositionZ();
    if (!bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                        bot->GetPositionZ(), x, y, z, false))
        return false;

    return MoveTo(bot->GetMapId(), x, y, z);
}

bool MovementAction::GetRandomPointInCone(Position const& origin, float orientation, float halfArc, float minDistance,
                                          float maxDistance, Position& out, float maxBelow, float maxAbove,
                                          uint8 attempts)
{
    constexpr float maxEndOffset = 2.0f;
    constexpr float eyeHeight = 2.0f;

    float const originX = origin.GetPositionX();
    float const originY = origin.GetPositionY();
    float const originZ = origin.GetPositionZ();
    float originGroundZ = originZ;
    bot->UpdateGroundPositionZ(originX, originY, originGroundZ);

    for (uint8 i = 0; i < attempts; ++i)
    {
        float const angle = Position::NormalizeOrientation(orientation + frand(-halfArc, halfArc));
        float const distance = frand(minDistance, maxDistance);
        float const x = originX + distance * std::cos(angle);
        float const y = originY + distance * std::sin(angle);
        float z = originZ;
        bot->UpdateGroundPositionZ(x, y, z);

        float const dz = z - originGroundZ;
        if (dz < -maxBelow || dz > maxAbove)
            continue;

        if (!bot->GetMap()->isInLineOfSight(originX, originY, originZ + eyeHeight, x, y, z + eyeHeight,
                                            bot->GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS,
                                            VMAP::ModelIgnoreFlags::Nothing))
            continue;

        PathGenerator path(bot);
        path.CalculatePath(originX, originY, originZ, x, y, z, false);
        PathType const type = path.GetPathType();
        if (!(type & PATHFIND_NORMAL) ||
            (type & (PATHFIND_NOT_USING_PATH | PATHFIND_NOPATH | PATHFIND_SHORT | PATHFIND_INCOMPLETE)))
            continue;

        G3D::Vector3 const& end = path.GetActualEndPosition();
        if (std::hypot(end.x - x, end.y - y, end.z - z) > maxEndOffset)
            continue;

        out.Relocate(x, y, z);
        return true;
    }

    return false;
}

bool MovementAction::MoveInside(uint32 mapId, float x, float y, float z, float distance, MovementPriority priority)
{
    if (bot->GetDistance2d(x, y) <= distance)
    {
        return false;
    }
    return MoveNear(mapId, x, y, z, distance, priority);
}

// float MovementAction::SearchBestGroundZForPath(float x, float y, float z, bool generatePath, float range, bool
// normal_only, float step)
// {
//     if (!generatePath)
//     {
//         return z;
//     }
//     float min_length = 100000.0f;
//     float current_z = INVALID_HEIGHT;
//     float modified_z;
//     float delta;
//     for (delta = 0.0f; delta <= range / 2; delta += step) {
//         modified_z = bot->GetMapWaterOrGroundLevel(x, y, z + delta);
//         PathGenerator gen(bot);
//         gen.CalculatePath(x, y, modified_z);
//         if (gen.GetPathType() == PATHFIND_NORMAL && gen.getPathLength() < min_length)
//         {
//             min_length = gen.getPathLength();
//             current_z = modified_z;
//             if (abs(current_z - z) < 0.5f)
//             {
//                 return current_z;
//             }
//         }
//     }
//     for (delta = -step; delta >= -range / 2; delta -= step) {
//         modified_z = bot->GetMapWaterOrGroundLevel(x, y, z + delta);
//         PathGenerator gen(bot);
//         gen.CalculatePath(x, y, modified_z);
//         if (gen.GetPathType() == PATHFIND_NORMAL && gen.getPathLength() < min_length)
//         {
//             min_length = gen.getPathLength();
//             current_z = modified_z;
//             if (abs(current_z - z) < 0.5f)
//                 return current_z;
//         }
//     }
//     for (delta = range / 2 + step; delta <= range; delta += 2) {
//         modified_z = bot->GetMapWaterOrGroundLevel(x, y, z + delta);
//         PathGenerator gen(bot);
//         gen.CalculatePath(x, y, modified_z);
//         if (gen.GetPathType() == PATHFIND_NORMAL && gen.getPathLength() < min_length)
//         {
//             min_length = gen.getPathLength();
//             current_z = modified_z;
//             if (abs(current_z - z) < 0.5f)
//             {
//                 return current_z;
//             }
//         }
//     }
//     if (current_z == INVALID_HEIGHT && normal_only)
//     {
//         return INVALID_HEIGHT;
//     }
//     if (current_z == INVALID_HEIGHT && !normal_only)
//     {
//         return z;
//     }
//     return current_z;
// }

void MovementAction::SearchForBestPath(float x, float y, float z, float& modified_z, std::optional<PathGenerator>& best,
                                       int maxSearchCount, float step)
{
    constexpr int typeOk = PATHFIND_NORMAL | PATHFIND_INCOMPLETE;
    modified_z = INVALID_HEIGHT;
    auto const search = [&](PathGenerator& path, float ground)
    {
        path.SetCaller(pathCaller);
        path.SetPathCostLimit(wayBound);
        path.CalculatePath(x, y, ground);
    };
    float const nearZ = bot->GetMapHeight(x, y, z);
    bool const pointsGround = std::fabs(nearZ - z) < 0.5f;
    best.emplace(bot);
    search(*best, nearZ);
    // A search with no points (no ground found at the height asked for) is no way for a probe to be shorter than
    float min_length = best->GetPath().empty() ? std::numeric_limits<float>::max() : best->getPathLength();
    if (best->GetPathType() & typeOk)
    {
        modified_z = nearZ;
        if (pointsGround)
            return;
    }
    else if (wayBound > 0.0f && dtStatusDetail(best->GetSearchStatus(), DT_BUFFER_TOO_SMALL))
    {
        // The point's own ground is too far on foot, and another floor is not the point. Elsewhere the length of the
        // refused search is the straight line's, which no way of a probe would be shorter than
        if (pointsGround)
            return;
        min_length = std::numeric_limits<float>::max();
    }

    // The grounds above and below the point. One searched before has its answer already: the lookup from several
    // heights often finds the same floor
    std::vector<float> searched{nearZ};
    auto const probe = [&](float delta)
    {
        constexpr float SAME_GROUND = 0.05f;
        float const ground = bot->GetMapHeight(x, y, z + delta);
        if (ground == INVALID_HEIGHT || std::any_of(searched.begin(), searched.end(), [ground](float known)
                                                    { return std::fabs(known - ground) < SAME_GROUND; }))
            return;

        searched.push_back(ground);
        PathGenerator gen(bot);
        search(gen, ground);
        CountSearchProbe(pathCaller);
        if ((gen.GetPathType() & typeOk) && gen.getPathLength() < min_length)
        {
            min_length = gen.getPathLength();
            best.emplace(gen);
            modified_z = ground;
        }
    };
    int count = 1;
    for (float delta = step; count < maxSearchCount / 2 + 1; count++, delta += step)
        probe(delta);
    for (float delta = -step; count < maxSearchCount; count++, delta -= step)
        probe(delta);
}

void MovementAction::DoMovePoint(Unit* unit, float x, float y, float z, bool generatePath, bool backwards,
                                 PathGenerator const* way)
{
    if (!unit)
        return;

    MotionMaster* mm = unit->GetMotionMaster();
    if (!mm)
        return;

    // bot water collision correction
    if (unit->HasUnitMovementFlag(MOVEMENTFLAG_WATERWALKING) && unit->HasWaterWalkAura())
    {
        float gZ = unit->GetMapWaterOrGroundLevel(unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ());
        unit->UpdatePosition(unit->GetPositionX(), unit->GetPositionY(), gZ, false);
    }

    mm->Clear();
    if (backwards)
    {
        mm->MovePointBackwards(
            /*id*/ 0,
            /*coords*/ x, y, z,
            /*generatePath*/ generatePath,
            /*forceDestination*/ false);
        return;
    }
    else if (generatePath && unit == bot)
        OrderGroundPoint(*mm, *bot, x, y, z, FORCED_MOVEMENT_NONE, way);
    else if (airLine && unit == bot)
        CheckMountStateAction::OrderAirLine(bot, x, y, z);
    else
    {
        mm->MovePoint(
            /*id*/ 0,
            /*coords*/ x, y, z,
            /*forcedMovement*/ FORCED_MOVEMENT_NONE,
            /*speed*/ 0.f,
            /*orientation*/ 0.f,
            /*generatePath*/ generatePath,  // true => terrain path (2d mmap); false => straight spline (3d vmap)
            /*forceDestination*/ false);
    }
}

bool MovementAction::FightLayerOrders() const
{
    return botAI->steering && botAI->steering->fightArmed && !bot->GetVehicle() && !bot->GetTransport() &&
           !bot->IsInFlight() && !bot->IsInWater();
}

bool MovementAction::GrantFightRow(Steering::FightRow row, std::uint64_t anchorId)
{
    granted = false;
    // Steering's cannot-order facts: on a vehicle or a transport, in flight or in water the layer orders nothing
    if (!IsMovingAllowed() || bot->GetVehicle() || bot->GetTransport() || bot->IsInFlight() || bot->IsInWater() ||
        !Steering::FightAllow(botAI, row, true, anchorId))
        return false;
    granted = true;
    grantedRow = row;
    return true;
}

// The enemy the flee action leaves (VP4): the one the bot steps back from; for a melee bot or a tank, which has none
// and flees only when ordered to (the bridge), its target, unless that is an enemy player it does not perceive
static Unit* FleeEnemy(PlayerbotAI* botAI)
{
    if (Unit* const enemy = Steering::BackEnemy(botAI))
        return enemy;
    Unit* const target = botAI->GetAiObjectContext()->GetValue<Unit*>("current target")->Get();
    return IsHiddenEnemyPlayer(botAI->GetBot(), target) ? nullptr : target;
}

// FP2 (CF13g): in a fight the back row keeps the bot out of the enemy's reach while that gains something
// (FightPlaceRules: FightBack); outside one it runs as before
bool FleeAction::Execute(Event /*event*/)
{
    granted = false;
    Unit* enemy = FleeEnemy(botAI);
    if (!(enemy && GrantFightRow(Steering::FightRow::Back, 0)) &&
        !MoveAway(enemy, sPlayerbotAIConfig.FleeDistance, true))
        return false;

    // G3a: fleeRuns (both arms of a counted match)
    botAI->CountTactic(TacticCounter::FleeRuns);
    return true;
}

bool FleeAction::isUseful()
{
    // A test can leave the rule out on one side (Tune.h); on without a test
    if (!Tune::Value(botAI, Tune::Key::Flee, true))
        return false;

    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
        return false;

    Unit* enemy = FleeEnemy(botAI);
    return !enemy || bot->IsWithinMeleeRange(enemy) || Steering::HeldNear(bot, enemy);
}

namespace
{
void PruneFleeInfo(std::list<FleeInfo>& infoList)
{
    uint32 const curTS = getMSTime();
    while (!infoList.empty() && (infoList.size() > 10 || infoList.front().timestamp + 5000 < curTS))
        infoList.pop_front();
}
}  // namespace

Position MovementAction::BestPositionForMeleeToFlee(Position pos, float radius)
{
    Unit* currentTarget = AI_VALUE(Unit*, "current target");
    std::vector<CheckAngle> possibleAngles;
    if (currentTarget)
    {
        // Normally, move to left or right is the best position
        bool isTanking = (!currentTarget->isFrozen()
            && !currentTarget->HasRootAura()) && (currentTarget->GetVictim() == bot);
        float angle = bot->GetAngle(currentTarget);
        float angleLeft = angle + (float)M_PI / 2;
        float angleRight = angle - (float)M_PI / 2;
        possibleAngles.push_back({angleLeft, false});
        possibleAngles.push_back({angleRight, false});
        possibleAngles.push_back({angle, true});
        if (isTanking)
        {
            possibleAngles.push_back({angle + (float)M_PI, false});
            possibleAngles.push_back({bot->GetAngle(&pos) - (float)M_PI, false});
        }
    }
    else
    {
        float angleTo = bot->GetAngle(&pos) - (float)M_PI;
        possibleAngles.push_back({angleTo, false});
    }
    float farestDis = 0.0f;
    Position bestPos;
    for (CheckAngle& checkAngle : possibleAngles)
    {
        float angle = checkAngle.angle;
        std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");
        if (!CheckLastFlee(angle, infoList))
        {
            continue;
        }
        bool strict = checkAngle.strict;
        float fleeDis = std::min(radius + 1.0f, sPlayerbotAIConfig.FleeDistance);
        float dx = bot->GetPositionX() + cos(angle) * fleeDis;
        float dy = bot->GetPositionY() + sin(angle) * fleeDis;
        float dz = bot->GetPositionZ();
        if (!bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                            bot->GetPositionZ(), dx, dy, dz))
        {
            continue;
        }
        Position fleePos{dx, dy, dz};
        if (strict && currentTarget &&
            fleePos.GetExactDist(currentTarget) - currentTarget->GetCombatReach() >
                sPlayerbotAIConfig.TooCloseDistance &&
            bot->IsWithinMeleeRange(currentTarget))
        {
            continue;
        }
        if (pos.GetExactDist(fleePos) > farestDis)
        {
            farestDis = pos.GetExactDist(fleePos);
            bestPos = fleePos;
        }
    }
    if (farestDis > 0.0f)
    {
        return bestPos;
    }
    return Position();
}

Position MovementAction::BestPositionForRangedToFlee(Position pos, float radius)
{
    Unit* currentTarget = AI_VALUE(Unit*, "current target");
    std::vector<CheckAngle> possibleAngles;
    float angleToTarget = 0.0f;
    float angleFleeFromCenter = bot->GetAngle(&pos) - (float)M_PI;
    if (currentTarget)
    {
        // Normally, move to left or right is the best position
        angleToTarget = bot->GetAngle(currentTarget);
        float angleLeft = angleToTarget + (float)M_PI / 2;
        float angleRight = angleToTarget - (float)M_PI / 2;
        possibleAngles.push_back({angleLeft, false});
        possibleAngles.push_back({angleRight, false});
        possibleAngles.push_back({angleToTarget + (float)M_PI, true});
        possibleAngles.push_back({angleToTarget, true});
        possibleAngles.push_back({angleFleeFromCenter, true});
    }
    else
    {
        possibleAngles.push_back({angleFleeFromCenter, false});
    }
    float farestDis = 0.0f;
    Position bestPos;
    for (CheckAngle& checkAngle : possibleAngles)
    {
        float angle = checkAngle.angle;
        std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");
        if (!CheckLastFlee(angle, infoList))
        {
            continue;
        }
        bool strict = checkAngle.strict;
        float fleeDis = std::min(radius + 1.0f, sPlayerbotAIConfig.FleeDistance);
        float dx = bot->GetPositionX() + cos(angle) * fleeDis;
        float dy = bot->GetPositionY() + sin(angle) * fleeDis;
        float dz = bot->GetPositionZ();
        if (!bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                            bot->GetPositionZ(), dx, dy, dz))
        {
            continue;
        }
        Position fleePos{dx, dy, dz};
        if (strict && currentTarget &&
            fleePos.GetExactDist(currentTarget) - currentTarget->GetCombatReach() > sPlayerbotAIConfig.SpellDistance)
        {
            continue;
        }
        if (strict && currentTarget &&
            fleePos.GetExactDist(currentTarget) - currentTarget->GetCombatReach() <
                (sPlayerbotAIConfig.TooCloseDistance))
        {
            continue;
        }

        if (pos.GetExactDist(fleePos) > farestDis)
        {
            farestDis = pos.GetExactDist(fleePos);
            bestPos = fleePos;
        }
    }
    if (farestDis > 0.0f)
    {
        return bestPos;
    }
    return Position();
}

bool MovementAction::FleePosition(Position pos, float radius, uint32 minInterval)
{
    std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");

    if (!infoList.empty() && infoList.back().timestamp + minInterval > getMSTime())
        return false;

    Position bestPos;
    if (PlayerbotAI::IsMelee(bot))
    {
        bestPos = BestPositionForMeleeToFlee(pos, radius);
    }
    else
    {
        bestPos = BestPositionForRangedToFlee(pos, radius);
    }
    if (bestPos != Position())
    {
        if (MoveTo(bot->GetMapId(), bestPos.GetPositionX(), bestPos.GetPositionY(), bestPos.GetPositionZ(), false,
                   false, true, false, MovementPriority::MOVEMENT_COMBAT))
        {
            RecordFlee(pos, radius, bot->GetAngle(&bestPos));
            return true;
        }
    }
    return false;
}

void MovementAction::RecordFlee(Position const& pos, float radius, float angle)
{
    std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");
    PruneFleeInfo(infoList);
    infoList.push_back({pos, radius, angle, getMSTime()});
}

bool MovementAction::CheckLastFlee(float curAngle, std::list<FleeInfo>& infoList)
{
    uint32 curTS = getMSTime();
    curAngle = Position::NormalizeOrientation(curAngle);
    PruneFleeInfo(infoList);
    for (FleeInfo& info : infoList)
    {
        // more than 5 sec
        if (info.timestamp + 5000 < curTS)
        {
            continue;
        }
        float revAngle = Position::NormalizeOrientation(info.angle + M_PI);
        // angle too close
        if (FleeRules::HeadingsWithin(revAngle, curAngle, M_PI / 4))
        {
            return false;
        }
    }
    return true;
}

bool CombatFormationMoveAction::isUseful()
{
    if (getMSTime() - moveInterval < uint32(lastMoveTimer))
        return false;

    if (bot->GetCurrentSpell(CURRENT_CHANNELED_SPELL) != nullptr)
        return false;

    return true;
}

bool CombatFormationMoveAction::Execute(Event /*event*/)
{
    float dis = AI_VALUE(float, "disperse distance");
    if (dis <= 0.0f || (!bot->IsInCombat() && botAI->HasStrategy("stay", BotState::BOT_STATE_NON_COMBAT)) ||
        (bot->IsInCombat() && botAI->HasStrategy("stay", BotState::BOT_STATE_COMBAT)))
        return false;
    Player* playerToLeave = NearestGroupMember(dis);
    if (playerToLeave && bot->GetExactDist(playerToLeave) < dis)
    {
        if (FleePosition(playerToLeave->GetPosition(), dis))
        {
            lastMoveTimer = getMSTime();
        }
    }
    return false;
}

Position CombatFormationMoveAction::AverageGroupPos(float dis, bool ranged, bool self)
{
    float averageX = 0, averageY = 0, averageZ = 0;
    int cnt = 0;
    Group* group = bot->GetGroup();
    if (!group)
    {
        return Position();
    }
    // map chunks MC29: the members within the reach (ReachRule); a far one is beyond the distance below anyway
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!self && member == bot)
            continue;

        if (ranged && !PlayerbotAI::IsRanged(member))
            continue;

        if (!member->IsAlive() || member->GetMapId() != bot->GetMapId() || member->IsCharmed() ||
            ServerFacade::instance().GetDistance2d(bot, member) > dis)
            continue;

        averageX += member->GetPositionX();
        averageY += member->GetPositionY();
        averageZ += member->GetPositionZ();
    }
    averageX /= cnt;
    averageY /= cnt;
    averageZ /= cnt;
    return Position(averageX, averageY, averageZ);
}

float CombatFormationMoveAction::AverageGroupAngle(Unit* from, bool ranged, bool self)
{
    Group* group = bot->GetGroup();
    if (!from || !group)
    {
        return 0.0f;
    }
    // float average = 0.0f;
    float sumX = 0.0f;
    float sumY = 0.0f;
    int cnt = 0;
    // map chunks MC29: the members within the reach (ReachRule); a far one is beyond the distance below anyway
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!self && member == bot)
            continue;

        if (ranged && !PlayerbotAI::IsRanged(member))
            continue;

        if (!member->IsAlive() || member->GetMapId() != bot->GetMapId() || member->IsCharmed() ||
            ServerFacade::instance().GetDistance2d(bot, member) > sPlayerbotAIConfig.SightDistance)
            continue;

        cnt++;
        sumX += member->GetPositionX() - from->GetPositionX();
        sumY += member->GetPositionY() - from->GetPositionY();
    }
    if (cnt == 0)
        return 0.0f;

    // unnecessary division
    // sumX /= cnt;
    // sumY /= cnt;

    return atan2(sumY, sumX);
}

Position CombatFormationMoveAction::GetNearestPosition(std::vector<Position> const& positions)
{
    Position result;
    for (Position const& pos : positions)
    {
        if (bot->GetExactDist(pos) < bot->GetExactDist(result))
            result = pos;
    }
    return result;
}

Player* CombatFormationMoveAction::NearestGroupMember(float dis)
{
    float nearestDis = 10000.0f;
    Player* result = nullptr;
    Group* group = bot->GetGroup();
    if (!group)
    {
        return result;
    }
    // map chunks MC29: the members within the reach (ReachRule); a far one is beyond the distance below anyway
    for (Player* member : ReachRule::MembersInReach(bot))
    {
        if (!member->IsAlive() || member == bot || member->GetMapId() != bot->GetMapId() || member->IsCharmed() ||
            ServerFacade::instance().GetDistance2d(bot, member) > dis)
            continue;
        if (nearestDis > bot->GetExactDist(member))
        {
            result = member;
            nearestDis = bot->GetExactDist(member);
        }
    }
    return result;
}

// FP2 (CF13g): in a fight the place row turns the target away from the group (FightPlaceRules: FightPlace); outside
// one, and where the layer orders nothing, the bot moves as before
bool TankFaceAction::Execute(Event /*event*/)
{
    granted = false;
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    if (!bot->GetGroup())
        return false;

    if (!bot->IsWithinMeleeRange(target) || target->isMoving())
        return false;

    if (!AI_VALUE2(bool, "has aggro", "current target"))
        return false;

    float averageAngle = AverageGroupAngle(target, true);

    if (averageAngle == 0.0f)
        return false;

    float deltaAngle = Position::NormalizeOrientation(averageAngle - target->GetAngle(bot));
    if (deltaAngle > M_PI)
        deltaAngle -= 2.0f * M_PI;  // -PI..PI

    float tolerable = M_PI_2;

    if (fabs(deltaAngle) > tolerable)
        return false;

    if (GrantFightRow(Steering::FightRow::Place, target->GetGUID().GetRawValue()))
        return true;

    float goodAngle1 = Position::NormalizeOrientation(averageAngle + M_PI * 3 / 5);
    float goodAngle2 = Position::NormalizeOrientation(averageAngle - M_PI * 3 / 5);

    // if dist < bot->GetMeleeRange(target) / 2, target will move backward
    float dist = std::max(bot->GetExactDist(target), bot->GetMeleeRange(target) / 2) - bot->GetCombatReach() -
                 target->GetCombatReach();
    std::vector<Position> availablePos;
    float x, y, z;
    target->GetNearPoint(bot, x, y, z, 0.0f, dist, goodAngle1);
    if (bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                       bot->GetPositionZ(), x, y, z))
    {
        /// @todo: movement control now is a mess, prepare to rewrite
        std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");
        Position pos(x, y, z);
        float angle = bot->GetAngle(&pos);
        if (CheckLastFlee(angle, infoList))
        {
            availablePos.push_back(Position(x, y, z));
        }
    }
    target->GetNearPoint(bot, x, y, z, 0.0f, dist, goodAngle2);
    if (bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                       bot->GetPositionZ(), x, y, z))
    {
        std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");
        Position pos(x, y, z);
        float angle = bot->GetAngle(&pos);
        if (CheckLastFlee(angle, infoList))
        {
            availablePos.push_back(Position(x, y, z));
        }
    }
    if (availablePos.empty())
        return false;
    Position nearest = GetNearestPosition(availablePos);
    return MoveTo(bot->GetMapId(), nearest.GetPositionX(), nearest.GetPositionY(), nearest.GetPositionZ(), false, false,
                  false, true, MovementPriority::MOVEMENT_COMBAT);
}

bool RearFlankAction::isUseful()
{
    Unit const* target = GetTarget();
    if (!target)
        return false;

    // Need to double the front angle check to account for mirrored angle.
    bool inFront = target->HasInArc(2.f * minAngle, bot);
    // Rear check does not need to double this angle as the logic is inverted
    // and we are subtracting from 2pi.
    bool inRear = !target->HasInArc((2.f * M_PI) - maxAngle, bot);

    return inFront || inRear;
}

bool RearFlankAction::Execute(Event /*event*/)
{
    Unit const* target = GetTarget();
    if (!target)
        return false;

    float angle = frand(minAngle, maxAngle);
    float baseDistance = bot->GetMeleeRange(target) * 0.5f;
    Position leftFlank = target->GetPosition();
    Position rightFlank = target->GetPosition();
    Position* destination = nullptr;
    leftFlank.RelocatePolarOffset(angle, baseDistance + distance);
    rightFlank.RelocatePolarOffset(-angle, baseDistance + distance);

    if (bot->GetExactDist2d(leftFlank) < bot->GetExactDist2d(rightFlank))
    {
        destination = &leftFlank;
    }
    else
    {
        destination = &rightFlank;
    }

    return MoveTo(bot->GetMapId(), destination->GetPositionX(), destination->GetPositionY(),
                  destination->GetPositionZ(), false, false, false, true, MovementPriority::MOVEMENT_COMBAT);
}

Unit* BossRearFlankAction::GetTarget()
{
    return AI_VALUE2(Unit*, "find target", bossName);
}

bool DisperseSetAction::Execute(Event event)
{
    std::string const text = event.getParam();
    if (text == "disable")
    {
        RESET_AI_VALUE(float, "disperse distance");
        PlayerbotRepository::instance().Save(botAI);
        botAI->TellMasterNoFacing("Disable disperse");
        return true;
    }
    if (text == "enable" || text == "reset")
    {
        if (PlayerbotAI::IsMelee(bot))
        {
            SET_AI_VALUE(float, "disperse distance", DEFAULT_DISPERSE_DISTANCE_MELEE);
        }
        else
        {
            SET_AI_VALUE(float, "disperse distance", DEFAULT_DISPERSE_DISTANCE_RANGED);
        }
        PlayerbotRepository::instance().Save(botAI);
        float dis = AI_VALUE(float, "disperse distance");
        std::ostringstream out;
        out << "Enable disperse distance " << std::setprecision(2) << dis;
        botAI->TellMasterNoFacing(out.str());
        return true;
    }
    if (text == "increase")
    {
        float dis = AI_VALUE(float, "disperse distance");
        std::ostringstream out;
        if (dis <= 0.0f)
        {
            out << "Enable disperse first";
            botAI->TellMasterNoFacing(out.str());
            return true;
        }
        dis += 1.0f;
        SET_AI_VALUE(float, "disperse distance", dis);
        PlayerbotRepository::instance().Save(botAI);
        out << "Increase disperse distance to " << std::setprecision(2) << dis;
        botAI->TellMasterNoFacing(out.str());
        return true;
    }
    if (text == "decrease")
    {
        float dis = AI_VALUE(float, "disperse distance");
        dis -= 1.0f;
        if (dis <= 0.0f)
        {
            dis += 1.0f;
        }
        SET_AI_VALUE(float, "disperse distance", dis);
        PlayerbotRepository::instance().Save(botAI);
        std::ostringstream out;
        out << "Increase disperse distance to " << std::setprecision(2) << dis;
        botAI->TellMasterNoFacing(out.str());
        return true;
    }
    if (text.starts_with("set"))
    {
        float dis = -1.0f;
        ;
        sscanf(text.c_str(), "set %f", &dis);
        std::ostringstream out;
        if (dis < 0 || dis > 100.0f)
        {
            out << "Invalid disperse distance " << std::setprecision(2) << dis;
        }
        else
        {
            SET_AI_VALUE(float, "disperse distance", dis);
            PlayerbotRepository::instance().Save(botAI);
            out << "Set disperse distance to " << std::setprecision(2) << dis;
        }
        botAI->TellMasterNoFacing(out.str());
        return true;
    }
    std::ostringstream out;
    out << "Usage: disperse [enable | disable | increase | decrease | set {distance}]";
    float dis = AI_VALUE(float, "disperse distance");
    if (dis > 0.0f)
    {
        out << "(Current disperse distance: " << std::setprecision(2) << dis << ")";
    }
    botAI->TellMasterNoFacing(out.str());
    return true;
}

bool MoveToLootAction::TakeGiveUp()
{
    if (!walkLoot || !Steering::TakeBlocked(botAI, nullptr, nullptr, &walkPoint))
        return false;

    lootWatch = MoveToLootRules::Watch{};
    AI_VALUE(LootObjectStack*, "available loot")->DeferLoot(walkLoot, "walk");
    if (WorldLog::Active())
        EventLog::Emit(bot, EventLog::EventType::TravelLootDefer, "way_blocked", 0,
                       static_cast<int64>(walkLoot.GetRawValue()));
    if (AI_VALUE(LootObject, "loot target").guid == walkLoot)
        context->GetValue<LootObject>("loot target")->Set(LootObject());
    walkLoot.Clear();
    return true;
}

bool MoveToLootAction::Execute(Event /*event*/)
{
    LootObjectStack* availableLoot = AI_VALUE(LootObjectStack*, "available loot");
    // Asked before the quest order (relevance 7 against 3)
    if (TakeGiveUp())
        return false;

    if (availableLoot->HasInteraction() || bot->GetLootGUID())
    {
        lootWatch = MoveToLootRules::Watch{};
        return false;
    }

    LootObject loot = AI_VALUE(LootObject, "loot target");
    if (!loot.IsLootPossible(bot))
    {
        lootWatch = MoveToLootRules::Watch{};
        return false;
    }

    WorldObject* target = loot.GetWorldObject(bot);
    if (!target)
        return false;

    // Dropping a target defers it, so the next pickup chooses a closer reachable one
    auto const drop = [&](char const* why)
    {
        lootWatch = MoveToLootRules::Watch{};
        availableLoot->DeferLoot(loot.guid, "walk");
        if (WorldLog::Active())
            EventLog::Emit(bot, EventLog::EventType::TravelLootDefer, why, static_cast<uint32>(refusal),
                           static_cast<int64>(loot.guid.GetRawValue()));
        if (AI_VALUE(LootObject, "loot target").guid == loot.guid)
            context->GetValue<LootObject>("loot target")->Set(LootObject());
        return false;
    };

    // Economy EC57: the last refused move to this target goes with its drop (None: every move was ordered)
    if (lootWatch.target != loot.guid.GetRawValue())
        refusal = Refusal::None;

    // A target beyond its reach (the bot carried or walked away from it) is dropped before any path search (PN41)
    float const distance = bot->GetDistance(target);
    // A chest whose stay ended has lost its reach; "nearest loot" may not have looked since (AV.39)
    if (loot.chest)
        availableLoot->ChestStay();
    float const reach = availableLoot->Reach(loot.guid);
    bool const ownKill = MoveToLootRules::OwnKill(loot.guid.IsCreature(), reach);
    bool const steered = ownKill && Steering::Walks(botAI);
    if (MoveToLootRules::Beyond(distance, sPlayerbotAIConfig.LootDistance, reach, steered))
        return drop("beyond_reach");

    // World PvP WP67b: a player the bot keeps away from came to it meanwhile
    if (WorldPvp::LetsGoCovered(botAI, target))
        return drop("covered");

    // A target the bot is not getting closer to (blocked path, pulled elsewhere)
    if (MoveToLootRules::GiveUp(lootWatch, loot.guid.GetRawValue(), distance, getMSTime(),
                                sPlayerbotAIConfig.ContactDistance, loot.chest || ownKill, steered))
        return drop("no_progress");

    // EC57: the last refused move to this target stays noted for its drop when this look orders one
    Refusal const earlier = refusal;
    // Loot is worth no longer a way than an approach (PC.4)
    struct BoundScope
    {
        float& bound;
        BoundScope(float& b, float yards) : bound(b) { bound = yards; }
        ~BoundScope() { bound = 0.0f; }
    } const boundScope(wayBound, ::GoTo::ApproachBound(distance));

    // MoveNear may order no move at all (no point in sight), so the refusal read below is cleared first
    auto const ended = [&](bool moved)
    {
        if (moved)
        {
            LastMovement const& order = AI_VALUE(LastMovement&, "last movement");
            walkLoot = loot.guid;
            walkPoint.Relocate(order.lastMoveToX, order.lastMoveToY, order.lastMoveToZ);
            return MoveToLootRules::Order::Moved;
        }
        if (refusal == Refusal::Duplicate || refusal == Refusal::Waiting)
            return MoveToLootRules::Order::Walking;
        if (refusal == Refusal::Refused)
            return MoveToLootRules::Refused(steered);
        return refusal == Refusal::NoHeight ? MoveToLootRules::Order::NoWay : MoveToLootRules::Order::Held;
    };

    // One failed path search ends the walk round the target: an unreachable one costs a search, not nine (PN41)
    refusal = Refusal::None;
    MoveToLootRules::Next next = MoveToLootRules::AfterNear(
        ended(MoveNear(target, sPlayerbotAIConfig.ContactDistance, MovementPriority::MOVEMENT_NORMAL, 1)), reach);
    // A target passed by (GatherPassBy) is fetched from afar, where no point round it need be in sight (the way rounded
    // a rise): the path then goes to the target itself, which the bot saw when it was admitted (WR30)
    if (next == MoveToLootRules::Next::AskTarget)
    {
        refusal = Refusal::None;
        next = MoveToLootRules::AfterTarget(
            ended(MoveTo(target->GetMapId(), target->GetPositionX(), target->GetPositionY(), target->GetPositionZ())));
    }
    if (next == MoveToLootRules::Next::Drop)
        return drop("no_way");
    if (refusal == Refusal::None)
        refusal = earlier;
    return next == MoveToLootRules::Next::Walk;
}

bool MoveOutOfEnemyContactAction::Execute(Event /*event*/)
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    return MoveTo(target, sPlayerbotAIConfig.ContactDistance);
}

bool MoveOutOfEnemyContactAction::isUseful() { return AI_VALUE2(bool, "inside target", "current target"); }

bool SetFacingTargetAction::Execute(Event /*event*/)
{
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    if (bot->HasUnitState(UNIT_STATE_IN_FLIGHT))
        return true;

    botAI->Face(TurnGoal::At(target), TurnSnapSite::SetFacing);
    botAI->SetNextCheckDelay(sPlayerbotAIConfig.ReactDelay);
    return true;
}

// G2a: no use while a direction turn holds (blink back's 180 before its cast): at relevance 37 over blink back's 35 it
// turned the bot back at every check, so blink back never cast. The engine goes on to the next action then.
// 13e-polish: nor while the bot moves where the natural facing applies: its path sets the facing (the spline writes it
// back at the next update), so the snap was only an instant 180 there and back (the 13e verification run's snap tags:
// moving set facing); once the bot stands, the natural turn faces the target.
// FP7 (CF13g): nor while the layer's own fight order moves the bot: its move sets the facing, as the path's does
bool SetFacingTargetAction::isUseful()
{
    if (AI_VALUE2(bool, "facing", "current target") || NaturalDirectionTurnHolds(botAI) || Steering::FightMoves(botAI))
        return false;

    // The door turns nobody towards an enemy player the bot cannot see (VP24): the action would take every check for
    // nothing and keep the lower rows out
    if (IsHiddenEnemyPlayer(bot, AI_VALUE(Unit*, "current target")))
        return false;

    return !bot->isMoving() || !NaturalFacingHere(botAI, getMSTime());
}

bool SetFacingTargetAction::isPossible()
{
    if (bot->isFrozen() || bot->IsPolymorphed() || (bot->isDead() && !bot->HasPlayerFlag(PLAYER_FLAGS_GHOST)) ||
        bot->IsBeingTeleported() || bot->HasConfuseAura() || bot->IsCharmed() || bot->HasStunAura() ||
        bot->IsInFlight() || bot->HasUnitState(UNIT_STATE_LOST_CONTROL))
        return false;

    return true;
}

// FP2 (CF13g): in a fight the place row puts the bot behind the target (FightPlaceRules: FightPlace); outside one,
// and where the layer orders nothing, the bot moves as before
bool SetBehindTargetAction::Execute(Event /*event*/)
{
    granted = false;
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target)
        return false;

    if (target->GetVictim() == bot)
        return false;

    if (!bot->IsWithinMeleeRange(target) || target->isMoving())
        return false;

    float deltaAngle = Position::NormalizeOrientation(target->GetOrientation() - target->GetAngle(bot));
    if (deltaAngle > M_PI)
        deltaAngle -= 2.0f * M_PI;  // -PI..PI

    float tolerable = M_PI_2;

    if (fabs(deltaAngle) > tolerable)
        return false;

    if (GrantFightRow(Steering::FightRow::Place, target->GetGUID().GetRawValue()))
        return true;

    float goodAngle1 = Position::NormalizeOrientation(target->GetOrientation() + M_PI * 3 / 5);
    float goodAngle2 = Position::NormalizeOrientation(target->GetOrientation() - M_PI * 3 / 5);

    float dist = std::max(bot->GetExactDist(target), bot->GetMeleeRange(target) / 2) - bot->GetCombatReach() -
                 target->GetCombatReach();
    std::vector<Position> availablePos;
    float x, y, z;
    target->GetNearPoint(bot, x, y, z, 0.0f, dist, goodAngle1);
    if (bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                       bot->GetPositionZ(), x, y, z))
    {
        /// @todo: movement control now is a mess, prepare to rewrite
        std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");
        Position pos(x, y, z);
        float angle = bot->GetAngle(&pos);
        if (CheckLastFlee(angle, infoList))
        {
            availablePos.push_back(Position(x, y, z));
        }
    }
    target->GetNearPoint(bot, x, y, z, 0.0f, dist, goodAngle2);
    if (bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                       bot->GetPositionZ(), x, y, z))
    {
        std::list<FleeInfo>& infoList = AI_VALUE(std::list<FleeInfo>&, "recently flee info");
        Position pos(x, y, z);
        float angle = bot->GetAngle(&pos);
        if (CheckLastFlee(angle, infoList))
        {
            availablePos.push_back(Position(x, y, z));
        }
    }
    if (availablePos.empty())
        return false;
    Position nearest = GetNearestPosition(availablePos);
    return MoveTo(bot->GetMapId(), nearest.GetPositionX(), nearest.GetPositionY(), nearest.GetPositionZ(), false, false,
                  false, true, MovementPriority::MOVEMENT_COMBAT);
}

bool MoveOutOfCollisionAction::Execute(Event /*event*/)
{
    float angle = M_PI * 2000 / frand(1.f, 1000.f);
    float distance = sPlayerbotAIConfig.FollowDistance;
    return MoveTo(bot->GetMapId(), bot->GetPositionX() + cos(angle) * distance,
                  bot->GetPositionY() + sin(angle) * distance, bot->GetPositionZ());
}

bool MoveOutOfCollisionAction::isUseful()
{
    // do not avoid collision on vehicle
    if (botAI->IsInVehicle())
        return false;

    return AI_VALUE2(bool, "collision", "self target") &&
           botAI->GetAiObjectContext()->GetValue<GuidVector>("nearest friendly players")->Get().size() < 15;
}

bool MoveRandomAction::Execute(Event /*event*/)
{
    float distance = sPlayerbotAIConfig.TooCloseDistance + urand(10, 30);

    Map* map = bot->GetMap();
    for (int i = 0; i < 3; ++i)
    {
        float x = bot->GetPositionX();
        float y = bot->GetPositionY();
        float z = bot->GetPositionZ();
        float angle = (float)rand_norm() * static_cast<float>(M_PI);
        x += urand(0, distance) * cos(angle);
        y += urand(0, distance) * sin(angle);

        if (!bot->GetMap()->CheckCollisionAndGetValidCoords(bot, bot->GetPositionX(), bot->GetPositionY(),
                                                            bot->GetPositionZ(), x, y, z))
            continue;
        if (map->IsInWater(bot->GetPhaseMask(), x, y, z, bot->GetCollisionHeight()))
            continue;

        bool moved = MoveTo(bot->GetMapId(), x, y, z, false, false, false, true);
        if (moved)
            return true;
    }

    return false;
}

bool MoveRandomAction::isUseful() { return !AI_VALUE(GuidPosition, "rpg target"); }

bool MoveInsideAction::Execute(Event /*event*/) { return MoveInside(bot->GetMapId(), x, y, bot->GetPositionZ(), distance); }

bool RotateAroundTheCenterPointAction::Execute(Event /*event*/)
{
    uint32 next_point = GetCurrWaypoint();
    if (MoveTo(bot->GetMapId(), waypoints[next_point].first, waypoints[next_point].second, bot->GetPositionZ(), false,
               false, false, false, MovementPriority::MOVEMENT_COMBAT))
    {
        call_counters += 1;
        return true;
    }
    return false;
}

bool MoveFromGroupAction::Execute(Event event)
{
    float distance = atoi(event.getParam().c_str());
    if (!distance)
        distance = 20.0f;  // flee distance from config is too small for this
    return MoveFromGroup(distance);
}

bool MoveAwayFromCreatureAction::Execute(Event /*event*/)
{
    GuidVector targets = AI_VALUE(GuidVector, "nearest npcs");

    // Find all creatures with the specified Id
    std::vector<Unit*> creatures;
    for (auto const& guid : targets)
    {
        Unit* unit = botAI->GetUnit(guid);
        if (unit && (alive && unit->IsAlive()) && unit->GetEntry() == creatureId)
        {
            creatures.push_back(unit);
        }
    }

    if (creatures.empty())
    {
        return false;
    }

    // Search for a safe position
    const int directions = 8;
    const float increment = 3.0f;
    float bestX = bot->GetPositionX();
    float bestY = bot->GetPositionY();
    float bestZ = bot->GetPositionZ();
    float maxSafetyScore = -1.0f;

    for (int i = 0; i < directions; ++i)
    {
        float angle = (i * 2 * M_PI) / directions;
        for (float distance = increment; distance <= 30.0f; distance += increment)
        {
            float moveX = bot->GetPositionX() + distance * cos(angle);
            float moveY = bot->GetPositionY() + distance * sin(angle);
            float moveZ = bot->GetPositionZ();

            // Check creature distance constraints
            bool isSafeFromCreatures = true;
            float minCreatureDist = std::numeric_limits<float>::max();
            for (Unit* creature : creatures)
            {
                float dist = creature->GetExactDist2d(moveX, moveY);
                if (dist < range)
                {
                    isSafeFromCreatures = false;
                    break;
                }
                if (dist < minCreatureDist)
                {
                    minCreatureDist = dist;
                }
            }

            if (isSafeFromCreatures && bot->IsWithinLOS(moveX, moveY, moveZ))
            {
                // A simple safety score: the minimum distance to any creature. Higher is better.
                if (minCreatureDist > maxSafetyScore)
                {
                    maxSafetyScore = minCreatureDist;
                    bestX = moveX;
                    bestY = moveY;
                    bestZ = moveZ;
                }
            }
        }
    }

    // Move to the best position found
    if (maxSafetyScore > 0.0f)
    {
        return MoveTo(bot->GetMapId(), bestX, bestY, bestZ, false, false, false, false,
                      MovementPriority::MOVEMENT_COMBAT);
    }

    return false;
}

bool MoveAwayFromCreatureAction::isPossible() { return bot->CanFreeMove(); }

bool MoveAwayFromPlayerWithDebuffAction::Execute(Event /*event*/)
{
    Group* const group = bot->GetGroup();

    if (!group)
        return false;

    std::vector<Player*> debuffedPlayers;

    for (Player* player : ReachRule::MembersInReach(bot))
    {
        if (player && player->IsAlive() && player->HasAura(spellId))
        {
            debuffedPlayers.push_back(player);
        }
    }

    if (debuffedPlayers.empty())
    {
        return false;
    }

    // Search for a safe position
    const int directions = 8;
    const float increment = 3.0f;
    float bestX = bot->GetPositionX();
    float bestY = bot->GetPositionY();
    float bestZ = bot->GetPositionZ();
    float maxSafetyScore = -1.0f;

    for (int i = 0; i < directions; ++i)
    {
        float angle = (i * 2 * M_PI) / directions;
        for (float distance = increment; distance <= (range + 5.0f); distance += increment)
        {
            float moveX = bot->GetPositionX() + distance * cos(angle);
            float moveY = bot->GetPositionY() + distance * sin(angle);
            float moveZ = bot->GetPositionZ();

            // Check creature distance constraints
            bool isSafeFromDebuffedPlayer = true;
            float minDebuffedPlayerDistance = std::numeric_limits<float>::max();
            for (Unit* debuffedPlayer : debuffedPlayers)
            {
                float dist = debuffedPlayer->GetExactDist2d(moveX, moveY);
                if (dist < range)
                {
                    isSafeFromDebuffedPlayer = false;
                    break;
                }
                if (dist < minDebuffedPlayerDistance)
                {
                    minDebuffedPlayerDistance = dist;
                }
            }

            if (isSafeFromDebuffedPlayer && bot->IsWithinLOS(moveX, moveY, moveZ))
            {
                // A simple safety score: the minimum distance to any debuffed player. Higher is better.
                if (minDebuffedPlayerDistance > maxSafetyScore)
                {
                    maxSafetyScore = minDebuffedPlayerDistance;
                    bestX = moveX;
                    bestY = moveY;
                    bestZ = moveZ;
                }
            }
        }
    }

    // Move to the best position found
    if (maxSafetyScore > 0.0f)
    {
        return MoveTo(bot->GetMapId(), bestX, bestY, bestZ, false, false, false, false,
                      MovementPriority::MOVEMENT_COMBAT, true);
    }

    return false;
}

bool MoveAwayFromPlayerWithDebuffAction::isPossible() { return bot->CanFreeMove(); }
