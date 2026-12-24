/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#include "WalkState.h"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string>

#include "BotTravel.h"
#include "CornerSearchTally.h"
#include "G3D/Vector3.h"
#include "HeldTrip.h"
#include "LastMovementValue.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "NaturalPathConfig.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "RpgNavMeshSnap.h"
#include "Spell.h"
#include "SpellAuraDefines.h"
#include "SpellInfo.h"
#include "Timer.h"
#include "Unit.h"

namespace
{
// PA17d: a point as the route lines print it
std::string PointText(float x, float y, float z)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << "(" << x << ", " << y << ", " << z << ")";
    return out.str();
}

// PA17d: one path from the bot to (x, y, z) as the walkstate query prints it: `<name> 0x<type> pts <n> end_yd <the
// end's yards from the asked point> start_yd <the first point's yards from the bot, -1 none> first_yd <the first
// step> len <the length> corner <found|no_way|limit|bad_input|too_long|none> searches <n> nodes <n> us <n>`: the
// corner searches this path ran (pathing PA115a; CornerSearchTally, none for a path Detour answered): the core's own
// search, the one MovePoint runs from the bot (G202's H1)
void AppendPathText(std::ostringstream& out, char const* name, Player* bot, float x, float y, float z)
{
    PathGenerator path(bot);
    CornerSearchTally::Tally const before = CornerSearchTally::OfThread();
    path.CalculatePath(x, y, z);
    CornerSearchTally::Tally const after = CornerSearchTally::OfThread();
    uint64 const searches = after.searches - before.searches;
    Movement::PointsArray const& points = path.GetPath();
    float length = 0.0f;
    for (size_t i = 1; i < points.size(); ++i)
        length += (points[i] - points[i - 1]).length();
    float const first = points.size() > 1 ? (points[1] - points[0]).length() : 0.0f;
    float const start = points.empty() ? -1.0f : bot->GetExactDist(points[0].x, points[0].y, points[0].z);
    float const endYards = (path.GetActualEndPosition() - G3D::Vector3(x, y, z)).length();
    out << " " << name << " 0x" << std::hex << static_cast<uint32>(path.GetPathType()) << std::dec << " pts "
        << points.size() << " end_yd " << endYards << " start_yd " << start << " first_yd " << first << " len "
        << length << " corner " << CornerSearchTally::StatusWord(searches ? after.lastStatus : 0) << " searches "
        << searches << " nodes " << (after.nodes - before.nodes) << " us " << (searches ? after.lastMicroseconds : 0);
}
}  // namespace

