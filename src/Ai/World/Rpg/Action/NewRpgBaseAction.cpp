/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "NewRpgBaseAction.h"

#include <cmath>
#include <optional>
#include <vector>

#include "BotKind.h"
#include "BotMotion.h"
#include "BotTravel.h"
#include "BroadcastHelper.h"
#include "ChatHelper.h"
#include "CheckMountStateAction.h"
#include "Creature.h"
#include "EventLog.h"
#include "G3D/Vector2.h"
#include "GameObject.h"
#include "GatherNodeMgr.h"
#include "GossipDef.h"
#include "GridTerrainData.h"
#include "GroundRules.h"
#include "IVMapMgr.h"
#include "MapCollisionData.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NearMoveProbe.h"
#include "NewRpgHelpers.h"
#include "NewRpgInfo.h"
#include "NewRpgOutdoorPvP.h"
#include "NewRpgStatusEnd.h"
#include "NewRpgStrategy.h"
#include "Object.h"
#include "ObjectAccessor.h"
#include "ObjectDefines.h"
#include "ObjectGuid.h"
#include "ObjectMgr.h"
#include "OutdoorPvPMgr.h"
#include "PathGenerator.h"
#include "PlannerService.h"
#include "Player.h"
#include "PlayerbotAI.h"
#include "PlayerbotAIConfig.h"
#include "PlayerbotTextMgr.h"
#include "Playerbots.h"
#include "Position.h"
#include "QuestDef.h"
#include "QuestLevelRules.h"
#include "QuestPackets.h"
#include "Random.h"
#include "RandomPlayerbotMgr.h"
#include "RouteRules.h"
#include "RpgNavMeshSnap.h"
#include "SharedDefines.h"
#include "Spell.h"
#include "StartingHistoryRules.h"
#include "StatsWeightCalculator.h"
#include "Steering.h"
#include "TestConstraints.h"
#include "Timer.h"
#include "TravelGraph.h"
#include "TravelLegRules.h"
#include "TravelMgr.h"
#include "TravelProgress.h"
#include "TravelWalkRules.h"
#include "Upkeep.h"
#include "UpkeepRules.h"
#include "WorldLog.h"
#include "WorldLogStatus.h"
#include "WorldTravelRules.h"

namespace
{
uint32 constexpr HEARTHSTONE_CAST_SPELL = 8690;  // the stone's spell (NewRpgRoute.cpp's HEARTHSTONE_SPELL)
float constexpr SNAP_LIFT_YARDS = 0.5f;          // the short move ends this far over the floor

// Whether the bot stands at a live off_mesh spot: a recovery that left it there is not asked again while it lives
bool AtLiveOffMeshSpot(Player* bot, PlayerbotAI* botAI)
{
    WorldTravel::SightPoint const here{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    return FailedAttempts::StartRefusedBy(botAI->GetTravel().Failures(), here, getMSTime(), false) == "off_mesh";
}
}  // namespace

bool NewRpgBaseAction::BotOffMesh()
{
    if (bot->IsInWater() || bot->IsFlying() || bot->GetTransport() ||
        bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR | MOVEMENTFLAG_ONTRANSPORT))
        return false;

    float x = bot->GetPositionX();
    float y = bot->GetPositionY();
    float z = bot->GetPositionZ();
    // Lava and slime count: a walk starts from there, out by the nearest shore (PathGenerator, PB57c)
    return NavMeshSnap::Nearest(bot->GetMap(), x, y, z, WorldTravel::OFF_MESH_ACROSS_YARDS,
                                WorldTravel::OFF_MESH_VERTICAL_YARDS,
                                NAV_GROUND | NAV_WATER | NAV_MAGMA | NAV_SLIME) == NavMeshSnap::Result::None;
}

