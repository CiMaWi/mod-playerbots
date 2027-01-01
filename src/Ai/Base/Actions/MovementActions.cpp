/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "MovementActions.h"

#include <algorithm>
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
#include "EventWanted.h"
#include "FleeRules.h"
#include "G3D/Vector3.h"
#include "GameObject.h"
#include "GoToRules.h"
#include "GroupPlaces.h"
#include "JumpProbe.h"
#include "LastMovementValue.h"
#include "Log.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSplineInit.h"
#include "MoveSplineInitArgs.h"
#include "MovementGenerator.h"
#include "NaturalMove.h"
#include "NaturalTurn.h"
#include "NearMoveProbe.h"
#include "NearMoveRules.h"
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
#include "SetBehindRules.h"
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
#include "WaterWay.h"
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

// Whether the corner search found this way from the bot's place to that point
bool LeadsThere(PathGenerator const* way, Player const& bot, float x, float y, float z)
{
    constexpr float SAME_PLACE_SQ = 0.1f * 0.1f;
    return way && way->IsCornerSearch() && !(way->GetPathType() & PATHFIND_NOPATH) && way->GetPath().size() >= 2 &&
           bot.GetExactDistSq(way->GetStartPosition().x, way->GetStartPosition().y, way->GetStartPosition().z) <
               SAME_PLACE_SQ &&
           (way->GetPath().back() - G3D::Vector3(x, y, z)).squaredLength() < SAME_PLACE_SQ;
}

// Whether a part of the way is under water
bool Dives(PathGenerator const* way)
{
    return way && std::any_of(way->GetStretches().begin(), way->GetStretches().end(),
                              [](Acore::PathStretches::Stretch const& stretch)
                              { return stretch.kind == Acore::PathStretches::StretchKind::Dive; });
}

DiveRules::Search SaidOfWater(PathGenerator const& path)
{
    using Acore::WaterWay::Word;
    switch (path.GetCornerSearch().water)
    {
        case Word::Found:
            return DiveRules::Search::Found;
        case Word::NoDive:
        case Word::NoWater:
            return DiveRules::Search::Unknown;
        default:
            return DiveRules::Search::Refused;
    }
}

// In a running arena or battleground a jump goes before the walk where it is faster (jump-movement JM12b). The near
// move is asked for a place ahead on the way; without a way at hand for the point itself, when that is near. `held` is
// the number of the order that moved the bot until now.
bool OrderNearMove(PlayerbotAI& botAI, MotionMaster& mm, Player& bot, NearMoveRules::Place const& point,
                   PathGenerator const* way, uint32 held)
{
    static_assert(NearMoveRules::AHEAD_YARDS == Acore::NearMove::LINE_LENGTH);
    if (!bot.GetMap()->IsBattlegroundOrArena())
        return false;

    Battleground const* const battle = bot.GetBattleground();
    // While the steering layer walks the bot, it is its only mover
    if (!battle || battle->GetStatus() != STATUS_IN_PROGRESS || Steering::Walks(&botAI) ||
        !Acore::JumpArc::CrossesByArc(bot) || bot.IsMovementPreventedByCasting())
        return false;

    NearMoveRules::Place const here{bot.GetPositionX(), bot.GetPositionY(), bot.GetPositionZ()};
    float const price = bot.IsInCombat() ? Acore::NearMove::PRICE_FIGHT : Acore::NearMove::PRICE_CALM;
    NearMoveRules::Place goal = point;
    if (LeadsThere(way, bot, point.x, point.y, point.z))
    {
        NearMoveRules::Ahead const ahead = NearMoveRules::AheadOn(way->GetPath(), way->GetStretches());
        if (!NearMoveRules::MaySave(ahead, here, price))
            return false;
        goal = ahead.goal;
    }
    else if (NearMoveRules::Flat(here, point) > NearMoveRules::AHEAD_YARDS)
        return false;

    NearMoveRules::Asked& last = BotMotion::StoreOf(botAI).nearAsked;
    uint32 const now = getMSTime();
    if (!NearMoveRules::Asks(last, goal, here, held, now))
        return false;

    last = {goal, now, 0, {}};
    Acore::NearMove::Answer const answer = Acore::NearMove::Ask(bot, {goal.x, goal.y, goal.z}, 0.0f, price);
    if (answer.kind != Acore::NearMove::Kind::Jump || !mm.MoveNear(0, answer))
        return false;

    Acore::JumpArc::Trajectory const& arc = answer.arc.arc;
    last.order = mm.GetOrderNumber(MOTION_SLOT_ACTIVE);
    last.landing = {arc.landing.x, arc.landing.y, arc.landing.z};
    return true;
}