// PA17d: the walkstate query (`playerbots inspect <bot> walkstate [x,y,z[,map]]`; test reads on the world thread,
// in memory but for the two path searches): what can hold a walk order, one line in this order: team, map, pos, area,
// zone; ustate and mflags (hex); root <unit state>/<root aura>/<root flag>, stun <state>/<aura>, conf, flee, combat
// <in it>/<players>/<creatures>/<the first of them>, canfree, speed (run); gen (the top movement generator's type);
// spline id, init, fin, dur, passed (ms), segs, idx, final; auras <count> [<spell ids, at most 16>]; veh, trans, mount,
// fly, swim, taxi, fall, tele; ground_dz (z above the engine's ground, 999 none), poly_dz (the nearest walkable polygon
// within 8 yd across and 60 up or down minus z: 999 none, -999 tile not loaded); last (the last movement's point),
// last_age_ms, last_delay_ms; natural <path>/<walk> (the config's switches); trip <world log id, 0 none> leg
// <index>/<count> walk_mode (TravelWalk::Mode) walk_to, order_at, moved_yd (from order_at, -1 no order), still, wr (the
// walk's refusal reason); the plain path (pathing PA115b: the wide one went with the pools) to x,y,z (else to walk_to,
// on the bot's map only); action (the engine's last action, may hold spaces)
std::string WalkStateText(Player* bot, BotTravel const& travel, LastMovement const& last, std::string const& action,
                          std::string const& args)
{
    std::ostringstream out;
    out << std::fixed << std::setprecision(1);
    TeamId const team = bot->GetTeamId();
    out << "walkstate team "
        << (team == TEAM_ALLIANCE ? "A"
            : team == TEAM_HORDE  ? "H"
                                  : "N")
        << " map " << bot->GetMapId() << " pos "
        << PointText(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ()) << " area " << bot->GetAreaId()
        << " zone " << bot->GetZoneId();
    out << " ustate 0x" << std::hex << bot->GetUnitState() << " mflags 0x" << bot->GetUnitMovementFlags() << std::dec;
    for (uint8 at = 0; at < CURRENT_MAX_SPELL; ++at)
        if (Spell* const spell = bot->GetCurrentSpell(static_cast<CurrentSpellTypes>(at)))
            out << " cast " << static_cast<uint32>(at) << ":" << spell->GetSpellInfo()->Id << "/"
                << static_cast<uint32>(spell->getState()) << "/" << spell->GetCastTimeRemaining();
    out << " root " << bot->HasUnitState(UNIT_STATE_ROOT) << "/" << bot->HasRootAura() << "/"
        << bot->HasUnitMovementFlag(MOVEMENTFLAG_ROOT) << " stun " << bot->HasUnitState(UNIT_STATE_STUNNED) << "/"
        << bot->HasAuraType(SPELL_AURA_MOD_STUN) << " conf " << bot->HasUnitState(UNIT_STATE_CONFUSED) << " flee "
        << bot->HasUnitState(UNIT_STATE_FLEEING) << " canfree " << bot->CanFreeMove() << " speed "
        << bot->GetSpeed(MOVE_RUN);
    // Whom the core holds it in combat with: how many players and creatures, and the first of them
    CombatManager const& fights = bot->GetCombatManager();
    Unit const* const foe = fights.GetAnyTarget();
    out << " combat " << bot->IsInCombat() << "/" << fights.GetPvPCombatRefs().size() << "/"
        << fights.GetPvECombatRefs().size() << "/" << (foe ? foe->GetGUID().ToString() : "none");
    out << " gen " << static_cast<uint32>(bot->GetMotionMaster()->GetCurrentMovementGeneratorType());

    // Duration() and MaxPathIdx() index the spline's arrays, which a unit that never moved has empty: read them only
    // on an initialized spline (the walkstate poll crashed lab6 on a bot without one, batch E's run)
    Movement::MoveSpline const* spline = bot->movespline;
    bool const initialized = spline->Initialized();
    out << " spline id " << spline->GetId() << " init " << initialized << " fin " << spline->Finalized() << " dur "
        << (initialized ? spline->Duration() : 0) << " passed " << spline->timePassed() << " segs "
        << (initialized ? spline->MaxPathIdx() + 1 : 0) << " idx " << spline->_currentSplineIdx();
    G3D::Vector3 const splineEnd = spline->FinalDestination();
    out << " final " << PointText(splineEnd.x, splineEnd.y, splineEnd.z);

    Unit::AuraApplicationMap const& auras = bot->GetAppliedAuras();
    out << " auras " << auras.size() << " [";
    size_t listed = 0;
    for (auto const& [spellId, application] : auras)
    {
        if (listed == 16)
            break;
        out << (listed++ ? "," : "") << spellId;
    }
    out << "]";

    out << " veh " << (bot->GetVehicle() != nullptr) << " trans " << (bot->GetTransport() != nullptr) << " mount "
        << bot->IsMounted() << " fly " << bot->IsFlying() << " swim " << bot->isSwimming() << " taxi "
        << bot->IsInFlight() << " fall " << bot->Unit::IsFalling() << " tele " << bot->IsBeingTeleported();

    float const ground = bot->GetMapHeight(bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    float x = bot->GetPositionX();
    float y = bot->GetPositionY();
    float z = bot->GetPositionZ();
    NavMeshSnap::Result const found = NavMeshSnap::Nearest(bot->GetMap(), x, y, z, 8.0f, 60.0f);
    out << " ground_dz " << (ground > INVALID_HEIGHT ? bot->GetPositionZ() - ground : 999.0f) << " poly_dz "
        << (found == NavMeshSnap::Result::Found  ? z - bot->GetPositionZ()
            : found == NavMeshSnap::Result::None ? 999.0f
                                                 : -999.0f);

    out << " last " << PointText(last.lastMoveToX, last.lastMoveToY, last.lastMoveToZ) << " last_age_ms "
        << (last.msTime ? getMSTimeDiff(last.msTime, getMSTime()) : 0) << " last_delay_ms " << last.lastdelayTime;
    out << " natural " << sPlayerbotAIConfig.NaturalPath.Enable << "/" << sPlayerbotAIConfig.NaturalPath.WalkEnable;

    HeldTrip const* trip = travel.Trip();
    bool target = false;
    float tx = 0.0f;
    float ty = 0.0f;
    float tz = 0.0f;
    if (trip)
    {
        bool const ordered = !(trip->walkOrderAt == WorldPosition());
        out << " trip " << trip->tripId << " leg " << trip->trip.legIdx << "/" << trip->trip.legs.size()
            << " walk_mode " << static_cast<uint32>(trip->trip.walk.mode) << " walk_to "
            << PointText(trip->walkTo.GetPositionX(), trip->walkTo.GetPositionY(), trip->walkTo.GetPositionZ())
            << " order_at "
            << PointText(trip->walkOrderAt.GetPositionX(), trip->walkOrderAt.GetPositionY(),
                         trip->walkOrderAt.GetPositionZ())
            << " moved_yd " << (ordered ? bot->GetExactDist(trip->walkOrderAt) : -1.0f) << " still "
            << static_cast<uint32>(trip->walkStill) << " wr " << static_cast<uint32>(trip->walkRefused);
        if (!(trip->walkTo == WorldPosition()) && trip->walkTo.GetMapId() == bot->GetMapId())
        {
            target = true;
            tx = trip->walkTo.GetPositionX();
            ty = trip->walkTo.GetPositionY();
            tz = trip->walkTo.GetPositionZ();
        }
    }
    else
        out << " trip 0";

    std::string coords = args;
    std::replace(coords.begin(), coords.end(), ',', ' ');
    std::istringstream in(coords);
    float ax = 0.0f;
    float ay = 0.0f;
    float az = 0.0f;
    if (in >> ax >> ay >> az)
    {
        uint32 map = bot->GetMapId();
        in >> map;
        target = map == bot->GetMapId();
        tx = ax;
        ty = ay;
        tz = az;
    }
    if (target)
    {
        out << " to " << PointText(tx, ty, tz);
        AppendPathText(out, "plain", bot, tx, ty, tz);
    }
    out << " action " << action;
    return out.str();
}