bool NewRpgBaseAction::GetToGround(Ground::Origin origin, uint32 tripId)
{
    Ground::Memo& memo = botAI->GetTravel().GroundMemo();
    uint32 const now = getMSTime();
    Ground::State state;
    state.skip = !bot->IsAlive() || bot->IsInCombat() || bot->IsInFlight() || bot->GetTransport() ||
                 bot->GetVehicle() || bot->IsInWater() ||
                 bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR | MOVEMENTFLAG_ONTRANSPORT);
    state.moving = !bot->movespline->Finalized();
    Ground::Gate const gate = Ground::GateOf(state, memo, origin, now);
    if (gate != Ground::Gate::Read)
        return gate == Ground::Gate::Wait;
    state.flyingMount = bot->IsMounted() && (bot->HasIncreaseMountedFlightSpeedAura() || bot->HasFlyAura());
    state.flyingFlag = bot->HasUnitMovementFlag(MOVEMENTFLAG_FLYING | MOVEMENTFLAG_DISABLE_GRAVITY);
    state.bot = {bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    auto const [groundZ, waterZ] = CheckMountStateAction::FloorBelow(bot);
    state.groundZ = groundZ;
    state.waterZ = waterZ;
    // The nearest walkable polygon in the walk's start box and its surface's height there (Decide asks StandsOn)
    auto const meshAt = [this]() -> Ground::MeshRead
    {
        if (bot->IsInWater() || bot->IsFlying() || bot->GetTransport() ||
            bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR | MOVEMENTFLAG_ONTRANSPORT))
            return {};  // Unknown: not a standing bot's question
        return CheckMountStateAction::MeshUnder(bot);
    };
    Ground::Step const step = Ground::Decide(state, memo, origin, now, meshAt);
    switch (step.act)
    {
        case Ground::Act::Descend:
            // Straight down on the flying mount, as a failed fly leg's descent (FlyDown; no path in the air)
            FlyTo(step.target.mapId, step.target.x, step.target.y, step.target.z);
            break;
        case Ground::Act::Fall:
            // The flight's leftovers go first (a dismount in the air can leave the flags); a ground mount is kept
            if (state.flyingMount || state.flyingFlag)
                CheckMountStateAction::LandAndDismount(bot);
            else
                CheckMountStateAction::FallToFloor(bot, "ground");
            break;
        case Ground::Act::Land:
            CheckMountStateAction::LandAndDismount(bot);
            break;
        default:
            break;
    }
    if (step.row)
    {
        std::string const reason = std::string(Ground::ActWord(step.act)) + ":" + Ground::OriginWord(origin);
        LOG_INFO("playerbots",
                 "[Route] {} grounded ({}) {:.0f} yd above the floor in area {} at ({:.0f}, {:.0f}, {:.0f})",
                 bot->GetName(), reason, step.height, bot->GetAreaId(), bot->GetPositionX(), bot->GetPositionY(),
                 bot->GetPositionZ());
        WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "grounded", reason, step.height, {}, tripId);
    }
    return Ground::Holds(step.act);
}

bool NewRpgBaseAction::CastHearth(char const*& refusal, float& castResult)
{
    refusal = nullptr;
    castResult = 0.0f;
    bool const flying = bot->IsFlying() || bot->IsInFlight();
    if (botAI->DoSpecificAction("hearthstone", Event(), true))
        return true;

    WorldTravel::HearthState state;
    state.alive = bot->IsAlive();
    state.stone = bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1, false);
    state.inCombat = bot->IsInCombat();
    state.battleground = bot->InBattleground();
    state.flying = flying;
    state.mounted = bot->IsMounted();
    state.flightForm = bot->GetShapeshiftForm() == FORM_FLIGHT || bot->GetShapeshiftForm() == FORM_FLIGHT_EPIC;
    state.moving = bot->isMoving();
    state.carrying = NewRpgOutdoorPvpAction::Carries(bot);
    state.cooldown = bot->GetSpellHistory()->HasCooldown(HEARTHSTONE_CAST_SPELL);
    refusal = WorldTravel::HearthRefusalWord(state);
    // Only for a refusal nothing above explains: the core's own check names it (as PlayerbotAI::CanCastSpell asks it)
    SpellInfo const* info = sSpellMgr->GetSpellInfo(HEARTHSTONE_CAST_SPELL);
    if (std::string_view(refusal) == "cast_failed" && info)
    {
        Spell* spell = new Spell(bot, info, TRIGGERED_IGNORE_POWER_AND_REAGENT_COST);
        spell->m_targets.SetUnitTarget(bot);
        spell->m_CastItem = bot->GetItemByEntry(StartingHistory::ITEM_HEARTHSTONE);
        castResult = static_cast<float>(spell->CheckCast(true));
        delete spell;
    }
    return false;
}