// Orders the bot to a point over the ground: the way at hand is walked when it leads there (pathing-cost PC4), its
// corners rounded (awareness AV9c) and its stretches with it; else the point generator searches its own
void OrderGroundPoint(PlayerbotAI& botAI, MotionMaster& mm, Player& bot, float x, float y, float z,
                      ForcedMovement forced, PathGenerator const* way)
{
    // A dive ends where the water boxes do, or afloat: up to some yards beside its point. A search of the point
    // generator's own would end there too, and would not know the limit this one was asked with
    G3D::Vector3 const end = Dives(way) ? way->GetPath().back() : G3D::Vector3(x, y, z);
    if (LeadsThere(way, bot, end.x, end.y, end.z))
    {
        Acore::PathStretches::Stretches stretches = way->GetStretches();
        Movement::PointsArray const rounded = Steering::RoundedWay(&bot, way->GetPath(), stretches);
        mm.MoveCornerWay(0, rounded, stretches, forced);
        BotMotion::NoteWay(botAI, bot, rounded);
    }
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

// What DoMovePoint made of the order to a place: that order, or a near move in its place. The bot goes on from the
// landing with its next order, and gets that no earlier: the walk to the take-off has an end of its own
BotMotionRules::Order MadeOf(PlayerbotAI& botAI, Unit const& mover, BotMotionRules::Order const& order)
{
    if (&mover != botAI.GetBot() || !botAI.motion)
        return order;

    NearMoveRules::Asked const& last = botAI.motion->nearAsked;
    if (!last.order || last.order != mover.GetMotionMaster()->GetOrderNumber(MOTION_SLOT_ACTIVE))
        return order;

    return BotMotionRules::NearMoveOrder(order.owner, last.landing, order.priority);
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
std::uint32_t NoteLaunch(PlayerbotAI* botAI, MovementAction& action, Unit const& mover, BotMotionRules::Order order)
{
    order.owner = BotMotionRules::Owner::Action;
    order.kind = action.WalkKind();
    return BotMotion::NoteLaunch(botAI, mover, order, action.getName());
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

    if (LaunchWaits(priority))
        return false;

    float speed = bot->GetSpeed(MOVE_RUN);
    MotionMaster& mm = *bot->GetMotionMaster();
    mm.Clear();
    mm.MoveJump(x, y, z, speed, speed, 1);
    std::uint32_t const launch =
        NoteLaunch(botAI, *this, *bot, PlaceOrder(BotMotionRules::Word::Jump, x, y, z, priority));
    LastMovement& last = AI_VALUE(LastMovement&, "last movement");
    last.Set(mapId, x, y, z, bot->GetOrientation(), 0.0f, priority);
    last.walk = launch;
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

    if (DiveRefusedLately(x, y, z, Acore::CornerPath::FIGHT_COST_BOUND_YARDS))
    {
        refusal = Refusal::Mesh;
        refusalDetail = PATHFIND_NOPATH;
        return false;
    }

    // Use standard PathGenerator to find a route.
    PathGenerator path(bot);
    AskBoundedPath(path, botAI->GetTravel(), target->GetGUID(), Acore::CornerPath::Caller::LineOfSight, x, y, z);
    KeepDiveRefusal(path, x, y, z, Acore::CornerPath::FIGHT_COST_BOUND_YARDS);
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

// Whether a bot in water can swim to the point in a straight line: nothing solid between, and water all along. The
// server finds no water inside the ground, so the bed that rises over the line ends it too, and so does air: a line up
// to a bank would carry the bot through the air.
bool SwimsStraight(Player const& bot, float x, float y, float z)
{
    constexpr float STEP_YARDS = 2.0f;
    // A bump of the bed that the feet pass over
    constexpr float BUMP_YARDS = 0.3f;

    Map& map = *bot.GetMap();
    uint32 const phase = bot.GetPhaseMask();
    float const height = bot.GetCollisionHeight();
    G3D::Vector3 const from(bot.GetPositionX(), bot.GetPositionY(), bot.GetPositionZ());
    G3D::Vector3 const line = G3D::Vector3(x, y, z) - from;
    // The body's middle, not the feet: they may touch the bed
    float const middle = height / 2.0f;
    if (!map.isInLineOfSight(from.x, from.y, from.z + middle, x, y, z + middle, phase, LINEOFSIGHT_ALL_CHECKS,
                             VMAP::ModelIgnoreFlags::Nothing))
        return false;

    // Fatigue water stays closed, but a bot that is in it may leave it
    bool const fromDark = bot.GetLiquidData().Flags & MAP_LIQUID_TYPE_DARK_WATER;
    auto const holds = [&](G3D::Vector3 const& at, float lift)
    {
        LiquidData const water = map.GetLiquidData(phase, at.x, at.y, at.z + lift, height, {});
        return (water.Status & MAP_LIQUID_STATUS_IN_CONTACT) &&
               (water.Flags & (MAP_LIQUID_TYPE_WATER | MAP_LIQUID_TYPE_OCEAN)) &&
               (fromDark || !(water.Flags & MAP_LIQUID_TYPE_DARK_WATER));
    };
    int const steps = std::max(1, static_cast<int>(std::ceil(line.length() / STEP_YARDS)));
    for (int step = 1; step <= steps; ++step)
    {
        G3D::Vector3 const at = from + line * (static_cast<float>(step) / steps);
        if (!holds(at, 0.0f) && !holds(at, BUMP_YARDS))
            return false;
    }
    return true;
}

// The row of an order refused under water: once a minute for one point, since the order comes again every tick
void NoteDiveRefused(PlayerbotAI& botAI, Player& bot, NearMoveRules::Place const& to, char const* word)
{
    constexpr uint32 AGAIN_MS = MINUTE * IN_MILLISECONDS;
    if (!EventLog::Wanted(EventLog::EventType::Motion))
        return;

    BotMotion::Store& store = BotMotion::StoreOf(botAI);
    uint32 const now = getMSTime();
    if (store.diveRefused && getMSTimeDiff(store.diveRefusedMs, now) < AGAIN_MS &&
        G3D::Vector3(to.x - store.diveRefused->x, to.y - store.diveRefused->y, to.z - store.diveRefused->z).length() <
            1.0f)
        return;

    store.diveRefused = to;
    store.diveRefusedMs = now;
    EventLog::Emit(&bot, EventLog::EventType::Motion, word, 0, static_cast<int64>(bot.GetExactDist(to.x, to.y, to.z)));
}
}  // namespace

char const* MovementAction::DiveRefusedLately(float x, float y, float z, float bound) const
{
    return BotMotion::StoreOf(*botAI).refusedDives.Held(bot->GetMapId(),
                                                        {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
                                                        {x, y, z}, swimLimit.has_value(), bound, getMSTime());
}

bool MovementAction::KeepDiveRefusal(PathGenerator const& path, float x, float y, float z, float bound)
{
    if (SaidOfWater(path) != DiveRules::Search::Refused)
        return false;

    bool const tooDear = path.GetCornerSearch().water == Acore::WaterWay::Word::TooLong;
    BotMotion::StoreOf(*botAI).refusedDives.Note(bot->GetMapId(),
                                                 {bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()},
                                                 {x, y, z}, swimLimit.has_value(), tooDear ? bound : 0.0f, getMSTime(),
                                                 Acore::WaterWay::RefusalOf(path.GetCornerSearch().water));
    // A bound of the caller's or the node limit is no word of the water
    if (char const* const word = Acore::WaterWay::RefusalOf(path.GetCornerSearch().water); *word)
        NoteDiveRefused(*botAI, *bot, {x, y, z}, word);
    return true;
}

DiveRules::Course MovementAction::CourseThroughWater(float x, float y, float z, bool botUnder, bool pointUnder,
                                                     std::optional<PathGenerator>& way)
{
    // To a point a stroke away the way is the line; it also leads to a point in water beside the boxes, where the
    // search's way ends short of it
    bool const isNear = bot->GetExactDist(x, y, z) <= static_cast<float>(Acore::WaterWay::BOX_REACH);
    auto const lineIsClear = [&] { return bot->IsInWater() && SwimsStraight(*bot, x, y, z); };
    if (isNear && lineIsClear())
        return DiveRules::Course::Line;

    if (DiveRefusedLately(x, y, z, wayBound))
        return DiveRules::Course::None;

    // A point over the ground or over the water is reached on it
    float const stand = pointUnder ? z : BotMotion::StandHeight(*bot, x, y, z);
    way.emplace(bot);
    way->SetCaller(pathCaller);
    way->SetPathCostLimit(wayBound);
    if (swimLimit)
        way->SetSwimLimits(*swimLimit, *swimLimit);
    way->CalculatePath(x, y, stand > INVALID_HEIGHT ? stand : z);
    lastSearch.pathType = way->GetPathType();
    lastSearch.nodeLimit = dtStatusDetail(way->GetSearchStatus(), DT_OUT_OF_NODES);
    KeepDiveRefusal(*way, x, y, z, wayBound);
    bool const bothUnder = botUnder && pointUnder;
    DiveRules::Course const course =
        DiveRules::Choose(SaidOfWater(*way), bothUnder, [&] { return !isNear && lineIsClear(); });
    if (course == DiveRules::Course::None && SaidOfWater(*way) == DiveRules::Search::Unknown)
        NoteDiveRefused(*botAI, *bot, {x, y, z}, "no_water");
    if (course != DiveRules::Course::Way)
        way.reset();
    return course;
}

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
        refusal = Refusal::Duplicate;
        return false;
    }
    if (LaunchWaits(priority))
    {
        refusal = Refusal::Waiting;
        return false;
    }

    // An action that goes on from walk to walk gives the next order a moment before the walk's end, so it does not stop
    uint32 const leadMs = lessDelay ? botAI->GetReactDelay() : 0;
    bool generatePath = !bot->IsFlying();
    // With the bot or the point under water the core's search leads through the water's boxes and over the floor. Water
    // without boxes is swum in a line, or not at all; with only one end under water the mesh still answers where no
    // line is clear: a way over the water, or from land to the shore. MoveTo asks for the way itself, for an exact
    // point too: the point generator could find none and leave the bot in place under its order.
    bool dives = false;
    bool refused = false;
    bool pointUnder = false;
    // A dive has its reason in the order's end; the way up for air (swimLimit) has none
    auto const noteDive = [&](PathGenerator const* way)
    {
        if (swimLimit)
            return;
        // A way at hand was not asked for its end yet
        bool const endUnder =
            pointUnder ||
            (way && Dives(way) && bot->GetMap()->IsUnderWater(bot->GetPhaseMask(), x, y, z, bot->GetCollisionHeight()));
        BotMotion::NoteDive(*botAI, *bot, way, endUnder);
    };
    std::optional<PathGenerator> best;
    if (generatePath && !ownWay && !bot->GetVehicle() && !bot->GetTransport())
    {
        bool const botUnder = Steering::UnderSurface(bot);
        pointUnder = bot->GetMap()->IsUnderWater(bot->GetPhaseMask(), x, y, z, bot->GetCollisionHeight());
        dives = botUnder || pointUnder;
        DiveRules::Course const course =
            dives ? CourseThroughWater(x, y, z, botUnder, pointUnder, best) : DiveRules::Course::Mesh;
        generatePath = course != DiveRules::Course::Line;
        refused = course == DiveRules::Course::None;
        if (refused && botUnder && pointUnder)
        {
            refusal = Refusal::DiveBlocked;
            return false;
        }
    }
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
            DoMovePoint(vehicleBase, x, y, z, generatePath, backwards);
            NoteWalk(*vehicleBase, mapId, x, y, z, priority, leadMs);
            return true;
        }
    }
    else if (!generatePath || (!dives && (exact_waypoint || disableMoveSplinePath)))
    {
        float distance = bot->GetExactDist(x, y, z);
        if (distance > 0.01f)
        {
            if (bot->IsSitState())
                bot->SetStandState(UNIT_STAND_STATE_STAND);

            // bot->CastStop();

            if (!swimLimit && ownWay && !BotMotion::BreathBeforeDive(*botAI, *bot, *ownWay))
            {
                refusal = Refusal::Waiting;
                return false;
            }
            DoMovePoint(bot, x, y, z, generatePath, backwards, ownWay);
            noteDive(ownWay);
            NoteWalk(*bot, mapId, x, y, z, priority, leadMs);
            return true;
        }
    }
    else
    {
        float modifiedZ = z;
        PathGenerator const* way = best ? &*best : ownWay;
        if (!way)
        {
            if (!refused)
            {
                SearchForBestPath(x, y, z, modifiedZ, best, sPlayerbotAIConfig.MaxMovementSearchTime);
                lastSearch.pathType = best->GetPathType();
                lastSearch.nodeLimit = dtStatusDetail(best->GetSearchStatus(), DT_OUT_OF_NODES);
            }
            if (refused || modifiedZ == INVALID_HEIGHT)
            {
                // No way on foot: in a running arena or battleground a jump can lead there, or off onto the main floor
                MotionMaster& mm = *bot->GetMotionMaster();
                NearMoveRules::Place const here{bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
                if (!OrderNearMove(*botAI, mm, *bot, NearMoveRules::Toward(here, {x, y, z}), nullptr,
                                   mm.GetOrderNumber(MOTION_SLOT_ACTIVE)))
                {
                    if (dives && !refused)
                        NoteDiveRefused(*botAI, *bot, {x, y, z}, "dive_blocked");
                    refusal = dives ? Refusal::DiveBlocked : Refusal::NoHeight;
                    return false;
                }

                if (bot->IsSitState())
                    bot->SetStandState(UNIT_STAND_STATE_STAND);
                NoteWalk(*bot, mapId, x, y, z, priority, leadMs);
                return true;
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

            if (!swimLimit && !BotMotion::BreathBeforeDive(*botAI, *bot, *way))
            {
                refusal = Refusal::Waiting;
                return false;
            }
            DoMovePoint(bot, x, y, modifiedZ, generatePath, backwards, way);
            noteDive(way);
            NoteWalk(*bot, mapId, x, y, modifiedZ, priority, leadMs);
            return true;
        }
    }

    refusal = Refusal::Here;
    return false;
}

// Tells the door and the "last movement" what MoveTo launched
void MovementAction::NoteWalk(Unit const& mover, uint32 mapId, float x, float y, float z, MovementPriority priority,
                              uint32 leadMs)
{
    BotMotionRules::Order order = PlaceOrder(BotMotionRules::Word::Move, x, y, z, priority);
    order.leadMs = leadMs;
    order.target = walkTarget;
    order = MadeOf(*botAI, mover, order);
    std::uint32_t const launch = NoteLaunch(botAI, *this, mover, order);
    LastMovement& last = AI_VALUE(LastMovement&, "last movement");
    last.Set(mapId, order.place.x, order.place.y, order.place.z, bot->GetOrientation(), 0.0f, priority);
    last.walk = launch;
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
    tooDeep = false;
    if (!IsMovingAllowed(target) || IsHiddenEnemyPlayer(bot, target))
        return false;

    struct TargetScope
    {
        std::uint64_t& named;
        TargetScope(std::uint64_t& walk, Unit const* unit) : named(walk) { named = unit->GetGUID().GetRawValue(); }
        ~TargetScope() { named = 0; }
    } const targetScope(walkTarget, target);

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

    // Over the search bound's range no approach is asked (pathing-2 PB47b): a target that fights neither the bot nor a
    // mate is dropped as invalid (CombatTarget::InvalidCause), and any other way that far is a trip's
    if (Acore::CornerPath::OverRange(bot->GetExactDist2d(tx, ty)))
    {
        refusal = Refusal::Range;
        return false;
    }

    if (char const* const word = DiveRefusedLately(tx, ty, tz, Acore::CornerPath::FIGHT_COST_BOUND_YARDS))
    {
        tooDeep = word == std::string_view(Acore::WaterWay::RefusalOf(Acore::WaterWay::Word::Deep));
        refusal = Refusal::Mesh;
        refusalDetail = PATHFIND_NOPATH;
        return false;
    }

    PathGenerator path(bot);
    AskBoundedPath(path, botAI->GetTravel(), target->GetGUID(), Acore::CornerPath::Caller::FightApproach, tx, ty, tz);
    KeepDiveRefusal(path, tx, ty, tz, Acore::CornerPath::FIGHT_COST_BOUND_YARDS);
    PathType type = path.GetPathType();
    if (!(type & FIGHT_WAY))
    {
        tooDeep = path.GetCornerSearch().water == Acore::WaterWay::Word::Deep;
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
    // last tracked move (IsWaitingForLastMove) once that move is RefreshMs old and the point moved more than
    // TRACK_REFRESH_YARDS; every other move waits for the walk
    if (tracked && IsWaitingForLastMove(MovementPriority::MOVEMENT_COMBAT))
    {
        LastMovement const& lastMove = AI_VALUE(LastMovement&, "last movement");
        renewsWalk =
            lastMove.msTime == botAI->GetTactics().GetTrackState().IssueMs &&
            lastMove.priority == MovementPriority::MOVEMENT_COMBAT &&
            TrackRefreshDue(nowMs, lastMove.msTime, lastMove.lastMoveShort.GetExactDist(endPos.x, endPos.y, endPos.z),
                            sPlayerbotAIConfig.NaturalTrack.RefreshMs);
    }
    bool const refreshed = renewsWalk;

    bool const skipWas = meshSkip;
    meshSkip = true;
    ownWay = &path;
    bool const moved = MoveTo(target->GetMapId(), endPos.x, endPos.y, endPos.z, false, false, false, false,
                              MovementPriority::MOVEMENT_COMBAT, true);
    renewsWalk = false;
    ownWay = nullptr;
    meshSkip = skipWas;
    if (moved)
        botAI->GetTravel().NoteMeshMove(meshKind == MeshMove::Kind::Other ? MeshMove::Kind::Follow : meshKind, meshType);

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
    // The approach that found no way through the water has asked the same a moment ago
    float const x = target->GetPositionX();
    float const y = target->GetPositionY();
    float const z = target->GetPositionZ();
    if (DiveRefusedLately(x, y, z, Acore::CornerPath::FIGHT_COST_BOUND_YARDS))
        return false;

    PathGenerator path(bot);
    AskBoundedPath(path, botAI->GetTravel(), target->GetGUID(), Acore::CornerPath::Caller::FightApproach, x, y, z);
    KeepDiveRefusal(path, x, y, z, Acore::CornerPath::FIGHT_COST_BOUND_YARDS);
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

bool MovementAction::IsDuplicateMove(float x, float y, float z)
{
    LastMovement const& lastMove = *context->GetValue<LastMovement&>("last movement");
    if (!BotMotionRules::RepeatsWithin(lastMove.msTime, sPlayerbotAIConfig.MaxWaitForMove, getMSTime()) ||
        lastMove.lastMoveShort.GetExactDist(x, y, z) > 0.01f)
        return false;

    // LI27h: a walk that a cast or an item use cut short goes on once its order counts as new, and no event tells that
    if (!bot->isMoving())
        botAI->Waits(lastMove.msTime, sPlayerbotAIConfig.MaxWaitForMove + 1, BotEvents::Due::Move);
    return true;
}

bool MovementAction::IsWaitingForLastMove(MovementPriority priority)
{
    return BotMotion::WaitsForLast(botAI, *context->GetValue<LastMovement&>("last movement"), priority);
}

bool MovementAction::LaunchWaits(MovementPriority priority)
{
    return BotMotion::LaunchWaits(botAI, *context->GetValue<LastMovement&>("last movement"), priority, renewsWalk);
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
        const bool wantsFly = bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura();
        const bool canWaterWalk = bot->HasWaterWalkAura();
        const bool isMasterFlying = master ? master->HasUnitMovementFlag(MOVEMENTFLAG_FLYING) : true;
        const bool isMasterSwimming = master ? master->HasUnitMovementFlag(MOVEMENTFLAG_SWIMMING) : true;
        const bool isFlying = bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING);
        const bool isWaterWalking = bot->HasUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
        const bool hasGravityDisabled = bot->HasUnitMovementFlag(MOVEMENTFLAG_DISABLE_GRAVITY);
        // A follower flies when its leader does; a fly aura without a mount (an encounter's) lifts the bot where it is
        const bool ownFlyer = !master && bot->HasIncreaseMountedFlightSpeedAura();
        const TravelLegs::FlyFlag ownFlag =
            TravelLegs::FlyFlagOf(isFlying, airLine, !bot->movespline->Finalized(), bot->GetPositionZ(), gZ);
        bool movementFlagsUpdated = false;

        // handle water walking (fragile logic do not alter without testing every detail, animation and transition);
        // the server keeps the swimming state
        if (liquidState != LIQUID_MAP_NO_WATER && !isFlying)
        {
            if (canWaterWalk && !isMasterSwimming && !isWaterWalking)
            {
                bot->AddUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
                movementFlagsUpdated = true;
            }
            else if ((!canWaterWalk || isMasterSwimming) && isWaterWalking)
            {
                bot->RemoveUnitMovementFlag(MOVEMENTFLAG_WATERWALKING);
                movementFlagsUpdated = true;
            }
        }

        // reset when not around water while water walking
        if (liquidState == LIQUID_MAP_NO_WATER && isWaterWalking)
        {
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
    if (Steering::RefusesOrder(botAI, WalkKind(), getName()))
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

    if (std::optional<BotMotion::AboveHold> const hold = BotMotion::HoldAbove(*botAI, *bot, *target))
    {
        std::optional<Position> const& to = hold->goTo;
        return to && MoveTo(bot->GetMapId(), to->GetPositionX(), to->GetPositionY(), to->GetPositionZ(), false, false,
                            false, true);
    }

    bot->HandleEmoteCommand(0);

    if (bot->IsSitState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);

    bot->CastStop();

    // AI_VALUE(LastMovement&, "last movement").Set(target);
    ClearIdleState();

    // The follow under way goes on: ordered anew at each check, it would search its way anew each time
    BotMotionRules::Order const order = UnitOrder(BotMotionRules::Word::Follow, target, distance, angle);
    if (BotMotion::FollowGoesOn(botAI, order, bot->GetDistance(target) <= distance + CONTACT_DISTANCE))
        return true;

    BotMotion::HoldForWalk(botAI, AI_VALUE(LastMovement&, "last movement"));
    if (bot->GetMotionMaster()->GetCurrentMovementGeneratorType() != FOLLOW_MOTION_TYPE)
        bot->GetMotionMaster()->Clear();

    bot->GetMotionMaster()->MoveFollow(target, distance, angle);
    NoteLaunch(botAI, *this, *bot, order);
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

        BotMotion::HoldForWalk(botAI, AI_VALUE(LastMovement&, "last movement"));
        // vehicle->GetMotionMaster()->Clear();
        vehicle->GetBase()->GetMotionMaster()->MoveChase((Unit*)obj, 30.0f);
        NoteLaunch(botAI, *this, *vehicle->GetBase(), UnitOrder(BotMotionRules::Word::Chase, obj, 30.0f, 0.0f));
        return true;
    }

    UpdateMovementState();

    if (!bot->IsStandState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);

    bot->CastStop();

    BotMotion::HoldForWalk(botAI, AI_VALUE(LastMovement&, "last movement"));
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
        .Wait(WorldPosition(bot), static_cast<uint32>(std::max(delayMillis, 0.0f)), MovementPriority::MOVEMENT_FORCED);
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

        // The bed under deep water is no place to stand on
        if (bot->GetMap()->IsUnderWater(bot->GetPhaseMask(), x, y, z, bot->GetCollisionHeight()))
            continue;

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
    float const nearZ = BotMotion::StandHeight(*bot, x, y, z);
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
        float const ground = BotMotion::StandHeight(*bot, x, y, z + delta);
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

    // bot water collision correction, not from under the surface: it swims up as any other
    if (unit->HasUnitMovementFlag(MOVEMENTFLAG_WATERWALKING) && unit->HasWaterWalkAura() && !unit->IsUnderWater())
    {
        float gZ = unit->GetMapWaterOrGroundLevel(unit->GetPositionX(), unit->GetPositionY(), unit->GetPositionZ());
        unit->UpdatePosition(unit->GetPositionX(), unit->GetPositionY(), gZ, false);
    }

    uint32 const held = mm->GetOrderNumber(MOTION_SLOT_ACTIVE);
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
    {
        if (!OrderNearMove(*botAI, *mm, *bot, {x, y, z}, way, held))
            OrderGroundPoint(*botAI, *mm, *bot, x, y, z, FORCED_MOVEMENT_NONE, way);
    }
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
           !bot->IsInFlight() && !Steering::UnderUncharted(bot);
}

std::optional<bool> MovementAction::GrantFightRow(Steering::FightRow row, std::uint64_t anchorId)
{
    granted = false;
    // Steering's cannot-order facts: on a vehicle or a transport, in flight or in water without boxes the layer
    // orders nothing
    if (!IsMovingAllowed() || bot->GetVehicle() || bot->GetTransport() || bot->IsInFlight() ||
        Steering::UnderUncharted(bot) || !Steering::FightAllow(botAI, row, true, anchorId))
        return std::nullopt;
    switch (Steering::FightMover(botAI, row))
    {
        case FightPlaceRules::Mover::Path:
            return PathForFightRow(row);
        case FightPlaceRules::Mover::Nobody:
            return false;
        case FightPlaceRules::Mover::Layer:
            break;
    }
    granted = true;
    grantedRow = row;
    return true;
}

bool MovementAction::PathForFightRow(Steering::FightRow row)
{
    std::optional<PathGenerator> path;
    auto const reachable = [&](SteeringRules::Point3 at, std::uint64_t targetId)
    {
        float z = at.z;
        bot->UpdateAllowedPositionZ(at.x, at.y, z);
        if (DiveRefusedLately(at.x, at.y, z, Acore::CornerPath::FIGHT_COST_BOUND_YARDS))
            return false;
        if (Unit const* const target = targetId ? ObjectAccessor::GetUnit(*bot, ObjectGuid(targetId)) : nullptr;
            target && !Steering::SeesFromPoint(bot, at.x, at.y, z, target, Steering::ActsByCast(bot, target)))
            return false;
        path.emplace(bot);
        AskBoundedPath(*path, botAI->GetTravel(), bot->GetTarget(), Acore::CornerPath::Caller::FightApproach, at.x,
                       at.y, z);
        KeepDiveRefusal(*path, at.x, at.y, z, Acore::CornerPath::FIGHT_COST_BOUND_YARDS);
        // The whole way, no long one round, and none into the reach of a creature that is not in the fight
        return path->GetPathType() == PATHFIND_NORMAL && path->getPathLength() <= FightPlaceRules::FAR_YARDS &&
               !Steering::FightWayWakes(botAI, path->GetPath());
    };
    if (!Steering::FightRowPoint(botAI, row, reachable))
        return false;
    G3D::Vector3 const end = path->GetPath().back();
    Steering::FightPathMoving(botAI, true);
    bool const skipWas = meshSkip;
    meshSkip = true;
    ownWay = &*path;
    bool const moved = MoveTo(bot->GetMapId(), end.x, end.y, end.z, false, false, false, false,
                              MovementPriority::MOVEMENT_COMBAT, true);
    ownWay = nullptr;
    meshSkip = skipWas;
    Steering::FightPathMoving(botAI, false, moved, true);
    if (moved)
        botAI->GetTravel().NoteMeshMove(meshKind == MeshMove::Kind::Other ? MeshMove::Kind::Follow : meshKind,
                                        path->GetPathType());
    return moved;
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
    std::optional<bool> const answer = enemy ? GrantFightRow(Steering::FightRow::Back, 0) : std::nullopt;
    if (!(answer ? *answer : MoveAway(enemy, sPlayerbotAIConfig.FleeDistance, true)))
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
    while (!infoList.empty() && (infoList.size() > 10 || FleeRules::Forgotten(infoList.front().timestamp, curTS)))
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

    if (!infoList.empty() && FleeRules::TooSoon(infoList.back().timestamp, minInterval, getMSTime()))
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
        if (FleeRules::Forgotten(info.timestamp, curTS))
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

    if (std::optional<bool> const answer = GrantFightRow(Steering::FightRow::Place, target->GetGUID().GetRawValue()))
        return *answer;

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

void MoveToLootAction::ForgetWalk()
{
    WalkWatch::Drop(lootWatch);
    lootGoal.Clear();
}

bool MoveToLootAction::TakeGiveUp()
{
    if (!walkLoot)
        return false;
    char const* why = "way_blocked";
    // After a fight for the way the chest is tried again (PQ.2): the creature no longer shuts it. One whose way is
    // waited for or shut is left for the stay
    bool comesBack = false;
    if (!Steering::WalkBlocked(botAI, walkLaunch))
    {
        Steering::WayHeld const held = Steering::WayHeldOf(botAI, walkPoint, walkMs);
        if (!MoveToLootRules::GivesWay(!walkLoot.IsGameObject(), held.waits, held.fought))
            return false;
        comesBack = !held.waits;
        why = held.waits ? "way_waits" : "way_fought";
        Steering::LeaveWalk(botAI, walkPoint);
    }

    // The layer stopped the walk: its order runs no more, so the next one need not wait for it
    LastMovement& order = AI_VALUE(LastMovement&, "last movement");
    order.Release();
    order.msTime = 0;
    ForgetWalk();
    AI_VALUE(LootObjectStack*, "available loot")->DeferLoot(walkLoot, comesBack ? std::string_view() : "walk");
    if (WorldLog::Active())
        EventLog::Emit(bot, EventLog::EventType::TravelLootDefer, why, 0,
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
        ForgetWalk();
        return false;
    }

    LootObject loot = AI_VALUE(LootObject, "loot target");
    if (!loot.IsLootPossible(bot))
    {
        ForgetWalk();
        return false;
    }

    WorldObject* target = loot.GetWorldObject(bot);
    if (!target)
        return false;

    // Dropping a target defers it, so the next pickup chooses a closer reachable one
    auto const drop = [&](char const* why)
    {
        ForgetWalk();
        availableLoot->DeferLoot(loot.guid, "walk");
        if (WorldLog::Active())
            EventLog::Emit(bot, EventLog::EventType::TravelLootDefer, why, static_cast<uint32>(refusal),
                           static_cast<int64>(loot.guid.GetRawValue()));
        if (AI_VALUE(LootObject, "loot target").guid == loot.guid)
            context->GetValue<LootObject>("loot target")->Set(LootObject());
        return false;
    };

    // Economy EC57: the last refused move to this target goes with its drop (None: every move was ordered)
    if (lootGoal != loot.guid)
    {
        lootGoal = loot.guid;
        refusal = Refusal::None;
    }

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

    // A target whose way gets no shorter is given up, by the walk's record (WalkRules.h, 5 s of the walk's own time: a
    // fight, a rest, the layer's lead or other ticks in between stand the clock, consolidation-5 CN.125). At the target
    // the walk is over
    if (distance <= sPlayerbotAIConfig.ContactDistance + MoveToLootRules::REACHED_MARGIN_YARDS)
        WalkWatch::Drop(lootWatch);
    else
    {
        WalkWatch::Walk seen;
        seen.kind = WalkRules::Kind::Loot;
        seen.goal = WalkWatch::GoalAt(loot.guid, *target);
        seen.who = WalkWatch::WhoHas(botAI, getMSTime());
        seen.rest = [](PlayerbotAI*, Player const&, BotMotionRules::Place const& end, BotMotionRules::Place const& goal)
        { return std::hypot(end.x - goal.x, end.y - goal.y, end.z - goal.z); };
        seen.gaps = true;
        WalkRules::Result const walked = WalkWatch::Look(lootWatch, botAI, seen);
        if (walked == WalkRules::Result::Stalled || walked == WalkRules::Result::NoWay)
            return drop("no_progress");
    }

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
            if (walkLoot != loot.guid)
                walkMs = getMSTime();
            walkLoot = loot.guid;
            walkPoint.Relocate(order.lastMoveToX, order.lastMoveToY, order.lastMoveToZ);
            walkLaunch = Steering::HearsBlocked(botAI);
            return MoveToLootRules::Order::Moved;
        }
        if (refusal == Refusal::Duplicate || refusal == Refusal::Waiting)
            return MoveToLootRules::Order::Walking;
        if (refusal == Refusal::Refused)
            return MoveToLootRules::Refused(steered);
        return FoundNoWay() ? MoveToLootRules::Order::NoWay : MoveToLootRules::Order::Held;
    };

    // The trip goes on by itself once the bot has no loot target
    struct RenewScope
    {
        bool& renews;
        RenewScope(bool& r, bool on) : renews(r) { renews = on; }
        ~RenewScope() { renews = false; }
    } const renewScope(renewsWalk, MoveToLootRules::TakesTripWalk(botAI->GetTravel().Trip(), walkLoot == loot.guid));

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
    Unit* const target = AI_VALUE(Unit*, "current target");
    if (IsHiddenEnemyPlayer(bot, target))
        return false;

    // A turn under way to the target goes on by itself (NaturalTurnRunsTo)
    if (NaturalTurnRunsTo(botAI, target))
        return false;

    return !bot->isMoving() || !sPlayerbotAIConfig.NaturalFacing.Enable;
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
bool CanGoBehindTarget(Player* bot, Unit* target)
{
    float const facing = Position::NormalizeOrientation(target->GetOrientation() - target->GetAngle(bot));
    return SetBehindRules::CanGoBehind(target->GetVictim() == bot, bot->IsWithinMeleeRange(target), target->isMoving(),
                                       facing);
}

bool SetBehindTargetAction::Execute(Event /*event*/)
{
    granted = false;
    Unit* target = AI_VALUE(Unit*, "current target");
    if (!target || !CanGoBehindTarget(bot, target))
        return false;

    if (std::optional<bool> const answer = GrantFightRow(Steering::FightRow::Place, target->GetGUID().GetRawValue()))
        return *answer;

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