bool NewRpgBaseAction::StandsOnSolidGround()
{
    if (!bot->IsAlive() || bot->IsInCombat() || bot->IsInWater() || bot->IsFlying() || bot->IsInFlight() ||
        bot->GetTransport() || bot->GetVehicle() || !bot->movespline->Finalized() ||
        bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR | MOVEMENTFLAG_ONTRANSPORT))
        return false;

    // The map's own floor (terrain and world models): a deck or a lift's car is an object, which this height leaves out
    float const z = bot->GetPositionZ();
    float const floorZ = bot->GetMap()->GetHeight(bot->GetPositionX(), bot->GetPositionY(), z + Ground::STEP_YARDS);
    return std::fabs(floorZ - z) <= Ground::STEP_YARDS;
}

// The nearest floor round a point of the bot's map from which a walk reaches one of the graph nodes a route's start is
// asked for (EndsByWalk), judged where the short move sets the bot down
static std::optional<WorldTravel::FloorPlace> JoinedFloorNear(Player* bot, float x, float y, float z)
{
    TravelGraph const& graph = TravelGraph::Instance();
    if (!graph.IsReady())
        return std::nullopt;
    std::vector<G3D::Vector3> nodes;
    for (std::uint32_t const node : graph.NearestNodes(bot->GetMapId(), x, y, z, TravelRoute::JOIN_SCAN))
    {
        TravelGraphNode const& at = graph.GetNode(node);
        nodes.emplace_back(at.x, at.y, at.z);
    }
    if (nodes.empty())
        return std::nullopt;
    std::vector<WorldTravel::FloorPlace> const floors =
        NavMeshSnap::FloorsNear(bot->GetMap(), x, y, z, WorldTravel::OFF_MESH_SNAP_YARDS);
    auto const joins = [&](WorldTravel::FloorPlace const& at)
    {
        G3D::Vector3 const from(at.x, at.y, at.z + SNAP_LIFT_YARDS);
        PathGenerator::WalkEnds const walked =
            PathGenerator::NearestByWalk(bot->GetMap(), from, nodes, 1, TravelRoute::END_REACH_YARDS, false);
        return walked.known && !walked.ends.empty();
    };
    std::optional<std::size_t> const joined = WorldTravel::JoinedFloor(floors, joins);
    return joined ? std::optional<WorldTravel::FloorPlace>(floors[*joined]) : std::nullopt;
}

std::optional<float> NewRpgBaseAction::JumpsOffTo(float x, float y, float z)
{
    BotTravel& travel = botAI->GetTravel();
    WorldTravel::SightPoint const here{bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()};
    bool const tried = WorldTravel::JumpTriedFrom(travel.LastRescueJump(), here);
    travel.LastRescueJump() = {};
    // While the steering layer walks the bot, it is its only mover
    if (tried || Steering::Walks(botAI))
        return std::nullopt;

    Acore::NearMove::Answer const answer = Acore::NearMove::Ask(*bot, {x, y, z}, 0.0f, Acore::NearMove::PRICE_CALM);
    if (answer.kind != Acore::NearMove::Kind::Jump)
        return std::nullopt;

    if (!bot->IsStandState())
        bot->SetStandState(UNIT_STAND_STATE_STAND);
    if (!bot->GetMotionMaster()->MoveNear(0, answer))
        return std::nullopt;

    travel.LastRescueJump() = {here, bot->GetMotionMaster()->GetOrderNumber(MOTION_SLOT_ACTIVE)};
    Acore::JumpArc::Point const& landing = answer.arc.arc.landing;
    BotMotionRules::Order order =
        BotMotionRules::NearMoveOrder(BotMotionRules::Owner::Action, {landing.x, landing.y, landing.z});
    order.kind = WalkKind();
    BotMotion::NoteLaunch(botAI, *bot, order, getName());
    return bot->GetExactDist(landing.x, landing.y, landing.z);
}

WorldTravel::OffMeshRecovery NewRpgBaseAction::RecoverOffMesh(bool snapOnly, TravelLegs::RescueMove* move)
{
    auto const* travel = botAI->GetTravel().Trip();
    uint32 const tripId = travel ? travel->tripId : 0;
    float x = bot->GetPositionX();
    float y = bot->GetPositionY();
    float z = bot->GetPositionZ();
    WorldTravel::SightPoint const spot{bot->GetMapId(), x, y, z};
    bool joined = false;
    bool polyFound = false;
    if (std::optional<WorldTravel::FloorPlace> const floor = JoinedFloorNear(bot, x, y, z))
    {
        polyFound = joined = true;
        x = floor->x;
        y = floor->y;
        z = floor->z;
    }
    else if (!snapOnly)
        polyFound = NavMeshSnap::Nearest(bot->GetMap(), x, y, z, WorldTravel::OFF_MESH_SNAP_YARDS,
                                         WorldTravel::OFF_MESH_SNAP_YARDS) == NavMeshSnap::Result::Found;
    // As a player leaves such a place, seen or not
    std::optional<float> const jump = polyFound ? JumpsOffTo(x, y, z) : std::nullopt;
    // The hearthstone when it is ready: the stone's own spell, no bot teleport and no sight check
    char const* refusal = nullptr;
    float castResult = 0.0f;
    // A follower casts no hearthstone of its own: it would carry it away from its master (pathing PA.53), nor does a
    // bot that stands with a person (groups-3 GC5). A ghost casts nothing
    bool const follower = botAI->GetTravel().TripHolder() == RpgStatus::FOLLOW_HOLDER ||
                          (botAI->GetMaster() && botAI->HasStrategy("follow", BOT_STATE_NON_COMBAT)) ||
                          BotKind::StandsWithPerson(botAI);
    bool const hearthReady = !jump && !snapOnly && !follower && bot->IsAlive() &&
                             TestConstraints::HearthAllowed(botAI->testConstraints) &&
                             bot->HasItemCount(StartingHistory::ITEM_HEARTHSTONE, 1, false) &&
                             !bot->GetSpellHistory()->HasCooldown(HEARTHSTONE_CAST_SPELL) && !bot->IsInCombat() &&
                             !bot->IsNonMeleeSpellCast(false);
    bool const hearthCast = hearthReady && CastHearth(refusal, castResult);
    bool const seen = !jump && !hearthCast && polyFound &&
                      sRandomPlayerbotMgr.IsTeleportSeen(bot, WorldPosition(bot->GetMapId(), x, y, z));
    WorldTravel::OffMeshRecovery const recovery =
        WorldTravel::OffMeshNext(jump.has_value(), hearthCast, polyFound, seen);
    char const* const word = WorldTravel::OffMeshRecoveryWord(recovery);
    float const yards = jump                                             ? *jump
                        : recovery == WorldTravel::OffMeshRecovery::Snap ? bot->GetExactDist(x, y, z)
                                                                         : 0.0f;
    LOG_DEBUG("playerbots", "[New RPG] {} off the mesh at ({}, {:.1f}, {:.1f}, {:.1f}): {} ({:.1f} yd{}{})",
              bot->GetName(), bot->GetMapId(), bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ(), word,
              yards, refusal ? ", hearth refused: " : "", refusal ? refusal : "");
    WorldLog::Decision(bot, WorldLogFormat::DecisionKind::Trip, "off_mesh", word, yards,
                       {{"joined", joined ? 1.0f : 0.0f}}, tripId);
    // The first refusal of a start has its own entry (no_start), which leaves the walks the mesh carries alone
    if (!snapOnly && WorldTravel::OffMeshStays(recovery))
    {
        // Nothing moved the bot: its spot goes to the record of failed attempts, so its next give-ups here are quiet
        // and no start or goal near it is taken while the entry lives (GiveUpWalk, GoTo's step 2)
        FailedAttempts::Failure failure;
        failure.spot = spot;
        failure.goal = spot;
        botAI->GetTravel().NoteFailure("off_mesh", failure, tripId);
    }
    if (recovery == WorldTravel::OffMeshRecovery::Jump)
    {
        if (joined)
            botAI->GetTravel().ForgetStart(spot);
        if (move)
            *move = {true, joined};
        return recovery;
    }
    if (recovery != WorldTravel::OffMeshRecovery::Snap)
        return recovery;

    // A last-resort teleport a few yards onto the mesh, unseen (the sight rule), counted in the ledger
    BotMotion::ForceStop(botAI, *bot, BotMotion::Clearing::Orders);
    bot->RemoveAurasWithInterruptFlags(AURA_INTERRUPT_FLAG_TELEPORTED | AURA_INTERRUPT_FLAG_CHANGE_MAP);
    bool const moved = bot->TeleportTo(bot->GetMapId(), x, y, z + SNAP_LIFT_YARDS, bot->GetOrientation());
    EventLog::Honesty(bot, EventLog::HonestyKind::Teleport, "off_mesh_snap", bot->GetMapId());
    if (moved && joined)
        botAI->GetTravel().ForgetStart(spot);
    if (move)
        *move = {moved, joined};
    return recovery;
}

WorldTravel::StuckCause NewRpgBaseAction::ClassifyGiveUp(WorldPosition const& dest)
{
    WorldTravel::StuckInput input;
    input.OtherMap = dest.GetMapId() != bot->GetMapId();
    input.OnTransport = bot->GetTransport() != nullptr || bot->HasUnitMovementFlag(MOVEMENTFLAG_ONTRANSPORT);
    input.Falling = bot->HasUnitMovementFlag(MOVEMENTFLAG_FALLING | MOVEMENTFLAG_FALLING_FAR);
    input.NearDoorOrElevator =
        bot->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_DOOR, WorldTravel::STUCK_DOOR_YARDS) ||
        bot->FindNearestGameObjectOfType(GAMEOBJECT_TYPE_TRANSPORT, WorldTravel::STUCK_DOOR_YARDS);
    input.StartOffMesh = !input.OtherMap && !input.OnTransport && !input.Falling && BotOffMesh();
    if (!input.OtherMap && !input.OnTransport && !input.Falling && !input.StartOffMesh && !input.NearDoorOrElevator)
    {
        // The approach's bound (pathing PA158): only why the bot gave up is asked, so a way too dear for it reads as
        // no path (its TOO_LONG answer carries PATHFIND_NOPATH)
        PathGenerator path(bot);
        path.SetCaller(Acore::CornerPath::Caller::StuckCheck);
        path.SetPathCostLimit(::GoTo::ApproachBound(bot->GetExactDist2d(dest.GetPositionX(), dest.GetPositionY())));
        path.CalculatePath(dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ());
        PathType const type = path.GetPathType();
        input.PathComputed = true;
        input.NoPath = (type & PATHFIND_NOPATH) != 0;
        input.DestinationOffMesh = (type & PATHFIND_FARFROMPOLY_END) != 0;
        input.StartOffMesh = (type & PATHFIND_FARFROMPOLY_START) != 0;
    }

    WorldTravel::StuckCause const cause = WorldTravel::ClassifyStuck(input);
    char const* const word = WorldTravel::StuckCauseWord(cause);
    LOG_DEBUG("playerbots", "[New RPG] {} gives up ({},{},{},{}) at ({},{},{},{}), stuck: {}", bot->GetName(),
              dest.GetPositionX(), dest.GetPositionY(), dest.GetPositionZ(), dest.GetMapId(), bot->GetPositionX(),
              bot->GetPositionY(), bot->GetPositionZ(), bot->GetMapId(), word);
    // id the RPG status; the row's x, y are the bot's position (the recorder's case holds the trail)
    EventLog::Emit(bot, EventLog::EventType::Stuck, word, static_cast<uint32>(botAI->rpgInfo.GetStatus()));
    return cause;
}

WorldTravel::StuckCause NewRpgBaseAction::GiveUpWalk(WorldPosition const& dest)
{
    // At a live off_mesh spot a recovery did not take: one Stuck off_mesh per spot and expiry, so two in a row at one
    // spot mean that a recovery did not take. Off the mesh the destination is not to blame
    if (AtLiveOffMeshSpot(bot, botAI))
        return WorldTravel::StuckCause::OffMesh;
    WorldTravel::StuckCause const cause = ClassifyGiveUp(dest);
    if (cause == WorldTravel::StuckCause::OffMesh)
        RecoverOffMesh();
    return cause;
}

bool NewRpgBaseAction::MoveRandomNear(float moveStep, MovementPriority priority, WorldObject*)
{
    if (IsWaitingForLastMove(priority))
        return false;

    // From a place off the mesh no sample is carried: first the way back that trips take, asked once while its entry in
    // the record of failed attempts lives
    if (BotOffMesh())
    {
        if (AtLiveOffMeshSpot(bot, botAI))
            return false;
        RecoverOffMesh();
        return true;
    }

    float const x = bot->GetPositionX();
    float const y = bot->GetPositionY();
    float const z = bot->GetPositionZ();
    // A fresh distance each sample, so a bad roll (water, a wall, a point the mesh does not carry) is dropped and does
    // not lock the bot in place
    for (int attempt = 0; attempt < ROAM_SAMPLES; ++attempt)
    {
        float const distance = (0.4f + rand_norm() * 0.6f) * moveStep;
        float const angle = static_cast<float>(rand_norm()) * 2.0f * static_cast<float>(M_PI);
        if (OrderRoamSample(x + distance * std::cos(angle), y + distance * std::sin(angle), z, priority,
                            RoamKind::Wander))
            return true;
    }
    return false;
}

bool NewRpgBaseAction::OrderRoamSample(float x, float y, float z, MovementPriority priority, RoamKind kind)
{
    Map* const map = bot->GetMap();
    // Judged from the floor its walk starts on: a bot that stands on a thing over that floor (a canopy, a crate) would
    // find every sample too steep below it
    float fromX = bot->GetPositionX();
    float fromY = bot->GetPositionY();
    float fromZ = bot->GetPositionZ();
    if (!bot->IsInWater() && !bot->IsFlying() && !bot->GetTransport())
        NavMeshSnap::Nearest(map, fromX, fromY, fromZ, WorldTravel::OFF_MESH_ACROSS_YARDS,
                             WorldTravel::OFF_MESH_VERTICAL_YARDS);
    // No slope check for a wander: it compares the two ends' heights with the body's, so a short bot would never step
    // off a counter. The ray on the mesh and the path below judge the way
    bool const wanders = kind == RoamKind::Wander;
    if (!map->CanReachPositionAndGetValidCoords(bot, fromX, fromY, fromZ, x, y, z, true, !wanders))
        return false;
    if (map->IsInWater(bot->GetPhaseMask(), x, y, z, bot->GetCollisionHeight()))
        return false;
    // The judge (WT64g): no end far from a polygon, no incomplete path that ends short of the sample
    PathGenerator path(bot);
    path.CalculatePath(x, y, z);
    G3D::Vector3 const& end = path.GetActualEndPosition();
    uint32 const type = path.GetPathType();
    float const endYards = std::sqrt((end.x - x) * (end.x - x) + (end.y - y) * (end.y - y) + (end.z - z) * (end.z - z));
    float const leastYards = wanders ? ::GoTo::ROAM_STEP_YARDS : 0.0f;
    if (!::GoTo::RoamCarried(type, endYards, bot->GetExactDist2d(x, y), leastYards))
        return false;
    return MoveCounted(bot->GetMapId(), x, y, z, MeshMove::Kind::Other, path, priority);
}

bool NewRpgBaseAction::ForceToWait(uint32 duration, MovementPriority priority)
{
    AI_VALUE(LastMovement&, "last movement").Wait(WorldPosition(bot), duration, priority);
    return true;
}
