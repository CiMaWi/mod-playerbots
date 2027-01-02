/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRAVELLEGRULES_H
#define PLAYERBOTS_TRAVELLEGRULES_H

// RPG_TRAVEL's leg sequencing (WT8), Player-free: what the route follower does next, from plain observations of the
// bot. NewRpgTravelAction feeds it on the bot's map thread and carries the decisions out;
// tests/travel-legs-selftest.cpp drives it with scripted observations. A leg ends by a position or map predicate, never
// by time: time only fails it. A failed leg asks for a new route (at most MAX_REPLANS per trip), never a teleport.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "FailedAttemptRules.h"
#include "MountRules.h"
#include "RouteRules.h"
#include "TravelLegBase.h"
#include "TravelLegTypes.h"
#include "TravelLifecycle.h"
#include "TravelWalkRules.h"
#include "VesselRules.h"

namespace TravelLegs
{
// A bot on a flying mount at z over the floor floorZ (the map's height below it) is in the air (WU11b fix 8). A bot
// that rode down on its flyer keeps the flying flag until its next move from a stand (FlyFlagOf; bots send no landing
// packet), and the core refuses a mounted player's attack: the flag alone kept such a bot mounted in a fight until it
// died (Seyo at Agmar's Hammer). The height decides for every flyer, flag or not (WU11c: a flight aura applied in the
// air sets CAN_FLY only, Meldel). No floor found: in the air (a fall kills).
inline bool InTheAir(float z, float floorZ) { return floorZ <= FLY_NO_GROUND || z - floorZ > AIRBORNE_YARDS; }

// The flying flag of a bot on its own flying mount (no leader to fly with), read before each move. It goes on with an
// order into the air and for a bot already in the air. On the ground the bot rides as a player does: the flag there
// gave each walk the flight speed, and a straight line in place of a path. A move under way keeps the flag, for the
// first yard of a takeoff is on the ground too
enum class FlyFlag : std::uint8_t
{
    Keep,
    Set,
    Clear
};

constexpr float RIDES_YARDS = 1.0f;  // this near the floor the bot stands on it

inline FlyFlag FlyFlagOf(bool flagged, bool airOrder, bool moving, float z, float floorZ)
{
    if (airOrder || InTheAir(z, floorZ))
        return flagged ? FlyFlag::Keep : FlyFlag::Set;
    return flagged && !moving && z < floorZ + RIDES_YARDS ? FlyFlag::Clear : FlyFlag::Keep;
}

// A fly leg down after its takeoff has landed at its end (pathing PA56, G357): within LANDING_YARDS of it across (2D)
// and within AIRBORNE_YARDS of its height. A 3D sphere of LANDING_YARDS took a bot stopped 24 yd above an inn's floor,
// against its ceiling, as landed
inline bool LandedAtEnd(Point const& bot, Point const& end)
{
    return bot.mapId == end.mapId && std::hypot(bot.x - end.x, bot.y - end.y) <= LANDING_YARDS &&
           std::fabs(bot.z - end.z) <= AIRBORNE_YARDS;
}

// A mounted bot's step in a fight (CheckMountStateAction::Execute): flyer on a flying mount or in a flight form, z
// over floorZ (the higher of ground and water below it) as InTheAir reads it, fighting its attackers in combat,
// inReach its target within the dismount distance. On the ground: off the mount when the target is in reach
// (upstream's rule). In the air it cannot fight: the core refuses a flying caster, a dismount there drops it (WU11b
// fix 8), and the route follower waits out the fight. So a fighting flyer flies straight down to the floor, where the
// ground rule takes it off (WUL11: Mongi, attacked 12 yd up at its fly leg's end by a flying beast, hovered 277 s in
// the fight and died there). Not fighting, or no floor found: it stays
enum class FightStep : std::uint8_t
{
    Stay,
    Dismount,
    FlyDown
};

inline FightStep FightStepOf(bool flyer, float z, float floorZ, bool fighting, bool inReach)
{
    if (!flyer || !InTheAir(z, floorZ))
        return inReach ? FightStep::Dismount : FightStep::Stay;
    return fighting && floorZ > FLY_NO_GROUND ? FightStep::FlyDown : FightStep::Stay;
}

// The height a bot killed at z leaves its body at (WU11b fix 10), groundZ the map's ground below it and waterZ the
// surface of the water over that ground (FLY_NO_GROUND: none). A player's body falls to the floor (its client falls
// it); a bot's stayed where it died, and its revival at the corpse dropped it to its death (Daenlean, killed 117 yd
// up). The floor is the higher of ground and water surface: a body over the sea floats (fix 10 moved Almaadon 569 yd
// down to the seabed), one that died swimming stays. More than AIRBORNE_YARDS above a found floor: the floor; else
// where it is.
inline float BodyZ(float z, float groundZ, float waterZ)
{
    float const floorZ = std::max(groundZ, waterZ);
    return floorZ > FLY_NO_GROUND && z - floorZ > AIRBORNE_YARDS ? floorZ : z;
}

// What the bot looked like when its class teleport's cast was refused (the reason word of the teleport_refused
// decision row). The follower dismounts a bot on the ground and leaves its form before the cast, so these name what is
// left. Every unmet need is a refusal that fails the leg (FailReason::Teleport) and the record refuses the class
// teleports for a while, as a refused hearthstone does. Only a cast under way, the cooldown the route priced and the
// global cooldown are waited for
struct TeleportState
{
    bool alive = true;
    bool known = true;  // the bot has the spell
    bool inCombat = false;
    bool flying = false;  // in the air (or in a flight): no dismount and no cast there
    bool mounted = false;
    bool form = false;    // a shapeshift form is still on
    bool mana = true;     // the power the spell costs (SpellInfo) is there
    bool reagent = true;  // the spell's reagents (a mage's rune) are in the bags
};

constexpr char const* TeleportRefusalWord(TeleportState const& state)
{
    if (!state.alive)
        return "dead";
    if (!state.known)
        return "unknown";
    if (state.inCombat)
        return "combat";
    if (state.flying)
        return "flying";
    if (state.mounted)
        return "mounted";
    if (state.form)
        return "form";
    if (!state.mana)
        return "mana";
    if (!state.reagent)
        return "reagent";
    return "cast_failed";  // the core's cast check refused (the row's value is its SpellCastResult)
}

// The next act of a class teleport leg (KD4a). A spell that opens a gate carries the bot only when it clicks the gate:
// the gate goes before the cooldown, which runs as long as the gate stands
enum class TeleportStep : std::uint8_t
{
    Wait,     // a cast under way, or no gate and the spell not ready yet
    UseGate,  // the bot's own gate stands
    Cast
};

constexpr TeleportStep NextTeleportStep(bool casting, bool gateStands, bool ready)
{
    if (casting)
        return TeleportStep::Wait;
    if (gateStands)
        return TeleportStep::UseGate;
    return ready ? TeleportStep::Cast : TeleportStep::Wait;
}

// The follower's act for the logs (the case's hold line, the selftest's traces)
inline char const* ActWord(Act act)
{
    switch (act)
    {
        case Act::Walk:
            return "walk";
        case Act::UseTrigger:
            return "trigger";
        case Act::UseObject:
            return "use";
        case Act::TalkFlightMaster:
            return "talk";
        case Act::UseHearth:
            return "hearth";
        case Act::CastTeleport:
            return "teleport";
        case Act::Ride:
            return "ride";
        case Act::Mount:
            return "mount";
        case Act::Fly:
            return "fly";
        case Act::Board:
            return "board";
        case Act::Disembark:
            return "disembark";
        case Act::Stand:
            return "stand";
        case Act::Deck:
            return "deck";
        case Act::Descend:
            return "descend";
        case Act::Fall:
            return "fall";
        case Act::Wait:
            return "wait";
        case Act::Done:
            return "done";
        case Act::Arrived:
            return "arrived";
        case Act::Fail:
            return "fail";
    }
    return "?";
}

inline char const* FailWord(FailReason reason)
{
    switch (reason)
    {
        case FailReason::None:
            return "none";
        case FailReason::Timeout:
            return "timeout";
        case FailReason::WrongMap:
            return "wrong_map";
        case FailReason::Stuck:
            return "stuck";
        case FailReason::Portal:
            return "portal";
        case FailReason::Fare:
            return "fare";
        case FailReason::Landing:
            return "landing";
        case FailReason::Unsupported:
            return "unsupported";
        case FailReason::NoAnswer:
            return "no_answer";
        case FailReason::NoRoute:
            return "no_route";
        case FailReason::Taxi:
            return "taxi";
        case FailReason::Hearth:
            return "hearth";
        case FailReason::OffMesh:
            return "off_mesh";
        case FailReason::Death:
            return "death";
        case FailReason::TransportLost:
            return "transport_lost";
        case FailReason::NoExit:
            return "no_exit";
        case FailReason::Takeoff:
            return "takeoff";
        case FailReason::NoPath:
            return "no_path";
        case FailReason::NoWalk:
            return "no_walk";
        case FailReason::NoCrossing:
            return "no_crossing";
        case FailReason::CrossingFailed:
            return "crossing_failed";
        case FailReason::Teleport:
            return "teleport";
        case FailReason::Moved:
            return "moved";
        case FailReason::NoArrival:
            return "no_arrival";
        case FailReason::WayBlocked:
            return "way_blocked";
        case FailReason::PortalRefused:
            return "portal_refused";
        case FailReason::DiveBlocked:
            return "dive_blocked";
        case FailReason::DiveDeep:
            return "dive_deep";
        case FailReason::NoWater:
            return "no_water";
    }
    return "?";
}

// Travel event sources (EventLog::Emit(bot, EventType::Travel, source, ...); literals, as the log keeps the
// pointer's text): "start", "arrived", "leg_done:<leg type>", "leg_failed:<reason>", "abort:<reason>" and the
// aborts that are no failed leg: "abort:deadline", "abort:stalled", "abort:no_service", "abort:stopped",
// "abort:sick"
inline char const* LegDoneSource(LegType type)
{
    switch (type)
    {
        case LegType::Walk:
            return "leg_done:walk";
        case LegType::Portal:
            return "leg_done:portal";
        case LegType::Flight:
            return "leg_done:flight";
        case LegType::Transport:
            return "leg_done:transport";
        case LegType::Hearth:
            return "leg_done:hearth";
        case LegType::Fly:
            return "leg_done:fly";
        case LegType::StaticPortal:
            return "leg_done:static_portal";
        case LegType::Teleport:
            return "leg_done:teleport";
    }
    return "leg_done:?";
}

inline char const* LegFailedSource(FailReason reason)
{
    switch (reason)
    {
        case FailReason::None:
            return "leg_failed:none";
        case FailReason::Timeout:
            return "leg_failed:timeout";
        case FailReason::WrongMap:
            return "leg_failed:wrong_map";
        case FailReason::Stuck:
            return "leg_failed:stuck";
        case FailReason::Portal:
            return "leg_failed:portal";
        case FailReason::Fare:
            return "leg_failed:fare";
        case FailReason::Landing:
            return "leg_failed:landing";
        case FailReason::Unsupported:
            return "leg_failed:unsupported";
        case FailReason::NoAnswer:
            return "leg_failed:no_answer";
        case FailReason::NoRoute:
            return "leg_failed:no_route";
        case FailReason::Taxi:
            return "leg_failed:taxi";
        case FailReason::Hearth:
            return "leg_failed:hearth";
        case FailReason::OffMesh:
            return "leg_failed:off_mesh";
        case FailReason::Death:
            return "leg_failed:death";
        case FailReason::TransportLost:
            return "leg_failed:transport_lost";
        case FailReason::NoExit:
            return "leg_failed:no_exit";
        case FailReason::Takeoff:
            return "leg_failed:takeoff";
        case FailReason::NoPath:
            return "leg_failed:no_path";
        case FailReason::NoWalk:
            return "leg_failed:no_walk";
        case FailReason::NoCrossing:
            return "leg_failed:no_crossing";
        case FailReason::CrossingFailed:
            return "leg_failed:crossing_failed";
        case FailReason::Teleport:
            return "leg_failed:teleport";
        case FailReason::Moved:
            return "leg_failed:moved";
        case FailReason::NoArrival:
            return "leg_failed:no_arrival";
        case FailReason::WayBlocked:
            return "leg_failed:way_blocked";
        case FailReason::PortalRefused:
            return "leg_failed:portal_refused";
        case FailReason::DiveBlocked:
            return "leg_failed:dive_blocked";
        case FailReason::DiveDeep:
            return "leg_failed:dive_deep";
        case FailReason::NoWater:
            return "leg_failed:no_water";
    }
    return "leg_failed:?";
}

inline char const* AbortSource(FailReason reason)
{
    switch (reason)
    {
        case FailReason::None:
            return "abort:none";
        case FailReason::Timeout:
            return "abort:timeout";
        case FailReason::WrongMap:
            return "abort:wrong_map";
        case FailReason::Stuck:
            return "abort:stuck";
        case FailReason::Portal:
            return "abort:portal";
        case FailReason::Fare:
            return "abort:fare";
        case FailReason::Landing:
            return "abort:landing";
        case FailReason::Unsupported:
            return "abort:unsupported";
        case FailReason::NoAnswer:
            return "abort:no_answer";
        case FailReason::NoRoute:
            return "abort:no_route";
        case FailReason::Taxi:
            return "abort:taxi";
        case FailReason::Hearth:
            return "abort:hearth";
        case FailReason::OffMesh:
            return "abort:off_mesh";
        case FailReason::Death:
            return "abort:death";
        case FailReason::TransportLost:
            return "abort:transport_lost";
        case FailReason::NoExit:
            return "abort:no_exit";
        case FailReason::Takeoff:
            return "abort:takeoff";
        case FailReason::NoPath:
            return "abort:no_path";
        case FailReason::NoWalk:
            return "abort:no_walk";
        case FailReason::NoCrossing:
            return "abort:no_crossing";
        case FailReason::CrossingFailed:
            return "abort:crossing_failed";
        case FailReason::Teleport:
            return "abort:teleport";
        case FailReason::Moved:
            return "abort:moved";
        case FailReason::NoArrival:
            return "abort:no_arrival";
        case FailReason::WayBlocked:
            return "abort:way_blocked";
        case FailReason::PortalRefused:
            return "abort:portal_refused";
        case FailReason::DiveBlocked:
            return "abort:dive_blocked";
        case FailReason::DiveDeep:
            return "abort:dive_deep";
        case FailReason::NoWater:
            return "abort:no_water";
    }
    return "abort:?";
}

// The outcome of a trip a failed leg ends (RpgStatus::End): a timed-out leg TimedOut, a stuck walk or a bot off the
// mesh Stuck, a way awareness found blocked Danger (AS18c), every other failure Abandoned
constexpr StatusEnd::Outcome FailOutcome(FailReason reason)
{
    switch (reason)
    {
        case FailReason::Timeout:
            return StatusEnd::Outcome::TimedOut;
        case FailReason::Stuck:
        case FailReason::OffMesh:
            return StatusEnd::Outcome::Stuck;
        case FailReason::WayBlocked:
            return StatusEnd::Outcome::Danger;
        default:
            return StatusEnd::Outcome::Abandoned;
    }
}

inline char const* TransportSource(TransportEvent event)
{
    switch (event)
    {
        case TransportEvent::Attempt:
            return "attempt";
        case TransportEvent::Boarded:
            return "boarded";
        case TransportEvent::Arrived:
            return "arrived";
        case TransportEvent::Missed:
            return "missed";
        case TransportEvent::Leave:
            return "leave";
        case TransportEvent::StuckAboard:
            return "stuck_aboard";
        case TransportEvent::NoExit:
            return "no_exit";
        case TransportEvent::OffFirst:
            return "off_first";
        case TransportEvent::Lost:
            return "lost";
        case TransportEvent::Back:
            return "back";
        case TransportEvent::Cross:
            return "cross";
        case TransportEvent::Crossed:
            return "crossed";
        case TransportEvent::CrossFailed:
            return "cross_failed";
        case TransportEvent::CrossCut:
            return "cross_cut";
        case TransportEvent::NoCrossing:
            return "no_crossing";
        case TransportEvent::Place:
            return "place";
        case TransportEvent::OffDeck:
            return "off_deck";
        case TransportEvent::Fight:
            return "fight";
        case TransportEvent::FollowTimeout:
            return "follow_timeout";
        case TransportEvent::Left:
            return "left";
        case TransportEvent::StrandedHearth:
            return "stranded_hearth";
        case TransportEvent::LetGo:
            return "let_go";
    }
    return "?";
}

enum class Verdict : std::uint8_t
{
    Apply,   // the answer to the latest request, still on its map and young
    Drop,    // an answer to an older request: keep waiting
    Refresh  // the bot changed maps or the answer is too old: the route is asked again (Resubmit)
};

// Whether a route ask stops the bot's move first (pathing G541, INTERFACE 1: from its ask the trip owns the bot's
// move): one the trip did not order would carry the bot past GOAL_YARDS from where it asked and the answer is refused
// Moved. carried: the move is not the bot's to stop (a taxi, a transport, a fall, a jump or a knockback)
constexpr bool AskStopsMove(bool moving, bool ownsMove, bool carried) { return moving && !ownsMove && !carried; }

inline Verdict Judge(RouteWait const& wait, std::uint32_t answerId, std::uint32_t botMapId, std::uint32_t nowMs)
{
    if (answerId != wait.requestId)
        return Verdict::Drop;
    if (botMapId != wait.mapId || nowMs - wait.requestedMs > TravelRoute::ANSWER_KEEP_MS)
        return Verdict::Refresh;
    return Verdict::Apply;
}

inline Verdict Judge(RouteWait const& wait, std::uint32_t answerId, Point const& bot, std::uint32_t nowMs)
{
    Verdict const verdict = Judge(wait, answerId, bot.mapId, nowMs);
    if (verdict == Verdict::Apply && wait.start && Distance(*wait.start, bot) > GOAL_YARDS)
        return Verdict::Refresh;
    return verdict;
}

// Why the route is asked again (WT64f; a leg that fails NoAnswer writes it in its trip row no_answer, world-log.md):
// no answer before the wait ran out (Late), only an answer to an older request (Stale), or the latest request's
// answer refused by Judge: the bot changed maps (OtherMap), the answer is older than ANSWER_KEEP_MS (Old) or the bot
// stands more than GOAL_YARDS from where it asked (Moved). answerId: the answer taken, none without one
enum class AskWhy : std::uint8_t
{
    Late,
    Stale,
    OtherMap,
    Old,
    Moved
};

inline AskWhy WhyAskAgain(RouteWait const& wait, std::optional<std::uint32_t> answerId, Point const& bot,
                          std::uint32_t nowMs)
{
    if (!answerId)
        return AskWhy::Late;
    if (*answerId != wait.requestId)
        return AskWhy::Stale;
    if (bot.mapId != wait.mapId)
        return AskWhy::OtherMap;
    if (nowMs - wait.requestedMs > TravelRoute::ANSWER_KEEP_MS)
        return AskWhy::Old;
    return AskWhy::Moved;
}

inline char const* AskWhyWord(AskWhy why)
{
    switch (why)
    {
        case AskWhy::Late:
            return "late";
        case AskWhy::Stale:
            return "stale";
        case AskWhy::OtherMap:
            return "other_map";
        case AskWhy::Old:
            return "old";
        case AskWhy::Moved:
            return "moved";
    }
    return "late";
}

// A late or lost answer is no failed leg: the route is asked again from where the bot stands, at most MAX_RESUBMITS
// times per trip (the trip's deadline bounds them too); false: the leg fails as NoAnswer
inline bool Resubmit(Trip& trip)
{
    if (trip.resubmits >= MAX_RESUBMITS)
        return false;
    ++trip.resubmits;
    return true;
}

// A start refused where the bot stood, and the rescue moved it onto joined floor: the trip asks its route once more
// from there instead of ending (PD.5). Once per trip; false: the leg fails as NoRoute
inline bool AskAfterRescue(Trip& trip, RescueMove const& move)
{
    if (trip.rescueAsked || !move.moved || !move.joined)
        return false;
    trip.rescueAsked = true;
    return true;
}

// A fly leg's points (WU9 review NOTE 3): the takeoff, a climb point FLY_CLIMB_YARDS on at the first flight point's
// height, the planned flight points, a descent point FLY_CLIMB_YARDS before the landing at the last one's height, and
// the landing. The plan's takeoff and landing ramps are straight lines over the first and last gap that no terrain
// check saw: the bot climbs and descends steeply near the ends instead
inline std::vector<Waypoint> FlyWaypoints(Leg const& leg)
{
    std::vector<Point> const& planned = leg.flightPoints;
    if (planned.size() < 3)
        return {{leg.from, NO_NODE}, {leg.to, NO_NODE}};
    auto const toward = [](Point const& from, Point const& to, float z)
    {
        float const gap = std::hypot(to.x - from.x, to.y - from.y);
        float const share = gap > 0.0f ? std::min(FLY_CLIMB_YARDS, gap / 2.0f) / gap : 0.0f;
        return Point{from.mapId, from.x + (to.x - from.x) * share, from.y + (to.y - from.y) * share, z};
    };
    Point const& takeoff = planned.front();
    Point const& landing = planned.back();
    std::vector<Waypoint> points;
    points.reserve(planned.size() + 2);
    points.push_back({takeoff, NO_NODE});
    points.push_back({toward(takeoff, planned[1], planned[1].z), NO_NODE});
    for (std::size_t k = 1; k + 1 < planned.size(); ++k)
        points.push_back({planned[k], NO_NODE});
    points.push_back({toward(landing, planned[planned.size() - 2], planned[planned.size() - 2].z), NO_NODE});
    points.push_back({landing, NO_NODE});
    return points;
}

// The real-height check's rule (the follower samples the ground ahead on the map thread, buildings included, once per
// reached waypoint): a target below the highest sample + FLY_MIN_CLEARANCE_YARDS climbs to that sample + the bot's
// clearance, at most FLY_RAISE_CAP_YARDS above the plan; samples at or below FLY_NO_GROUND are no ground
inline float RequiredZ(std::vector<float> const& samples, float plannedZ, float clearance)
{
    float highest = FLY_NO_GROUND;
    for (float const sample : samples)
        if (std::isfinite(sample) && sample > highest)
            highest = sample;
    if (highest <= FLY_NO_GROUND || plannedZ >= highest + FLY_MIN_CLEARANCE_YARDS)
        return plannedZ;
    return std::min(highest + std::max(clearance, FLY_MIN_CLEARANCE_YARDS), plannedZ + FLY_RAISE_CAP_YARDS);
}

// The points a leg passes: its start, then for a walk every graph node in order, then its end. Points within
// SAME_POINT_YARDS of the previous one merge (a leg starting or ending on a node). A fly leg's: FlyWaypoints.
// nodeAt(index) -> Point
template <class NodeAt>
std::vector<Waypoint> Waypoints(Leg const& leg, NodeAt const& nodeAt)
{
    if (leg.type == LegType::Fly)
        return FlyWaypoints(leg);
    std::vector<Waypoint> points{{leg.from, NO_NODE}};
    auto const add = [&points](Point const& at, std::uint32_t node)
    {
        Waypoint& last = points.back();
        if (at.mapId == last.at.mapId && Distance(at, last.at) <= SAME_POINT_YARDS)
        {
            if (node != NO_NODE)
                last.node = node;
            return;
        }
        points.push_back({at, node});
    };
    if (leg.type == LegType::Walk)
    {
        for (std::uint32_t const node : leg.nodes)
            add(nodeAt(node), node);
    }
    else if (!leg.nodes.empty())
        add(nodeAt(leg.nodes.front()), leg.nodes.front());
    add(leg.to, leg.type != LegType::Walk && !leg.nodes.empty() ? leg.nodes.back() : NO_NODE);
    return points;
}

// A new leg's record: a combat stretch running at the leg change counts for the new leg from now
inline LegRecord NextRecord(LegRecord const& before, std::uint32_t nowMs)
{
    LegRecord next;
    next.combatSinceMs = before.combatSinceMs ? std::max<std::uint32_t>(nowMs, 1) : 0;
    return next;
}

// The bot's engine as PlayerbotAI changes it (out of combat, in combat, dead)
enum class Life : std::uint8_t
{
    Calm,
    Combat,
    Dead
};

// A travelling bot's engine change or death (map thread): closes a running combat stretch, opens one in combat, and
// counts a death for the trip and, while a leg runs, for the leg
inline void NoteLife(Trip& trip, Life life, std::uint32_t nowMs)
{
    LegRecord& record = trip.record;
    if (record.combatSinceMs)
    {
        record.combatMs += nowMs - record.combatSinceMs;
        record.combatSinceMs = 0;
    }
    if (life == Life::Combat)
    {
        record.combatSinceMs = std::max<std::uint32_t>(nowMs, 1);
        if (trip.seenInFlight && trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == LegType::Fly)
            trip.foughtInFlight = true;
    }
    else if (life == Life::Dead)
    {
        trip.deaths = static_cast<std::uint8_t>(std::min(trip.deaths + 1, 255));
        if (trip.legIdx < trip.legs.size())
            record.deaths = static_cast<std::uint8_t>(std::min(record.deaths + 1, 255));
    }
}

// A follower tick on the current leg
inline void NoteTick(Trip& trip, bool mounted)
{
    ++trip.record.ticks;
    if (mounted)
        ++trip.record.mountedTicks;
}

// A fly leg's mount try that really happened (the glue skips tries in combat or while casting: those do not count)
inline void NoteMountTry(Trip& trip, std::uint32_t nowMs)
{
    if (trip.mountTries < 255)
        ++trip.mountTries;
    trip.mountTriedMs = nowMs;
}

// A fly leg's try at the mount owner's verdict (MountToFly, WT44): MountRules::FlyTryOf, then the count. Refused and
// Cast are real tries (NoteMountTry); Refused leaves the verdict's word for the fly_leg_failed row (nomount, on_foot)
inline MountRules::FlyTry TakeFlyTry(Trip& trip, MountRules::Verdict const& verdict, bool settled, std::uint32_t nowMs)
{
    MountRules::FlyTry const step = MountRules::FlyTryOf(verdict, settled);
    if (step == MountRules::FlyTry::Refused || step == MountRules::FlyTry::Cast)
        NoteMountTry(trip, nowMs);
    if (step == MountRules::FlyTry::Refused)
        trip.mountWhy = verdict.why;
    return step;
}

// The leg's time in combat until now (a running stretch included)
inline std::uint32_t CombatMs(LegRecord const& record, std::uint32_t nowMs)
{
    return record.combatMs + (record.combatSinceMs ? nowMs - record.combatSinceMs : 0);
}

inline float CombatSeconds(LegRecord const& record, std::uint32_t nowMs)
{
    return static_cast<float>(CombatMs(record, nowMs)) / 1000.0f;
}

// How the bot went on the leg, from its follower ticks: foot (never mounted), mounted (always), part
inline char const* MountWord(LegRecord const& record)
{
    if (!record.mountedTicks)
        return "foot";
    return record.mountedTicks >= record.ticks ? "mounted" : "part";
}

// The FlightFall row's word for a fly leg that came down away from its end (FailReason::Landing), by the bot's height
// above the ground then: combat when it fought after the takeoff and is on the ground (WU11b fix 9: Olina, attacked
// on the descent, dismounted to fight), else fall (fallen or dismounted in the air; Daenlean, killed in the air and
// revived 117 yd up, fought too)
inline char const* LandingWord(Trip const& trip, float heightYards)
{
    return trip.foughtInFlight && heightYards <= AIRBORNE_YARDS ? "combat" : "fall";
}

// The walk_start row's movement word (PA17a): how the bot moves where a walk's start was refused, in this order: in the
// air under its own wings or a flying mount (flying), falling, swimming, on a transport, on a ground mount (mounted),
// else on foot (ground)
inline char const* WalkStartMovement(bool flying, bool falling, bool swimming, bool onTransport, bool mounted)
{
    if (flying)
        return "flying";
    if (falling)
        return "falling";
    if (swimming)
        return "swimming";
    if (onTransport)
        return "transport";
    return mounted ? "mounted" : "ground";
}

// Killed too often: LEG_DEATHS on the leg or TRIP_DEATHS on the trip fail the leg as FailReason::Death
inline bool DiedTooOften(Trip const& trip) { return trip.record.deaths >= LEG_DEATHS || trip.deaths >= TRIP_DEATHS; }

// The trip's third death ends it (AfterFailure); a count past the third, from deaths between two ticks, is the same end
inline bool EndsOnDeaths(Trip const& trip) { return trip.deaths >= TRIP_DEATHS; }

// The bot lands after fly leg legIdx unless the next leg it starts (no-op walks skipped) flies too: a landing there
// would read as a fall on that leg's first tick
inline bool LandsAfter(Trip const& trip, std::uint32_t legIdx)
{
    std::size_t next = static_cast<std::size_t>(legIdx) + 1;
    while (next < trip.legs.size() && IsNoOp(trip.legs[next]))
        ++next;
    return next >= trip.legs.size() || trip.legs[next].type != LegType::Fly;
}

// A walk's "blocked" stamp fails the leg it is read on, but not a fly leg: there it is one left by a walk before
inline bool BlockedFailsLeg(LegType type) { return type != LegType::Fly; }

// Starts leg index (no-op walks skipped); index past the last leg: the trip has arrived
template <class NodeAt>
void StartLeg(Trip& trip, std::uint32_t index, std::uint32_t nowMs, NodeAt const& nodeAt)
{
    while (index < trip.legs.size() && IsNoOp(trip.legs[index]))
        ++index;
    trip.legIdx = index;
    trip.legStartMs = nowMs;
    trip.next = 1;
    trip.walk = {};
    trip.piece = {};
    trip.detourYards = 0.0f;
    trip.approached = false;
    trip.triggered = false;
    trip.doorAskMs = 0;
    trip.taxiActivated = false;
    trip.seenInFlight = false;
    trip.foughtInFlight = false;
    trip.heightChecked = 0;
    trip.landingChecked = false;
    trip.landingLooked = false;
    trip.climbs = 0;
    trip.peakZ = 0.0f;
    trip.mountTries = 0;
    trip.mountTriedMs = 0;
    trip.mountWhy = "";
    trip.boarding = Boarding::Approach;
    trip.sight = TransportSight{};
    trip.sightMs = 0;
    trip.periodMs = 0;
    trip.stateMs = nowMs;
    trip.waitSinceMs = nowMs;
    trip.boardedMs = nowMs;
    trip.departed = false;
    trip.departedMs = 0;
    trip.misses = 0;
    trip.passengerGuid = 0;
    trip.crossing = {};
    trip.farSpent = false;
    trip.placed = false;
    trip.attempted = false;
    trip.boardCombatMs = 0;
    trip.followersWoken = false;
    trip.carHeld = false;
    trip.carLetGo = false;
    trip.leaveAsked = 0;
    trip.joinAsked = 0;
    trip.shortcut = Shortcut::None;
    trip.shortcutAt = 0;
    trip.shortcutNode = NO_NODE;
    trip.shortcutSkipped = 0;
    trip.record = NextRecord(trip.record, nowMs);
    trip.waypoints.clear();
    if (index < trip.legs.size())
        trip.waypoints = Waypoints(trip.legs[index], nodeAt);
}

// The bot walks off the graph now (WT56): its walk leg's waypoint pair is no graph link (the bot's start to a node, the
// last node to the goal, a direct walk)
inline bool WalksOffGraph(Trip const& trip)
{
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Walk || trip.next == 0 ||
        trip.next >= trip.waypoints.size())
        return false;
    return trip.waypoints[trip.next - 1].node == NO_NODE || trip.waypoints[trip.next].node == NO_NODE;
}

// An overdue walk (its walk budget spent, or the bot latched off the mesh; attempted: the follower ordered a move on
// it, offMesh: the give-up found the bot off the mesh). One path for a refused walk (WT.56): a walk off the graph that
// was refused at its start, never moved on or stalled under way fails NoWalk, and the replan leaves it out, within
// MAX_REPLANS; only a bot that moved and stands off the mesh keeps its recovery (OffMesh: the hearth or the snap,
// which a replan's walk would break). A graph link's walk: Stuck after a move, None without one (the trip ends
// stalled)
inline FailReason OverdueWalkReason(Trip const& trip, bool attempted, bool offMesh)
{
    if (attempted && offMesh)
        return FailReason::OffMesh;
    if (WalksOffGraph(trip))
        return FailReason::NoWalk;
    return attempted ? FailReason::Stuck : FailReason::None;
}

// PA117c (pathing PA.26 item 2): a trip leaves its route for its goal near the goal, and joins its route at a node
// ahead near its start, decided as the bot gets there. LEAVE_YARDS is the walk of questing 2's field orders (QS.23: a
// field order is at its place 150 yd from its node); that executor's own arrival (NewRpgQuestExec,
// QuestFieldExec::ArrivesNow) measures straight yards and stays as it is. The follower asks the mesh, whose walked
// yards are these rules' inputs. Near is the route's length, never the straight line (PA.26 item 2, the user
// 2026-12-07): across a cliff the line is short while the way is long, and the mesh's search would run to its node
// limit. The invariant (travel-legs selftest CheckShortcuts):
// - a leave is asked once the route's rest is below LEAVE_YARDS, a join of a point ahead whose route up to it is below
//   LEAVE_YARDS; that length bounds the mesh's search (NewRpgInternal::BoundedWalk). Points are the route's nodes
//   and, since PA163, the stored points of its links (long links are normal, PA.41 item 3). A join's route yards to
//   a node are RouteYardsTo's; to a stored point: for the first link after the bot's start, the straight line to the
//   first stored point past the bot's foot on the link's points (FirstAhead: a point never behind the foot, so the bot
//   is never sent back to the link's node) plus the yards along the points after it; for later links the route
//   yards to the link's node plus the yards along its points. Per link the farthest such point is asked. Whether a
//   leave is asked: the least of the route's rest (RouteRestYards, through the goal) and, per stored point p ahead,
//   the route yards to p (the held link's from the foot, the line to the first point ahead counted too as the link's)
//   plus p's straight line to the goal, below LEAVE_YARDS. That straight line only decides the ask: a goal up stairs
//   lies near a point and far by any way (PA167), so a leave's bound is the route's real rest through the goal (the
//   part a leave replaces), at most LEAVE_YARDS. Roads (PA.51): a road
//   link is one whose two nodes are both road nodes; its yards count ROAD_JOIN_FACTOR times in a join's and
//   ROAD_LEAVE_FACTOR times in a leave's comparison against LEAVE_YARDS, never in the bound (the mesh's search
//   and the route part a way must beat are real yards);
// - a leave or a join is taken only when the mesh found a way of at most LEAVE_YARDS walked and of at most the yards
//   of the route's part it replaces (RouteRestYards, RouteYardsTo: a lower bound, straight where no walked yards are
//   known, so doubt stays on the route; the held link's piece in hand by its stored points from the bot onward,
//   StoredYardsLeft, pathing G509);
// - a join goes to the near side of a link that comes back (pathing-2 PB12): no later stored point of the joined link
//   lies more than REACH_YARDS nearer to the bot than the joined one, unless the mesh had no way to it within the
//   lesser of its route yards and LEAVE_YARDS;
// - each is asked at most once per waypoint of a leg (AskLeave, AskJoin mark it; StartLeg clears the marks, so a new
//   route asks anew);
// - only over walk legs: a leave when every leg left is a walk, a join within the walk leg in hand from its start off
//   the graph, never past a flight, ride or portal;
// - afterwards the walk ends as every walk does: arrived, refused (NoWalk) or at its clock, which keeps the dropped
//   legs' seconds; a leave's or a join's failed walk replans once outside MAX_REPLANS, is no refused end (EndRefused)
//   nor a second stuck walk (StuckAgain), and none of its kind is taken again on the trip (ShortcutFailed)

// A pair of waypoints' yards: the walked yards known for it (knownYards(from, to) < 0: none), never below its straight
// line. knownYards(Waypoint const&, Waypoint const&) -> float
template <class KnownYards>
float PairYards(Waypoint const& from, Waypoint const& to, KnownYards const& knownYards)
{
    return std::max(Distance(from.at, to.at), knownYards(from, to));
}

// The yards left along a link's stored points (walking order, TravelWalk::PointAt) for a bot heading to its far node
// (pathing G509): from the foot of the bot on the points' line (the line's point nearest the bot, the far node its
// last point) to the far node; never below the straight line. A bot at or behind the link's start counts the whole
// line, one beside it the part past its foot; a foot on a later floor only shortens it, so doubt stays on the route.
// O(the link's points)
template <class Points, class Far>
float StoredYardsLeft(Points const& points, bool reversed, Point const& bot, Far const& farAt)
{
    float const straight = TravelWalk::Distance(bot, farAt);
    std::uint32_t const count = static_cast<std::uint32_t>(points.size());
    if (!count)
        return straight;
    // Each segment's foot and the line's yards after it: walked from the far node back to the first point
    float after = 0.0f;
    float best = std::numeric_limits<float>::max();
    float left = straight;
    for (std::uint32_t index = count; index-- > 0;)
    {
        auto const& a = TravelWalk::PointAt(points, reversed, index);
        float bx = farAt.x;
        float by = farAt.y;
        float bz = farAt.z;
        if (index + 1 < count)
        {
            auto const& b = TravelWalk::PointAt(points, reversed, index + 1);
            bx = b.x;
            by = b.y;
            bz = b.z;
        }
        float const sx = bx - a.x;
        float const sy = by - a.y;
        float const sz = bz - a.z;
        float const length = std::sqrt(sx * sx + sy * sy + sz * sz);
        float share = 0.0f;
        if (length > 0.0f)
            share = std::clamp(((bot.x - a.x) * sx + (bot.y - a.y) * sy + (bot.z - a.z) * sz) / (length * length), 0.0f,
                               1.0f);
        float const fx = a.x + sx * share - bot.x;
        float const fy = a.y + sy * share - bot.y;
        float const fz = a.z + sz * share - bot.z;
        float const away = std::sqrt(fx * fx + fy * fy + fz * fz);
        if (away <= best)
        {
            best = away;
            left = after + length * (1.0f - share);
        }
        after += length;
    }
    return std::max(straight, left);
}

// A walk link's stored points in walking order and whether it is a road link (both nodes road nodes, PA.51)
// (PA163b: the points are a view where the caller can (the follower's span of the graph's points, in place, no copy per
// ask), `reversed` says they are stored against the walking order; the selftest's vector is in walking order)
template <class Points>
struct StoredLinkOf
{
    Points points{};
    bool reversed{false};
    bool road{false};
};
using StoredLink = StoredLinkOf<std::vector<Point>>;

// A stored point as a route Point (the graph's points have their own type)
template <class Stored>
Point PointOfStored(Stored const& at)
{
    return Point{at.mapId, at.x, at.y, at.z};
}

// No stored points known: the rules count nodes only, as before PA163
struct NoLinks
{
    StoredLink operator()(Waypoint const&, Waypoint const&) const { return {}; }
};

// The index of the first stored point a bot at `bot` has not passed: the point after the segment whose foot is
// nearest the bot, 0 for a bot at or behind the first point. O(points)
template <class Points>
std::uint32_t FirstAhead(Points const& points, bool reversed, Point const& bot)
{
    std::uint32_t const count = static_cast<std::uint32_t>(points.size());
    std::uint32_t segment = 0;
    float share = 0.0f;
    float best = std::numeric_limits<float>::max();
    for (std::uint32_t index = 0; index + 1 < count; ++index)
    {
        auto const& a = TravelWalk::PointAt(points, reversed, index);
        auto const& b = TravelWalk::PointAt(points, reversed, index + 1);
        float const sx = b.x - a.x;
        float const sy = b.y - a.y;
        float const sz = b.z - a.z;
        float const length = sx * sx + sy * sy + sz * sz;
        float const at =
            length > 0.0f
                ? std::clamp(((bot.x - a.x) * sx + (bot.y - a.y) * sy + (bot.z - a.z) * sz) / length, 0.0f, 1.0f)
                : 0.0f;
        float const fx = a.x + sx * at - bot.x;
        float const fy = a.y + sy * at - bot.y;
        float const fz = a.z + sz * at - bot.z;
        float const away = fx * fx + fy * fy + fz * fz;
        if (away < best)
        {
            best = away;
            segment = index;
            share = at;
        }
    }
    return segment > 0 || share > 0.0f ? segment + 1 : 0;
}

// Visits a link's stored points from the first one ahead (fromFoot: FirstAhead of the bot, its route yards the straight
// line to it, counted footFactor times in the weighted yards; else the first, its route yards the given bases) on,
// with the route yards to each, real and weighted (the yards along the points count `factor` times).
// visit(index, real, weighted) -> whether to go on
template <class Points, class Visit>
void ForStoredAhead(Points const& points, bool reversed, Point const& bot, bool fromFoot, float realBase,
                    float weightedBase, float factor, float footFactor, Visit const& visit)
{
    std::uint32_t const count = static_cast<std::uint32_t>(points.size());
    std::uint32_t const first = fromFoot ? FirstAhead(points, reversed, bot) : 0;
    float real = realBase;
    float weighted = weightedBase;
    if (first >= count)
        return;
    if (fromFoot)
    {
        real = TravelWalk::Distance(bot, TravelWalk::PointAt(points, reversed, first));
        weighted = real * footFactor;
    }
    for (std::uint32_t index = first; index < count; ++index)
    {
        if (index > first)
        {
            float const step = TravelWalk::Distance(TravelWalk::PointAt(points, reversed, index - 1),
                                                    TravelWalk::PointAt(points, reversed, index));
            real += step;
            weighted += step * factor;
        }
        if (!visit(index, real, weighted))
            return;
    }
}

// The route's yards from the bot to the leg in hand's waypoint `to` (trip.next at least): the piece in hand (the
// straight line to the next waypoint, or the held link's yards left where pieceYards knows them), then each waypoint
// pair's (PairYards). pieceYards(Waypoint const& from, Waypoint const& to, Point const& bot) -> float: the walked yards
// from the bot to `to` along the link between the two waypoints (StoredYardsLeft), < 0 where none is held
template <class KnownYards, class PieceYards>
float RouteYardsTo(Trip const& trip, Point const& bot, std::uint32_t to, KnownYards const& knownYards,
                   PieceYards const& pieceYards)
{
    float yards = Distance(bot, trip.waypoints[trip.next].at);
    if (trip.next > 0)
        yards = std::max(yards, pieceYards(trip.waypoints[trip.next - 1], trip.waypoints[trip.next], bot));
    for (std::uint32_t index = trip.next; index < to; ++index)
        yards += PairYards(trip.waypoints[index], trip.waypoints[index + 1], knownYards);
    return yards;
}

// The route's rest: RouteYardsTo the leg's last waypoint, then the waypoint pairs of every leg after it
template <class NodeAt, class KnownYards, class PieceYards>
float RouteRestYards(Trip const& trip, Point const& bot, NodeAt const& nodeAt, KnownYards const& knownYards,
                     PieceYards const& pieceYards)
{
    float yards =
        RouteYardsTo(trip, bot, static_cast<std::uint32_t>(trip.waypoints.size() - 1), knownYards, pieceYards);
    for (std::size_t index = trip.legIdx + 1; index < trip.legs.size(); ++index)
    {
        std::vector<Waypoint> const points = Waypoints(trip.legs[index], nodeAt);
        for (std::size_t at = 1; at < points.size(); ++at)
            yards += PairYards(points[at - 1], points[at], knownYards);
    }
    return yards;
}

// A walk the follower asks the mesh for (AskLeave, AskJoin): its end, and the most walked yards that take it
struct ShortcutAsk
{
    Point to;
    float boundYards{0.0f};
    // PA163: the stored point the ask counts as a route point (a join's end, a leave's least rest): its link's
    // nodes and its index in walking order; none (TravelWalk::NO_POINT) for a node
    std::uint32_t linkFrom{NO_NODE};
    std::uint32_t linkTo{NO_NODE};
    std::uint32_t point{TravelWalk::NO_POINT};
};

// Whether the follower asks the mesh for a leave now: the route's rest (RouteRestYards) to the goal (the last leg's
// end, on the bot's map) is below LEAVE_YARDS, the leave was not asked at this waypoint, none failed on the trip, the
// leg in hand and every leg after it are walks and a graph node is left to walk onto. The ask's bound is the route's
// real rest through the goal, at most LEAVE_YARDS; asking marks the waypoint (Trip::leaveAsked), and so do legs that
// rule a leave out. Whether to ask counts the stored points of the links ahead as route points with their straight
// line to the goal (PA163; see the invariant above; linkOf(from, to) -> StoredLink), roads weighted. O(1) while the
// goal lies farther than LEAVE_YARDS straight (the rest is never shorter than the line), then O(the route's points)
// per call until it is asked
template <class NodeAt, class KnownYards, class PieceYards, class LinkOf>
std::optional<ShortcutAsk> AskLeaveOn(Trip& trip, Point const& bot, NodeAt const& nodeAt, KnownYards const& knownYards,
                                      PieceYards const& pieceYards, LinkOf const& linkOf)
{
    if (trip.leaveFailed || trip.legIdx >= trip.legs.size() || trip.next >= trip.waypoints.size() ||
        trip.leaveAsked == trip.next || trip.shortcut == Shortcut::Leave)
        return std::nullopt;
    Point const goal = trip.legs.back().to;
    if (bot.mapId != goal.mapId || Distance(bot, goal) >= LEAVE_YARDS)
        return std::nullopt;

    bool nodeAhead = false;
    for (std::uint32_t index = trip.next; index < trip.waypoints.size() && !nodeAhead; ++index)
        nodeAhead = trip.waypoints[index].node != NO_NODE;
    for (std::size_t index = trip.legIdx; index < trip.legs.size(); ++index)
    {
        if (trip.legs[index].type != LegType::Walk)
        {
            trip.leaveAsked = trip.next;
            return std::nullopt;
        }
        nodeAhead = nodeAhead || (index > trip.legIdx && !trip.legs[index].nodes.empty());
    }
    if (!nodeAhead)
    {
        trip.leaveAsked = trip.next;
        return std::nullopt;
    }
    // The route's rest through the goal, real and weighted (roads, PA.51): RouteRestYards' sum. One pass over the
    // waypoint pairs ahead with running yards, no container: the least weighted sum of a stored point's route yards
    // and its straight line to the goal is kept beside it, for the ask only
    auto const roadOf = [&linkOf](Waypoint const& from, Waypoint const& to)
    { return from.node != NO_NODE && to.node != NO_NODE && linkOf(from, to).road; };
    float piece = Distance(bot, trip.waypoints[trip.next].at);
    float pieceFactor = 1.0f;
    if (trip.next > 0)
    {
        piece = std::max(piece, pieceYards(trip.waypoints[trip.next - 1], trip.waypoints[trip.next], bot));
        pieceFactor = roadOf(trip.waypoints[trip.next - 1], trip.waypoints[trip.next]) ? ROAD_LEAVE_FACTOR : 1.0f;
    }
    float real = piece;  // the route yards to waypoints[index] as the loop below reaches index
    float weighted = piece * pieceFactor;
    float bestWeighted = std::numeric_limits<float>::max();
    ShortcutAsk ask{goal, 0.0f};
    for (std::uint32_t index = trip.next > 0 ? trip.next - 1 : 0; index + 1 < trip.waypoints.size(); ++index)
    {
        Waypoint const& from = trip.waypoints[index];
        Waypoint const& to = trip.waypoints[index + 1];
        bool const held = index + 1 == trip.next;
        float pairFactor = 1.0f;
        if (from.node != NO_NODE && to.node != NO_NODE)
        {
            auto const link = linkOf(from, to);  // a view: no copy of the points
            float const factor = link.road ? ROAD_LEAVE_FACTOR : 1.0f;
            pairFactor = factor;
            // The held link: the bot stands on it, so its straight line to the first point ahead is the link's yards
            // too
            ForStoredAhead(link.points, link.reversed, bot, held, held ? 0.0f : real, held ? 0.0f : weighted, factor,
                           factor,
                           [&](std::uint32_t point, float, float pointWeighted)
                           {
                               float const rest =
                                   TravelWalk::Distance(TravelWalk::PointAt(link.points, link.reversed, point), goal);
                               if (pointWeighted + rest < bestWeighted)
                               {
                                   bestWeighted = pointWeighted + rest;
                                   ask.linkFrom = from.node;
                                   ask.linkTo = to.node;
                                   ask.point = point;
                               }
                               return true;
                           });
        }
        if (!held)
        {
            float const pair = PairYards(from, to, knownYards);
            real += pair;
            weighted += pair * pairFactor;
        }
    }
    for (std::size_t index = trip.legIdx + 1; index < trip.legs.size(); ++index)
    {
        std::vector<Waypoint> const points = Waypoints(trip.legs[index], nodeAt);
        for (std::size_t at = 1; at < points.size(); ++at)
        {
            float const pair = PairYards(points[at - 1], points[at], knownYards);
            real += pair;
            weighted += pair * (roadOf(points[at - 1], points[at]) ? ROAD_LEAVE_FACTOR : 1.0f);
        }
    }
    if (bestWeighted < weighted)
        weighted = bestWeighted;
    else
        ask = ShortcutAsk{goal, 0.0f};  // the route's own end is the least: no stored point
    if (weighted >= LEAVE_YARDS)
        return std::nullopt;

    trip.leaveAsked = trip.next;
    // PA167: the stored point's straight line decided the ask; a way must beat the route's part it replaces
    ask.boundYards = std::min(real, LEAVE_YARDS);
    return ask;
}

template <class NodeAt, class KnownYards, class PieceYards>
std::optional<ShortcutAsk> AskLeave(Trip& trip, Point const& bot, NodeAt const& nodeAt, KnownYards const& knownYards,
                                    PieceYards const& pieceYards)
{
    return AskLeaveOn(trip, bot, nodeAt, knownYards, pieceYards, NoLinks{});
}

// The graph nodes of a walk leg's waypoints, in order: the leg's nodes as Waypoints reads them
inline std::vector<std::uint32_t> WaypointNodes(std::vector<Waypoint> const& points)
{
    std::vector<std::uint32_t> nodes;
    for (Waypoint const& point : points)
    {
        if (point.node != NO_NODE)
            nodes.push_back(point.node);
    }
    return nodes;
}

// The mesh's answer to a leave (AskLeave): the walked yards of its way, none without one. A way within the ask's bound
// is taken: the leg in hand walks from the waypoint the bot heads on from to the goal, the legs after it are dropped
// and their seconds join its clock (LegTimeoutMs), and its nodes are the ones passed. Returns whether it was taken
inline bool TakeLeave(Trip& trip, ShortcutAsk const& ask, std::optional<float> walkedYards)
{
    if (!walkedYards || *walkedYards > ask.boundYards || trip.legIdx >= trip.legs.size() ||
        trip.next >= trip.waypoints.size())
        return false;
    std::uint32_t last = NO_NODE;
    std::uint32_t skipped = 0;
    auto const skip = [&last, &skipped](std::uint32_t node)
    {
        if (node == NO_NODE || node == last)
            return;
        last = node;
        ++skipped;
    };
    for (std::uint32_t index = trip.next; index < trip.waypoints.size(); ++index)
        skip(trip.waypoints[index].node);
    float seconds = 0.0f;
    for (std::size_t index = trip.legIdx + 1; index < trip.legs.size(); ++index)
    {
        for (std::uint32_t const node : trip.legs[index].nodes)
            skip(node);
        seconds += trip.legs[index].seconds;
    }
    trip.legs.erase(trip.legs.begin() + trip.legIdx + 1, trip.legs.end());
    trip.waypoints.erase(trip.waypoints.begin() + trip.next, trip.waypoints.end());
    trip.waypoints.push_back({ask.to, NO_NODE});
    Leg& leg = trip.legs[trip.legIdx];
    leg.to = ask.to;
    leg.seconds += seconds;
    leg.nodes = WaypointNodes(trip.waypoints);
    trip.walk = {};
    trip.piece = {};
    trip.shortcut = Shortcut::Leave;
    trip.shortcutAt = trip.next;
    trip.shortcutNode = last;
    trip.shortcutSkipped = skipped;
    trip.joinAsked = trip.next;
    return true;
}

// Whether a waypoint is the trip's goal: the last one of its last leg
inline bool IsGoalWaypoint(Trip const& trip, std::uint32_t index)
{
    return trip.legIdx + 1 == trip.legs.size() && index + 1 == trip.waypoints.size();
}

// A node ahead a join may reach (AskJoin): its index in the leg's waypoints, the node, and the walk to it
struct JoinCandidate
{
    std::uint32_t index{0};
    std::uint32_t node{NO_NODE};  // the node of waypoints[index]: a stored point's link ends there
    ShortcutAsk ask;  // a stored point: ask.point is its index, ask.to the point, ask.linkFrom its link's start
};

// The nodes ahead the follower asks the mesh about for a join, farthest first. Asked when the bot heads from the walk
// leg's start off the graph (waypoints[0], no node) for its first waypoint, the join was not asked on this leg, none
// failed on the trip and no change is in hand: each graph node after the first waypoint on this leg whose route up to
// it (RouteYardsTo) is below LEAVE_YARDS, that length its bound, and per link the farthest stored point ahead of the
// bot's foot below it (PA163; the invariant above; linkOf(from, to) -> StoredLink). Where the link comes back towards
// the bot after that point, its later point nearest to the bot is asked before it (PB12). Asking marks the waypoint
// (Trip::joinAsked), so an empty answer is not asked again. O(the leg's waypoints and stored points), once per leg
template <class KnownYards, class LinkOf>
std::vector<JoinCandidate> AskJoinOn(Trip& trip, Point const& bot, KnownYards const& knownYards, LinkOf const& linkOf)
{
    std::vector<JoinCandidate> candidates;
    if (trip.joinFailed || trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Walk ||
        trip.next != 1 || trip.waypoints.size() < 3 || trip.waypoints[0].node != NO_NODE ||
        trip.joinAsked == trip.next || trip.shortcut != Shortcut::None)
        return candidates;
    trip.joinAsked = trip.next;
    float real = Distance(bot, trip.waypoints[1].at);
    float weighted = real;
    for (std::uint32_t index = 2; index < trip.waypoints.size(); ++index)
    {
        Waypoint const& from = trip.waypoints[index - 1];
        Waypoint const& point = trip.waypoints[index];
        bool const onGraph = from.node != NO_NODE && point.node != NO_NODE && point.at.mapId == bot.mapId;
        using Link = std::decay_t<decltype(linkOf(from, point))>;
        Link const link = onGraph ? linkOf(from, point) : Link{};
        float const factor = link.road ? ROAD_JOIN_FACTOR : 1.0f;
        // The link's farthest stored point whose route yards are below LEAVE_YARDS, a point before its node; the first
        // link after the bot's start (waypoints[1] is where it heads) counts from the bot's foot on it
        std::optional<JoinCandidate> stored;
        std::optional<JoinCandidate> back;  // the later point nearest to the bot; its route yards may be over the bound
        float backAway = 0.0f;
        ForStoredAhead(link.points, link.reversed, bot, index == 2, real, weighted, factor, 1.0f,
                       [&](std::uint32_t at, float pointReal, float pointWeighted)
                       {
                           bool const within = pointWeighted < LEAVE_YARDS;
                           if (!within && !stored)
                               return false;
                           Point const p = PointOfStored(TravelWalk::PointAt(link.points, link.reversed, at));
                           JoinCandidate const candidate{index, point.node, {p, pointReal, from.node, point.node, at}};
                           float const away = Distance(bot, p);
                           if (within && Distance(p, point.at) > WAYPOINT_YARDS)
                           {
                               stored = candidate;
                               back.reset();
                               backAway = away - TravelWalk::REACH_YARDS;
                           }
                           else if (stored && away < backAway)
                           {
                               back = candidate;
                               back->ask.boundYards = std::min(pointReal, LEAVE_YARDS);
                               backAway = away;
                           }
                           return true;
                       });
        if (stored)
            candidates.push_back(*stored);
        if (back)
            candidates.push_back(*back);  // asked first: the list is turned round below
        float const pair = PairYards(from, point, knownYards);
        real += pair;
        weighted += pair * factor;
        if (weighted >= LEAVE_YARDS)
            break;  // the nodes after it lie farther along the route

        if (point.node == NO_NODE || point.at.mapId != bot.mapId)
            continue;  // the goal is a leave's

        candidates.push_back({index, point.node, {point.at, real}});
    }
    std::reverse(candidates.begin(), candidates.end());
    return candidates;
}

template <class KnownYards>
std::vector<JoinCandidate> AskJoin(Trip& trip, Point const& bot, KnownYards const& knownYards)
{
    return AskJoinOn(trip, bot, knownYards, NoLinks{});
}

// A join onto the goal's node (the trip's last waypoint) makes its walk the goal walk, whose region search takes no way
// beyond goalWalkBound (GoTo::ApproachBound of the straight line, pathing PA115e): that candidate's bound is the lesser
inline void BoundGoalJoin(Trip const& trip, std::vector<JoinCandidate>& candidates, float goalWalkBound)
{
    for (JoinCandidate& candidate : candidates)
    {
        if (IsGoalWaypoint(trip, candidate.index))
            candidate.ask.boundYards = std::min(candidate.ask.boundYards, goalWalkBound);
    }
}

// The mesh's answers to a join's candidates (AskJoin; walked yards in the same order, none without a way): the first,
// the farthest, within its bound is taken: the waypoints between the bot's start and its node are dropped, and the
// leg's nodes are the ones left. Returns whether one was taken
inline bool TakeJoin(Trip& trip, std::vector<JoinCandidate> const& candidates,
                     std::vector<std::optional<float>> const& walkedYards)
{
    if (trip.legIdx >= trip.legs.size() || trip.next != 1 || trip.shortcut != Shortcut::None)
        return false;
    for (std::size_t asked = 0; asked < candidates.size() && asked < walkedYards.size(); ++asked)
    {
        JoinCandidate const& candidate = candidates[asked];
        std::optional<float> const& walked = walkedYards[asked];
        if (!walked || *walked > candidate.ask.boundYards || candidate.index <= trip.next ||
            candidate.index >= trip.waypoints.size() || trip.waypoints[candidate.index].node != candidate.node)
            continue;
        // A stored point of the link into the candidate's node: the link's own node stays as a waypoint at the point
        // (its walk then starts there, NewRpgRoute WalkLinkTarget); the nodes before it are dropped
        bool const stored = candidate.ask.point != TravelWalk::NO_POINT;
        std::uint32_t const end = stored ? candidate.index - 1 : candidate.index;
        if (stored && trip.waypoints[end].node != candidate.ask.linkFrom)
            continue;
        std::uint32_t skipped = 0;
        for (std::uint32_t index = trip.next; index < end; ++index)
            skipped += trip.waypoints[index].node != NO_NODE ? 1 : 0;
        trip.waypoints.erase(trip.waypoints.begin() + trip.next, trip.waypoints.begin() + end);
        if (stored)
            trip.waypoints[trip.next].at = candidate.ask.to;
        trip.legs[trip.legIdx].nodes = WaypointNodes(trip.waypoints);
        trip.walk = {};
        trip.piece = {};
        trip.shortcut = Shortcut::Join;
        trip.shortcutAt = trip.next;
        trip.shortcutNode = candidate.node;
        trip.shortcutSkipped = skipped;
        trip.leaveAsked = 0;  // a new waypoint in hand
        return true;
    }
    return false;
}

// A leave's or a join's walk failed (AfterFailure): the leg in hand is the one it changed, the bot still headed for
// its waypoint, and the walk failed as a walk does (refused, stuck, timed out). No change of that kind is taken again
// on the trip
inline bool ShortcutFailed(Trip& trip, FailReason reason)
{
    if (trip.shortcut == Shortcut::None || trip.next != trip.shortcutAt ||
        (reason != FailReason::NoWalk && reason != FailReason::NoPath && reason != FailReason::Stuck &&
         reason != FailReason::Timeout))
        return false;
    if (trip.shortcut == Shortcut::Leave)
        trip.leaveFailed = true;
    else
        trip.joinFailed = true;
    return true;
}

// How close a walk leg's waypoint counts as reached: the route's last one GOAL_YARDS, the others WAYPOINT_YARDS. The
// follower orders a waypoint until then, and the probe of a walk off the graph is done there (TravelWalk::ProbePiece)
inline float WaypointReach(Trip const& trip, std::uint32_t index)
{
    return IsGoalWaypoint(trip, index) ? GOAL_YARDS : WAYPOINT_YARDS;
}

// A test's freewalk (TestConstraints::FREEWALK): the current walk leg's waypoints count as passed and its last one is
// where the follower puts the bot; the next StepLeg ends the leg as a walk's (its Travel row, its walk log) wherever
// the bot stands then. Nothing on another leg type or with no waypoint left
inline std::optional<Point> FreeWalkEnd(Trip& trip)
{
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Walk ||
        trip.next >= trip.waypoints.size())
        return std::nullopt;
    trip.next = static_cast<std::uint32_t>(trip.waypoints.size());
    return trip.waypoints.back().at;
}

// A portal or static portal leg has put the bot at its arrival (pathing PA164): on the arrival's map, a map change
// being the portal's own proof; within one map once the bot has used the portal on this leg (Trip::triggered) and
// stands within its arrival reach of the arrival node in three dimensions: PORTAL_EXIT_YARDS, at most
// PORTAL_ARRIVAL_SHARE of the ends' yards. So neither the departure nor the other level of two stops that differ only
// in height counts before the portal is used, nor the departure while its teleport is still to come, and a leg passed
// in the same tick as the portal before it waits for its own use. The reach keeps the landings' spread: the island's
// orb down lands 6.2 yd off its node (ends 16.6 yd apart), Shattrath's portal to the island 26 yd (19,170 yd away)
constexpr float PORTAL_ARRIVAL_SHARE = 0.5f;  // a one-map portal's arrival reach: this share of its ends' yards

// Within a one-map portal's arrival reach of its exit
inline bool AtPortalExit(Leg const& leg, Point const& bot)
{
    return bot.mapId == leg.to.mapId &&
           Distance(bot, leg.to) <= std::min(PORTAL_EXIT_YARDS, Distance(leg.from, leg.to) * PORTAL_ARRIVAL_SHARE);
}

inline bool PortalArrived(Leg const& leg, Point const& bot, bool used)
{
    if (bot.mapId != leg.to.mapId)
        return false;
    if (leg.from.mapId != leg.to.mapId)
        return true;
    return used && AtPortalExit(leg, bot);
}

// World PvP WP67a: the walk leg's waypoints from the one in hand on that `gone` names count as reached: one in the
// reach of a player the bot keeps away from, or behind the bot on its way round one (Steering::GoneRound). Never the
// leg's last one, where the next leg begins or the goal is. How many were passed
template <class Gone>
inline std::uint32_t PassGoneRound(Trip& trip, std::uint32_t mapId, Gone const& gone)
{
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Walk)
        return 0;
    std::uint32_t passed = 0;
    for (; trip.next + 1 < trip.waypoints.size(); ++trip.next, ++passed)
    {
        Point const& at = trip.waypoints[trip.next].at;
        if (at.mapId != mapId || !gone(at))
            break;
        trip.detourYards += ProbedDetourYards(trip);
    }
    return passed;
}

// A portal's use: the leg waits for its teleport and the walk's last order is forgotten, so the landing is no
// displacement (pathing-2 PB13f)
template <class Forget>
inline void UsePortalNote(Trip& trip, Forget&& forget)
{
    trip.triggered = true;
    forget();
}

// Dungeons-4 WJ16b: how often a passing refusal at an instance's door is asked again
constexpr std::uint32_t DOOR_RETRY_MS = 10000;

// A passing refusal at the door: the trigger counts as not sent, the leg's time starts again (the party's own bound
// ends the wait), and the next use comes DOOR_RETRY_MS on
inline void DoorWaits(Trip& trip, std::uint32_t nowMs)
{
    trip.triggered = false;
    trip.legStartMs = nowMs;
    trip.doorAskMs = nowMs + DOOR_RETRY_MS;
}

// A near teleport moves a trip's bot off its walk when it lands beyond a direct walk from the walk's last order; -1
// yards: the walk has no order, nothing is moved
inline bool TeleportMoves(float orderYards) { return orderYards > TravelRoute::DIRECT_YARDS; }

// The current leg's next step. Done, Fail and the others; never Arrived
inline Decision StepLeg(Trip& trip, Observation const& seen)
{
    Leg const& leg = trip.legs[trip.legIdx];
    auto const overdue = [&trip, &seen] { return NextDeadlineMs(trip, seen.nowMs, seen.legMs) < 0; };
    auto const fail = [](FailReason reason) { return Decision{Act::Fail, {}, reason}; };
    auto const within = [&seen](Point const& at, float yards)
    { return seen.bot.mapId == at.mapId && Distance(seen.bot, at) <= yards; };

    switch (leg.type)
    {
        case LegType::Walk:
        {
            if (seen.bot.mapId != leg.to.mapId)
                return fail(FailReason::WrongMap);
            std::uint32_t const count = static_cast<std::uint32_t>(trip.waypoints.size());
            auto const reached = [&](std::uint32_t index)
            { return within(trip.waypoints[index].at, WaypointReach(trip, index)); };
            // The current waypoint, or the one after it when the path went past a node; a probed walk's detour stays
            // on the leg's clock (WalkTimeoutMs)
            for (std::uint32_t passed = 0; passed < WAYPOINTS_PER_TICK && trip.next < count; ++passed)
            {
                std::uint32_t step = 0;
                if (reached(trip.next))
                    step = 1;
                else if (trip.next + 1 < count && reached(trip.next + 1))
                    step = 2;
                else
                    break;
                trip.detourYards += ProbedDetourYards(trip);
                trip.next += step;
            }
            if (trip.next >= count)
                return {Act::Done, leg.to, FailReason::None};
            // A walk off the graph past the deadline did not carry the bot: one path for a refused walk (WT.56,
            // OverdueWalkReason), no_walk and a replan without it; a graph link's walk times out
            if (overdue())
                return fail(WalksOffGraph(trip) ? OverdueWalkReason(trip, true, false) : FailReason::Timeout);
            return {Act::Walk, trip.waypoints[trip.next].at, FailReason::None};
        }
        case LegType::Portal:
        case LegType::StaticPortal:
        {
            if (PortalArrived(leg, seen.bot, trip.triggered))
                return {Act::Done, leg.to, FailReason::None};
            if (overdue())
                return fail(FailReason::NoArrival);
            if (seen.bot.mapId != leg.from.mapId)
                return fail(FailReason::WrongMap);
            if (trip.triggered || (trip.doorAskMs && static_cast<std::int32_t>(trip.doorAskMs - seen.nowMs) > 0))
                return {Act::Wait, leg.to, FailReason::None};
            // From the trigger's (object's) node on, the bot heads for the trigger or object itself (UsePortal,
            // UseStaticPortal), which may lie further than WAYPOINT_YARDS on: turning back to the node would alternate
            // with that walk until the leg timed out
            if (!trip.approached && !within(leg.from, WAYPOINT_YARDS))
                return {Act::Walk, leg.from, FailReason::None};
            trip.approached = true;
            return {leg.type == LegType::Portal ? Act::UseTrigger : Act::UseObject, leg.from, FailReason::None};
        }
        case LegType::Flight:
        {
            if (!seen.inFlight && within(leg.to, LANDING_YARDS))
                return {Act::Done, leg.to, FailReason::None};
            if (seen.inFlight)
            {
                // A flight always ends: no timeout in the air (a bot cannot leave the taxi anyway)
                trip.seenInFlight = true;
                return {Act::Ride, leg.to, FailReason::None};
            }
            if (overdue())
                return fail(FailReason::Timeout);
            if (trip.seenInFlight)
                return fail(FailReason::Landing);
            if (trip.taxiActivated)
                return {Act::Wait, leg.to, FailReason::None};
            if (seen.money < leg.fareCopper)
                return fail(FailReason::Fare);
            if (seen.bot.mapId != leg.from.mapId)
                return fail(FailReason::WrongMap);
            if (!within(leg.from, FLIGHT_MASTER_YARDS))
                return {Act::Walk, leg.from, FailReason::None};
            return {Act::TalkFlightMaster, leg.from, FailReason::None};
        }
        case LegType::Fly:
        {
            if (seen.bot.mapId != leg.to.mapId)
                return fail(FailReason::WrongMap);
            std::uint32_t const count = static_cast<std::uint32_t>(trip.waypoints.size());
            // The landing (on the ground) is reached within WAYPOINT_YARDS, a point in the air within
            // FLY_WAYPOINT_YARDS
            auto const reached = [&](std::uint32_t index)
            { return within(trip.waypoints[index].at, index + 1 == count ? WAYPOINT_YARDS : FLY_WAYPOINT_YARDS); };
            for (std::uint32_t passed = 0; passed < WAYPOINTS_PER_TICK && trip.next < count; ++passed)
            {
                if (reached(trip.next))
                    ++trip.next;
                else if (trip.next + 1 < count && reached(trip.next + 1))
                    trip.next += 2;
                else
                    break;
            }
            if (trip.next >= count)
                return {Act::Done, leg.to, FailReason::None};
            if (seen.flying)
            {
                trip.peakZ = trip.seenInFlight ? std::max(trip.peakZ, seen.bot.z) : seen.bot.z;
                trip.seenInFlight = true;
            }
            else if (trip.seenInFlight)
            {
                // Down after the takeoff: landed at the end (LandedAtEnd: on its floor, not on a roof or a ceiling
                // above it), or fell, was dismounted on the way or stopped above the end
                if (LandedAtEnd(seen.bot, leg.to))
                    return {Act::Done, leg.to, FailReason::None};
                return fail(FailReason::Landing);
            }
            if (overdue())
                return fail(FailReason::Timeout);
            if (!trip.seenInFlight)
            {
                // No takeoff where the bot stands fails at once: the next route starts no fly leg there
                if (!seen.takeoffHere)
                    return fail(FailReason::Takeoff);
                if (!seen.flyingMount)
                {
                    // A try asked for but skipped by the glue (combat, a cast) is asked for again next tick
                    if (trip.mountTries && seen.nowMs - trip.mountTriedMs < FLY_MOUNT_RETRY_MS)
                        return {Act::Wait, leg.from, FailReason::None};
                    if (trip.mountTries >= FLY_MOUNT_TRIES)
                        return fail(FailReason::Takeoff);
                    return {Act::Mount, leg.from, FailReason::None};
                }
            }
            return {Act::Fly, trip.waypoints[trip.next].at, FailReason::None};
        }
        case LegType::Hearth:
        {
            // The hearthstone's teleport is a far teleport (the trip survives it): done on the bind's map near the bind
            if (within(leg.to, HEARTH_ARRIVE_YARDS))
                return {Act::Done, leg.to, FailReason::None};
            if (overdue())
                return fail(FailReason::Timeout);
            if (seen.bot.mapId != leg.from.mapId)
                return fail(FailReason::WrongMap);
            return {Act::UseHearth, leg.to, FailReason::None};
        }
        case LegType::Teleport:
        {
            // The spell's own teleport carries the bot (a far teleport across maps; the trip survives it): done near
            // its landing. Past the timeout where it began the teleport did not carry it: the leg fails as a refused
            // cast does, so the record refuses the class teleport and the replan takes another way
            if (within(leg.to, TELEPORT_ARRIVE_YARDS))
                return {Act::Done, leg.to, FailReason::None};
            if (overdue())
                return fail(FailReason::Teleport);
            if (seen.bot.mapId != leg.from.mapId)
                return fail(FailReason::WrongMap);
            return {Act::CastTeleport, leg.to, FailReason::None};
        }
        case LegType::Transport:
            return StepTransport(trip, seen);
        default:
            return fail(FailReason::Unsupported);
    }
}

// The trip's next step: finished legs are passed (at most LEGS_PER_TICK), then the current leg's step; Arrived after
// the last leg. A transport leg that a finished leg leads to takes its first step on the next tick (Wait now)
template <class NodeAt>
Decision Advance(Trip& trip, Observation seen, NodeAt const& nodeAt)
{
    for (std::uint32_t passed = 0; passed < LEGS_PER_TICK; ++passed)
    {
        if (trip.legIdx >= trip.legs.size())
            return {Act::Arrived, seen.bot, FailReason::None};
        Decision const decision = StepLeg(trip, seen);
        if (decision.act != Act::Done)
            return decision;
        StartLeg(trip, trip.legIdx + 1, seen.nowMs, nodeAt);
        seen.legMs = 0;  // the next leg's clock starts with it
        // An observation is of the leg it was taken on: its stop records and its scan (boardAt, leaveAt, transport)
        // are read once per tick for that leg. A transport leg therefore begins with the next tick's own, never with
        // the empty ones of the leg before it, which would read as "no crossing"
        if (trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == LegType::Transport)
            return {Act::Wait, seen.bot, FailReason::None};
    }
    if (trip.legIdx >= trip.legs.size())
        return {Act::Arrived, seen.bot, FailReason::None};
    return {Act::Wait, seen.bot, FailReason::None};
}

enum class Recovery : std::uint8_t
{
    Replan,  // ask for a new route from where the bot stands
    Abort    // give the trip up (IDLE)
};

// A stuck walk at the waypoint of the trip's last one: the second ends the trip (AfterFailure). What the walk failed
// at is the record's (FailureOf, BotTravel::NoteFailure). A walk heads for its next waypoint, a portal or flight leg
// for its start; a hearth, class teleport or fly leg walks nowhere. Each call keeps the waypoint for the next
inline bool StuckAgain(Trip& trip)
{
    if (trip.legIdx >= trip.legs.size() || trip.waypoints.empty())
        return false;
    LegType const type = trip.legs[trip.legIdx].type;
    if (type == LegType::Hearth || type == LegType::Fly || type == LegType::Teleport)
        return false;  // no walk
    std::uint32_t const last = static_cast<std::uint32_t>(trip.waypoints.size() - 1);
    std::uint32_t const index = type == LegType::Walk ? std::min(trip.next, last) : 0;
    Point const& target = trip.waypoints[index].at;
    bool const again =
        trip.stuckSeen && target.mapId == trip.stuckAt.mapId && Distance(target, trip.stuckAt) <= WAYPOINT_YARDS;
    trip.stuckSeen = true;
    trip.stuckAt = target;
    return again;
}

// The bot is on the route's last walk, on the piece that ends at its last waypoint (the trip's goal)
inline bool WalksToGoal(Trip const& trip)
{
    return trip.legIdx + 1 == trip.legs.size() && trip.legs[trip.legIdx].type == LegType::Walk &&
           !trip.waypoints.empty() && trip.next + 1 == trip.waypoints.size();
}

// The reason of a walk refused for `why` (water-movement WM8b): the water's own on the walk to the goal, else `reason`.
// A leave from the route fails as a walk does, and the trip goes on along its route (ShortcutFailed)
inline FailReason WaterReason(Trip const& trip, TravelWalk::ProbeWhy why, FailReason reason)
{
    if ((reason != FailReason::NoWalk && reason != FailReason::NoPath) || !WalksToGoal(trip) ||
        (trip.shortcut != Shortcut::None && trip.next == trip.shortcutAt))
        return reason;
    switch (why)
    {
        case TravelWalk::ProbeWhy::DiveBlocked:
            return FailReason::DiveBlocked;
        case TravelWalk::ProbeWhy::DiveDeep:
            return FailReason::DiveDeep;
        case TravelWalk::ProbeWhy::NoWater:
            return FailReason::NoWater;
        default:
            return reason;
    }
}

// The refused piece is the route's last walk and ends at its last waypoint (the trip's goal), and the probe found that
// no walk reaches that end: it lies on a navmesh fragment or has no polygon (NoEnd). The fault is the goal's
inline bool GoalUnreachable(Trip const& trip)
{
    if (!WalksToGoal(trip))
        return false;
    TravelWalk::PieceWalk const& piece = trip.piece;
    return piece.For(trip.legIdx, trip.next) && (piece.probe == TravelWalk::Probe::Fragment ||
                                                 (piece.Refused() && piece.why == TravelWalk::ProbeWhy::NoEnd));
}

// A refused walk to the trip's own end ends the trip (G213): the failed leg is the route's last walk, the piece it
// failed on ends at the route's last waypoint, and it failed NoWalk (the probe refused that walk, or it did not carry
// the bot) or NoPath (the last graph link refused at the end). It ends the trip when the same end was refused before on
// this trip (a replan to another end node met the same answer), or at once when the probe found that no walk reaches
// the end itself: the end lies on a navmesh fragment or has no polygon (NoEnd). A search that spent the piece of mesh
// the walk started on short of the end (NoJoin) speaks of that start, not of the end: it replans once (lab6's run
// scn-261122032640 lost five trips that ended at such a first refusal 68-247 yd short; PA12's replans reached them).
// Any other failure, and a first refusal of another kind, replans as before. Each refusal keeps the end for the next
inline bool EndRefused(Trip& trip, FailReason reason)
{
    if ((reason != FailReason::NoWalk && reason != FailReason::NoPath) || trip.legIdx + 1 != trip.legs.size() ||
        trip.legs[trip.legIdx].type != LegType::Walk || trip.waypoints.empty() ||
        trip.next + 1 != trip.waypoints.size())
        return false;
    Point const& end = trip.waypoints.back().at;
    bool const again =
        trip.endRefused && end.mapId == trip.endRefusedAt.mapId && Distance(end, trip.endRefusedAt) <= GOAL_YARDS;
    trip.endRefused = true;
    trip.endRefusedAt = end;
    return again || (reason == FailReason::NoWalk && GoalUnreachable(trip));
}

// The graph edge the bot is on: a walk's two waypoints around it, or a (static) portal's two nodes; {NO_NODE, NO_NODE}
// when an end is no graph node (the bot's start, the goal)
inline std::pair<std::uint32_t, std::uint32_t> StuckEdge(Trip const& trip)
{
    std::pair<std::uint32_t, std::uint32_t> const none{NO_NODE, NO_NODE};
    if (trip.legIdx >= trip.legs.size() || trip.next == 0 || trip.next >= trip.waypoints.size())
        return none;
    LegType const type = trip.legs[trip.legIdx].type;
    if (type != LegType::Walk && type != LegType::Portal && type != LegType::StaticPortal)
        return none;
    std::uint32_t const from = trip.waypoints[trip.next - 1].node;
    std::uint32_t const to = trip.waypoints[trip.next].node;
    if (from == NO_NODE || to == NO_NODE)
        return none;
    return {from, to};
}

static_assert(WAYPOINT_YARDS == TravelWalk::NODE_PASS_YARDS, "a node is passed where the follower reaches it");

// The graph link after the one in hand, within the same walk leg (pathing-2 PB11); {NO_NODE, NO_NODE} where the leg or
// the graph ends at the next waypoint: a portal, dock, flight master, map edge or the goal's walk follows there
inline std::pair<std::uint32_t, std::uint32_t> NextWalkLink(Trip const& trip)
{
    std::pair<std::uint32_t, std::uint32_t> const none{NO_NODE, NO_NODE};
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Walk || trip.next == 0 ||
        trip.next + 1 >= trip.waypoints.size())
        return none;
    std::uint32_t const from = trip.waypoints[trip.next].node;
    std::uint32_t const to = trip.waypoints[trip.next + 1].node;
    if (from == NO_NODE || to == NO_NODE)
        return none;
    return {from, to};
}

// A walk link's stored points as the follower holds them (TravelWalk::PickRows): NO_LINK and no points where it has
// none
template <class Points>
struct LinkRowOf
{
    Points points{};
    bool reversed{false};
    std::uint32_t link{TravelWalk::NO_LINK};
};

// An order through the node in hand (TravelWalk::ThroughTarget): the next link's point and its place
struct ThroughOrder
{
    std::uint32_t point{TravelWalk::NO_POINT};
    Point at;
};

// The order through the next waypoint's node, or none (the order is the link's own). linkOf(from, to) -> LinkRowOf
template <class LinkOf>
std::optional<ThroughOrder> OrderThrough(Trip const& trip, Point const& bot, LinkOf const& linkOf)
{
    auto const [from, to] = NextWalkLink(trip);
    auto const held = StuckEdge(trip);
    if (from == NO_NODE || held.first == NO_NODE || !trip.walk.On(held.first, held.second))
        return std::nullopt;
    Point const& farAt = trip.waypoints[trip.next + 1].at;
    auto const row = linkOf(from, to);
    std::optional<std::uint32_t> const point =
        TravelWalk::ThroughTarget(trip.walk, bot, trip.waypoints[trip.next].at, row.points, row.reversed, farAt);
    if (!point)
        return std::nullopt;
    if (*point == TravelWalk::NO_POINT)
        return ThroughOrder{*point, farAt};
    auto const& at = TravelWalk::PointAt(row.points, row.reversed, *point);
    return ThroughOrder{*point, Point{farAt.mapId, at.x, at.y, at.z}};
}

// The node an order ran through counts as passed (TravelWalk::PastNode): the trip goes on to the next link, whose walk
// begins at the bot's foot on it, never at a point behind. Returns the walk of the link left, whose outcome the caller
// books. The follower calls it before anything that fails a leg, so that a failure names the link the bot is on
template <class LinkOf>
std::optional<TravelWalk::LinkWalk> NotePassed(Trip& trip, Point const& bot, LinkOf const& linkOf)
{
    auto const [from, to] = NextWalkLink(trip);
    auto const held = StuckEdge(trip);
    if (!trip.walk.through || from == NO_NODE || !trip.walk.On(held.first, held.second) ||
        bot.mapId != trip.waypoints[trip.next].at.mapId)
        return std::nullopt;
    Point const& start = trip.waypoints[trip.next - 1].at;
    Point const& node = trip.waypoints[trip.next].at;
    Point const& farAt = trip.waypoints[trip.next + 1].at;
    auto const before = linkOf(held.first, held.second);
    auto const next = linkOf(from, to);
    TravelWalk::LineFoot const foot = TravelWalk::FootOn(next.points, next.reversed, bot, node, farAt);
    float const orderYards =
        trip.walk.throughPoint == TravelWalk::NO_POINT
            ? TravelWalk::Distance(bot, farAt)
            : TravelWalk::Distance(bot, TravelWalk::PointAt(next.points, next.reversed, trip.walk.throughPoint));
    if (!TravelWalk::PastNode(TravelWalk::FootOn(before.points, before.reversed, bot, start, node), foot,
                              TravelWalk::Distance(bot, node), orderYards))
        return std::nullopt;
    TravelWalk::LinkWalk const left = trip.walk;
    ++trip.next;
    TravelWalk::Begin(trip.walk, from, to, next.link, next.points, next.reversed, node, farAt);
    if (trip.walk.mode == TravelWalk::Mode::Stored && foot.along > 0.0f)
    {
        std::uint32_t const last = foot.ahead ? foot.ahead - 1 : TravelWalk::NO_POINT;
        trip.walk.point = TravelWalk::NextPoint(next.points, next.reversed, last, bot, farAt);
        trip.walk.after =
            trip.walk.point == TravelWalk::NO_POINT
                ? TravelWalk::NO_POINT
                : TravelWalk::NextPoint(next.points, next.reversed, trip.walk.point,
                                        TravelWalk::PointAt(next.points, next.reversed, trip.walk.point), farAt);
    }
    return left;
}

// The trip's next route request: the bot's snapshot and the plain copy of its record's live entries
// (FailedAttempts::LiveEntries, taken on the map thread: CONTRACT C3). What this trip's failed legs and the bot's
// earlier trips failed at is in it (a graph link, a walk off the graph, a takeoff spot, a place, flying, the
// hearthstone: TravelRoute::Refusals), so the replan leaves it out
inline TravelRoute::Request NextRequest(TravelRoute::Snapshot const& snapshot, Point const& goal,
                                        std::vector<FailedAttempts::Entry> refused)
{
    TravelRoute::Request request{snapshot, goal};
    request.refused = std::move(refused);
    return request;
}

// A trip may go past the notes of blocked ways that leave it no route (TravelRoute::Request::pastNotes) until one of
// its own legs was given up at a creature: a note refuses the trip that wrote it, not the next one (BE.3)
constexpr bool MayPassNotes(Trip const& trip) { return !trip.wayBlocked; }

// Whether a failed leg goes to the record. Not a search without a route after the trip's own blocked way: the creature
// and the way are noted, and the goal's own entry would refuse the next trip there without a search (BE.11)
constexpr bool NotesFailure(Trip const& trip, FailReason reason)
{
    return reason != FailReason::NoRoute || !trip.wayBlocked;
}

// The reason a trip ends with: awareness AV5a (INTERFACE.md §6), after a blocked way a search that offers no other one
// (nor the hearthstone, an edge of it) ends the trip as blocked (`danger`)
constexpr FailReason EndsAs(Trip const& trip, FailReason reason)
{
    return reason == FailReason::NoRoute && trip.wayBlocked ? FailReason::WayBlocked : reason;
}

// After a failed leg, whose failure the record holds already (FailureOf, BotTravel::NoteFailure; the replan's request
// leaves it out: NextRequest): a new route while replans are left; an unsupported leg or a search without a route
// ends the trip at once (a new search would give the same answer), and so do a second stuck walk at the same
// waypoint (StuckAgain) and a refused walk to the trip's own end that a replan cannot help (EndRefused, G213). A bot
// off the mesh ends its trip at the first such leg: it recovers by hearth or a short move (MoveFarTo), not by replans.
// Deaths: TRIP_DEATHS on the trip end it. A takeoff refused where the bot stands (spotClosed: a no-fly area, a battle,
// indoors, water) replans flying: the record refuses that spot (cause takeoff) and the ones before, so the bot walks to
// the next open point and tries there. Such replans have their own bound, MAX_SPOT_FAILS, outside MAX_REPLANS (a city
// like Dalaran has many closed points in a row); a later one is an ordinary takeoff failure. A leave's or a join's
// failed walk (PA117c, ShortcutFailed) replans once per kind and trip outside MAX_REPLANS: the route it changed may
// still finish
inline Recovery AfterFailure(Trip& trip, FailReason reason, bool spotClosed = false)
{
    bool const spotRetry = reason == FailReason::Takeoff && spotClosed && trip.spotFails < MAX_SPOT_FAILS;
    std::uint32_t const combatSinceMs = trip.record.combatSinceMs;
    trip.wayBlocked = trip.wayBlocked || reason == FailReason::WayBlocked;
    trip.record = LegRecord{};  // the failed leg's record ends (a running combat stretch goes on)
    trip.record.combatSinceMs = combatSinceMs;
    if (spotRetry)
    {
        ++trip.spotFails;
        return Recovery::Replan;
    }
    // A door's lasting refusal too: a new search would find the same portal. And a goal under water that no walk
    // reaches: the walk to it was asked over the whole water, from another node it is the same
    if (reason == FailReason::Unsupported || reason == FailReason::NoRoute || reason == FailReason::OffMesh ||
        reason == FailReason::PortalRefused || reason == FailReason::DiveBlocked || reason == FailReason::DiveDeep ||
        reason == FailReason::NoWater || (reason == FailReason::Death && trip.deaths >= TRIP_DEATHS))
        return Recovery::Abort;
    if (ShortcutFailed(trip, reason))
        return Recovery::Replan;
    if (trip.replans >= MAX_REPLANS)
        return Recovery::Abort;
    if (reason == FailReason::Stuck && StuckAgain(trip))
        return Recovery::Abort;
    if (EndRefused(trip, reason))
        return Recovery::Abort;
    ++trip.replans;
    return Recovery::Replan;
}

// After a fly leg failed and the trip replans (WU11c, WU11b review 2): a bot has no client gravity, so one still up
// stays where the leg failed and every walk replan fails at that spot (Balthas, Farnin no_progress; Elyvia three
// fell_or_swimming 200 yd up) until the trip ends. More than AIRBORNE_YARDS above its floor (the higher of ground and
// water, as BodyZ) it comes down first: on its flying mount by a straight flight down (Descend, StepDescent goes on),
// without one it falls as a player does (Fall). Done: not a fly leg, on the floor, or no floor found
inline Decision StartDescent(Trip& trip, Point const& bot, float groundZ, float waterZ, bool flyingMount,
                             std::uint32_t nowMs)
{
    trip.descending = false;
    trip.endAfterDescent = false;
    Decision const done{Act::Done, bot, FailReason::None};
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Fly)
        return done;
    float const floorZ = BodyZ(bot.z, groundZ, waterZ);
    if (floorZ >= bot.z)
        return done;
    Point const floor{bot.mapId, bot.x, bot.y, floorZ};
    if (!flyingMount)
        return {Act::Fall, floor, FailReason::None};
    trip.descending = true;
    trip.descentTo = floor;
    trip.descentStartMs = nowMs;
    return {Act::Descend, floor, FailReason::None};
}

// The flight down's tick: Done within AIRBORNE_YARDS of the floor (the glue lands the bot), Fall when the flying mount
// is gone on the way, Fail on another map (WrongMap) or after DESCENT_TIMEOUT_MS (Timeout: the replan starts where the
// bot is, as before WU11c), else Descend on. Only Descend keeps the descent
inline Decision StepDescent(Trip& trip, Point const& bot, bool flyingMount, std::uint32_t nowMs)
{
    if (!trip.descending)
        return {Act::Done, bot, FailReason::None};
    Point const floor = trip.descentTo;
    trip.descending = false;
    if (bot.mapId != floor.mapId)
        return {Act::Fail, bot, FailReason::WrongMap};
    if (bot.z - floor.z <= AIRBORNE_YARDS)
        return {Act::Done, floor, FailReason::None};
    Point const below{bot.mapId, bot.x, bot.y, floor.z};
    if (!flyingMount)
        return {Act::Fall, below, FailReason::None};
    if (nowMs - trip.descentStartMs > DESCENT_TIMEOUT_MS)  // unsigned: wraps as getMSTimeDiff does
        return {Act::Fail, bot, FailReason::Timeout};
    trip.descending = true;
    return {Act::Descend, floor, FailReason::None};
}

// An aborting trip (AfterFailure: Abort) whose failed leg was a fly leg comes down first, as StartDescent decides, and
// ends once it is down (WU12b, WU11c review NOTE 1: it hovered where the leg failed). The result is StartDescent's;
// EndsAfterDescent says when the trip ends: at once for Done (nothing to descend), after the flight down or the fall
inline Decision AbortDescent(Trip& trip, FailReason reason, Point const& bot, float groundZ, float waterZ,
                             bool flyingMount, std::uint32_t nowMs)
{
    Decision const down = StartDescent(trip, bot, groundZ, waterZ, flyingMount, nowMs);
    trip.endAfterDescent = true;
    trip.endReason = reason;
    return down;
}

// The descent's decision ends the aborting trip: every act but Descend (Done, Fall, Fail)
inline bool EndsAfterDescent(Trip const& trip, Decision const& down)
{
    return trip.endAfterDescent && down.act != Act::Descend;
}

// A fly leg's real-height check is due: the bot heads for a waypoint in the air the check has not looked at yet
inline bool NeedsHeightCheck(Trip const& trip)
{
    return trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == LegType::Fly &&
           trip.next + 1 < trip.waypoints.size() && trip.heightChecked != trip.next;
}

// The check's result: the ground samples along the way to the next waypoint (RequiredZ) raise it when a building or
// a hill the height map missed stands in the way; true when raised (counted in climbs)
inline bool CheckHeight(Trip& trip, std::vector<float> const& samples)
{
    if (!NeedsHeightCheck(trip))
        return false;
    trip.heightChecked = trip.next;
    Point& target = trip.waypoints[trip.next].at;
    float const z = RequiredZ(samples, target.z, trip.legs[trip.legIdx].flightClearance);
    if (z <= target.z)
        return false;
    target.z = z;
    trip.climbs = static_cast<std::uint16_t>(std::min(trip.climbs + 1, 0xFFFF));
    return true;
}

// On a fly leg's way down (its last two waypoints), within so many yards (2D) of its landing
inline bool NearLanding(Trip const& trip, Point const& bot, float yards)
{
    if (trip.legIdx >= trip.legs.size() || trip.legs[trip.legIdx].type != LegType::Fly || trip.waypoints.size() < 2 ||
        trip.next + 2 < trip.waypoints.size())
        return false;
    Point const& landing = trip.waypoints.back().at;
    return bot.mapId == landing.mapId && std::hypot(bot.x - landing.x, bot.y - landing.y) <= yards;
}

// The landing spot's check (WU11b): a fly leg planned onto an indoor goal (an inn's floor) comes down on the roof
// above it, more than LANDING_YARDS from the leg's end. Once per fly leg, on the descent within LANDING_CHECK_YARDS
// (2D) of the landing, where the bot has the landing's grid loaded, the follower asks whether the landing lies under
// the open sky (the flight map cannot tell: indoors is a WMO property). Every fly leg is checked once (pathing PA73,
// G418), a leg of two waypoints (fewer than 3 planned points: no descent point) too
inline bool NeedsLandingCheck(Trip const& trip, Point const& bot)
{
    return !trip.landingChecked && NearLanding(trip, bot, LANDING_CHECK_YARDS);
}

// The second look, once per fly leg after the check (awareness-supervised AV5c, INTERFACE.md §6): whether a creature
// the bot does not take stands at the landing
inline bool NeedsLandingLook(Trip const& trip, Point const& bot)
{
    return trip.landingChecked && !trip.landingLooked && NearLanding(trip, bot, LANDING_LOOK_YARDS);
}

// The points the check looks at: back from the landing towards the last flight point every LANDING_STEP_YARDS, at
// most LANDING_SEARCH_YARDS, at the landing's height; the farthest first, the landing last. A leg of two waypoints
// runs back towards its takeoff
inline std::vector<Point> LandingLine(Trip const& trip)
{
    std::vector<Waypoint> const& points = trip.waypoints;
    if (points.size() < 2)
        return {};
    Point const& landing = points.back().at;
    Point const& before = points[points.size() >= 3 ? points.size() - 3 : 0].at;
    float const gap = std::hypot(before.x - landing.x, before.y - landing.y);
    std::size_t const steps =
        gap > 0.0f ? static_cast<std::size_t>(std::min(gap, LANDING_SEARCH_YARDS) / LANDING_STEP_YARDS) : 0;
    std::vector<Point> line;
    line.reserve(steps + 1);
    for (std::size_t k = steps; k > 0; --k)
    {
        float const share = static_cast<float>(k) * LANDING_STEP_YARDS / gap;
        line.push_back({landing.mapId, landing.x + (before.x - landing.x) * share,
                        landing.y + (before.y - landing.y) * share, landing.z});
    }
    line.push_back(landing);
    return line;
}

// Open sky over a landing (pathing PA73, G418): its floor (the ground found below it), the terrain's height there and
// the highest surface found searching down from the descent's height; terrain or a roof more than LANDING_SKY_YARDS
// above the floor covers it (a cave under a hill, ice, a hall). The terrain status alone is no such test: a cave's
// floor under its rock can read `outdoors`, and a descent onto it loses the mount in the volume over it and falls
// onto the rock. Arches and canopies with collision cover; a terrain hole has no terrain height (the core's grid reads
// INVALID_HEIGHT there), so only the cover decides
inline bool OpenSky(float floorZ, float terrainZ, float coverZ)
{
    return floorZ > FLY_NO_GROUND && terrainZ <= floorZ + LANDING_SKY_YARDS && coverZ <= floorZ + LANDING_SKY_YARDS;
}

// open(point) -> may a bot stand there outdoors under the open sky (OpenSky); joined(point) -> does the navmesh walk
// from there end at the landing (the walk in's probe; pathing PA56, G356: a point back along the line read outdoors in
// a sealed pocket or inside the rock under the landing). The landing (the line's last point) when it is open; else the
// open point nearest to it that is joined, nearest first (joined asked of open points only); nullopt when none is:
// no landing on the line (PA73: before, a line without any open point kept the planned landing under its roof)
template <class Open, class Joined>
std::optional<std::size_t> LandingIndex(std::vector<Point> const& line, Open const& open, Joined const& joined)
{
    if (line.empty())
        return std::size_t{0};
    std::size_t const landing = line.size() - 1;
    if (open(line[landing]))
        return landing;
    for (std::size_t k = landing; k-- > 0;)
        if (open(line[k]) && joined(line[k]))
            return k;
    return std::nullopt;
}

// Marks the check done. A landing more than SAME_POINT_YARDS from the planned one ends the fly leg there, with the
// descent point moved before it (its real-height check due again: a node can lie off the planned line), and a walk leg
// from there to the planned end follows (the walk in). True when moved
inline bool MoveLanding(Trip& trip, Point const& landing)
{
    trip.landingChecked = true;
    if (trip.legIdx >= trip.legs.size() || trip.waypoints.size() < 2)
        return false;
    Leg& fly = trip.legs[trip.legIdx];
    Point const planned = fly.to;
    if (fly.type != LegType::Fly || landing.mapId != planned.mapId || Distance(landing, planned) <= SAME_POINT_YARDS)
        return false;
    std::size_t const count = trip.waypoints.size();
    // A leg of two waypoints has no descent point: it flies to its landing directly
    if (count >= 3)
    {
        Point const before = trip.waypoints[count - 3].at;
        float const gap = std::hypot(before.x - landing.x, before.y - landing.y);
        float const share = gap > 0.0f ? std::min(FLY_CLIMB_YARDS, gap / 2.0f) / gap : 0.0f;
        trip.waypoints[count - 2].at = {landing.mapId, landing.x + (before.x - landing.x) * share,
                                        landing.y + (before.y - landing.y) * share, before.z};
        if (trip.heightChecked == count - 2)
            trip.heightChecked = 0;
    }
    trip.waypoints[count - 1].at = landing;
    fly.to = landing;
    if (!fly.flightPoints.empty())
        fly.flightPoints.back() = landing;
    Leg walk;
    walk.type = LegType::Walk;
    walk.from = landing;
    walk.to = planned;
    walk.seconds = Distance(landing, planned) / WALK_FLOOR_SPEED;
    trip.legs.insert(trip.legs.begin() + trip.legIdx + 1, std::move(walk));
    return true;
}

// The landing check's outcome (CheckLanding, NewRpgFlyLanding.cpp): the planned landing kept (open sky), moved back
// along the line, moved to a graph node (Node), or refused: the leg fails `landing` before its descent (the glue's
// LegFailed; the record keys the leg) and the replan leaves that landing out
enum class LandingCheck : std::uint8_t
{
    Kept,
    Moved,
    Node,
    Refused
};

// The landing rule (pathing PA73, G418): a fly leg lands under the open sky on floor a walk joins to its end. The
// planned landing when it is open; else the line's joined open point (LandingIndex); else the first of nodes() (the
// graph nodes nearest the end that a walk leaves, nearest first: the glue's pick, asked only here) that is open and
// joined, the walk asked of the first LANDING_NODES open ones only (PA99: a cave's own nodes under its rock, nearest
// the end, are not open and cost no walk; before, they filled the four nodes asked and the mouth was never reached);
// else refused. The refusal and the moves happen before the descent, so the bot never comes down under a roof
template <class Nodes, class Open, class Joined>
LandingCheck ChooseLanding(Trip& trip, std::vector<Point> const& line, Nodes const& nodes, Open const& open,
                           Joined const& joined)
{
    Point const planned = trip.waypoints.empty() ? Point{} : trip.waypoints.back().at;
    if (std::optional<std::size_t> const index = LandingIndex(line, open, joined))
    {
        Point const landing = line.empty() || *index + 1 == line.size() ? planned : line[*index];
        return MoveLanding(trip, landing) ? LandingCheck::Moved : LandingCheck::Kept;
    }
    std::size_t walks = 0;
    for (Point const& node : nodes())
    {
        if (!open(node))
            continue;
        if (joined(node))
            return MoveLanding(trip, node) ? LandingCheck::Node : LandingCheck::Kept;
        if (++walks >= LANDING_NODES)
            break;
    }
    trip.landingChecked = true;
    return LandingCheck::Refused;
}

// Whether a bot that lands there stays LANDING_CLEAR_YARDS off every circle
inline bool ClearOfCircles(Point const& point, std::vector<LandingCircle> const& circles)
{
    return std::none_of(circles.begin(), circles.end(),
                        [&point](LandingCircle const& circle)
                        {
                            return std::hypot(point.x - circle.x, point.y - circle.y) <
                                       circle.radius + LANDING_CLEAR_YARDS &&
                                   std::fabs(point.z - circle.z) <= circle.bandYards + LANDING_BAND_YARDS;
                        });
}

// The second look's rule (awareness-supervised AV5c, INTERFACE.md §6): the landing stays when it is clear of the
// circles; else ChooseLanding once more, a place in a circle not open. A walk in off the graph that began at the old
// landing (the first check's) begins at the new one: the old one lies in a circle, and a walk to it would be shut
template <class Nodes, class Open, class Joined>
LandingCheck ChooseClearLanding(Trip& trip, std::vector<Point> const& line, std::vector<LandingCircle> const& circles,
                                Nodes const& nodes, Open const& open, Joined const& joined)
{
    trip.landingLooked = true;
    if (trip.waypoints.empty() || ClearOfCircles(trip.waypoints.back().at, circles))
        return LandingCheck::Kept;
    std::size_t const legs = trip.legs.size();
    LandingCheck const check = ChooseLanding(
        trip, line, nodes, [&](Point const& point) { return ClearOfCircles(point, circles) && open(point); }, joined);
    std::size_t const next = trip.legIdx + 2;
    if (trip.legs.size() > legs && next < trip.legs.size())
    {
        Leg& walk = trip.legs[next - 1];
        Leg const& after = trip.legs[next];
        if (after.type == LegType::Walk && after.nodes.empty() && Distance(after.from, walk.to) <= SAME_POINT_YARDS)
        {
            walk.to = after.to;
            walk.seconds = Distance(walk.from, walk.to) / WALK_FLOOR_SPEED;
            trip.legs.erase(trip.legs.begin() + static_cast<std::ptrdiff_t>(next));
        }
    }
    return check;
}

// A flight leg's first hop (its first two graph nodes), the edge a failed taxi start is reported on;
// {NO_NODE, NO_NODE} on any other leg and on a flight that a creature's talk starts (Leg::talker)
inline std::pair<std::uint32_t, std::uint32_t> FirstFlightHop(Trip const& trip)
{
    if (trip.legIdx >= trip.legs.size())
        return {NO_NODE, NO_NODE};
    Leg const& leg = trip.legs[trip.legIdx];
    if (leg.type != LegType::Flight || leg.nodes.size() < 2)
        return {NO_NODE, NO_NODE};
    return {leg.nodes[0], leg.nodes[1]};
}

inline WorldTravel::SightPoint FailurePoint(Point const& at) { return {at.mapId, at.x, at.y, at.z}; }

// The failed leg or trip as the record of failed attempts keys it (FailedAttemptRules.h): the walk's graph link or its
// two points off the graph, the ride's stops, the portal's or the taxi path's first hop, the fly leg's air link, the
// hearthstone; the trip's goal and the bot's spot. A stuck book cause reaches this only from a bot on the mesh (an
// off-mesh give-up goes to the recovery, which notes its own spot)
// Awareness AS18c (AS.55): a blocked way's key (FailReason::WayBlocked): a walk off the graph is the piece from the
// bot's spot to its end, not from the piece's old start; any other key as FailureOf gave it (a graph walk's link)
inline FailedAttempts::Failure BlockedFrom(FailedAttempts::Failure failure)
{
    if (failure.leg == FailedAttempts::Leg::OffGraphWalk)
        failure.walkFrom = failure.spot;
    return failure;
}

inline FailedAttempts::Failure FailureOf(Trip const& trip, Point const& goal, Point const& spot)
{
    FailedAttempts::Failure failure;
    failure.goal = FailurePoint(goal);
    failure.spot = FailurePoint(spot);
    if (trip.legIdx >= trip.legs.size())
        return failure;
    Leg const& leg = trip.legs[trip.legIdx];
    failure.goalFault = GoalUnreachable(trip);
    auto const link = [&failure](std::pair<std::uint32_t, std::uint32_t> const& ends, FailedAttempts::Leg kind)
    {
        if (ends.first == NO_NODE || ends.second == NO_NODE)
            return;
        failure.leg = kind;
        failure.fromNode = ends.first;
        failure.toNode = ends.second;
    };
    switch (leg.type)
    {
        case LegType::Walk:
            if (WalksOffGraph(trip))
            {
                failure.leg = FailedAttempts::Leg::OffGraphWalk;
                failure.walkFrom = FailurePoint(trip.waypoints[trip.next - 1].at);
                failure.walkTo = FailurePoint(trip.waypoints[trip.next].at);
                failure.startSide = trip.next == 1;  // the leg's first piece begins at the bot's own spot (PA56)
            }
            else
                link(StuckEdge(trip), FailedAttempts::Leg::GraphWalk);
            break;
        case LegType::Portal:
        case LegType::StaticPortal:
            link(StuckEdge(trip), FailedAttempts::Leg::Portal);
            break;
        case LegType::Flight:
            if (leg.talker)
                failure.leg = FailedAttempts::Leg::TalkFlight;
            else
                link(FirstFlightHop(trip), FailedAttempts::Leg::Taxi);
            break;
        case LegType::Transport:
            if (leg.rideAt + 1 < leg.nodes.size())
                link({leg.nodes[leg.rideAt], leg.nodes[leg.rideAt + 1]}, FailedAttempts::Leg::Ride);
            break;
        case LegType::Fly:
            failure.leg = FailedAttempts::Leg::Fly;
            failure.airLink = leg.air && leg.nodes.size() == 2;
            if (failure.airLink)
            {
                failure.fromNode = leg.nodes.front();
                failure.toNode = leg.nodes.back();
            }
            break;
        case LegType::Hearth:
            failure.leg = FailedAttempts::Leg::Hearth;
            break;
        case LegType::Teleport:
            failure.leg = FailedAttempts::Leg::Teleport;
            break;
        default:
            break;
    }
    return failure;
}

// The cause word of the trip's third death (FailedAttemptRules.h CAUSES)
inline constexpr char const* TRIP_DEATHS_WORD = "trip_deaths";

// The trip's third death also writes its goal's place (cause trip_deaths), whatever its leg is: a death keys only a
// graph link or a walk (cause death), a ride, a taxi, a local piece or a trip between routes would write nothing and
// the next pick could choose the same goal at once. Only the goal is keyed (the leg stays None)
inline std::optional<FailedAttempts::Failure> TripDeathsFailure(Trip const& trip, FailReason reason, Point const& goal,
                                                                Point const& spot)
{
    if (reason != FailReason::Death || !EndsOnDeaths(trip))
        return std::nullopt;
    FailedAttempts::Failure failure;
    failure.goal = FailurePoint(goal);
    failure.spot = FailurePoint(spot);
    return failure;
}

// A trip that ends sick (resurrection sickness: the status update's end, NewRpgStatusEnd.cpp AbortTrip) after
// TRIP_DEATHS deaths writes the same goal entry (pathing PA56): no follower tick ran between its deaths (the bot dead
// or on its corpse run), so the third death's end (TripDeathsFailure) never came. Fewer deaths: nothing
inline std::optional<FailedAttempts::Failure> SickEndFailure(Trip const& trip, Point const& goal, Point const& spot)
{
    return TripDeathsFailure(trip, FailReason::Death, goal, spot);
}

// A refused order on a transport leg's approach to its dock point or on a taxi leg's walk to its flight master (WT.59;
// MoveFarTo's typed end, NoWalk): beside the leg's own link (FailureOf), the walk from where the bot stood to the
// order's target (Trip::lastTarget) is a walk entry of its own. Empty on any other leg or reason
inline std::optional<FailedAttempts::Failure> RefusedOrderWalk(Trip const& trip, FailReason reason, Point const& spot)
{
    if (reason != FailReason::NoWalk || trip.legIdx >= trip.legs.size())
        return std::nullopt;
    LegType const type = trip.legs[trip.legIdx].type;
    if (type != LegType::Transport && type != LegType::Flight)
        return std::nullopt;
    FailedAttempts::Failure failure;
    failure.leg = FailedAttempts::Leg::OffGraphWalk;
    failure.walkFrom = FailurePoint(spot);
    failure.walkTo = FailurePoint(trip.lastTarget);
    failure.spot = failure.walkFrom;
    failure.startSide = true;
    return failure;
}

// A trip's start rows (PA56), each once per trip: the trip decision with its goal at the first route answer, a route
// or none (a trip refused at its first ask has its goal too), and the Travel start event with the trip's clock at the
// first route. Before, the start rows waited for a route estimate above 0 s, so a trip whose first route took 0 s
// wrote them again at its replan (travel_duplicate_starts)
struct StartRows
{
    bool goal{false};   // the trip decision `start` (its goal)
    bool event{false};  // the Travel start event, the clock and the estimate
};

inline StartRows TakeStartRows(Trip& trip, bool routed)
{
    StartRows rows;
    rows.goal = !trip.goalWritten;
    rows.event = routed && !trip.started;
    trip.goalWritten = true;
    trip.started = trip.started || routed;
    return rows;
}

// The whole trip's bound beside the legs' own timeouts: a leg's timeout x MAX_REPLANS can run for hours on a long
// merged walk while the bot counts as busy. Before the first answer the estimate is 0 (the slack only)
inline std::uint32_t TripDeadlineMs(float estimateSeconds)
{
    float const ms = std::min(std::max(estimateSeconds, 0.0f) * WALK_TIMEOUT_FACTOR * 1000.0f, 3.0e9f);
    return static_cast<std::uint32_t>(ms) + TRIP_SLACK_MS;
}

inline bool PastDeadline(std::uint32_t activeMs, float routeSeconds) { return activeMs > TripDeadlineMs(routeSeconds); }

// The trip walks now: its current leg is a walk; past the last leg, an inn errand's steps to the innkeeper
inline bool HasWalkTarget(Trip const& trip, bool bindInn)
{
    return trip.legIdx < trip.legs.size() ? trip.legs[trip.legIdx].type == TravelRoute::LegType::Walk : bindInn;
}

// Questing-classic QC6: the yards ahead on the trip from the bot: its leg's waypoints, then the legs after it from end
// to end. Counted until they pass `most`, so the cost is the few waypoints within it; 0: no route yet
inline float YardsAhead(Trip const& trip, Point const& bot, float most)
{
    float yards = 0.0f;
    Point at = bot;
    for (std::size_t next = trip.next; next < trip.waypoints.size() && yards <= most; ++next)
    {
        yards += Distance(at, trip.waypoints[next].at);
        at = trip.waypoints[next].at;
    }
    for (std::size_t leg = trip.legIdx + 1; leg < trip.legs.size() && yards <= most; ++leg)
        yards += Distance(trip.legs[leg].from, trip.legs[leg].to);
    return yards;
}

// What the bot stands in or on that moves it, read from the core (NewRpgInternal::PassengerOwnsTravel)
struct Aboard
{
    bool transport{false};  // the core's passenger link or the on-transport movement flag
    bool inFlight{false};   // a taxi
    bool vehicle{false};
};

enum class TravelOwner : std::uint8_t
{
    Follower,  // the travel follower moves the bot: its walk budget, off-mesh probe and route clock apply
    Passenger  // the passenger code, a taxi or a vehicle moves it; the follower only steps the leg's own expiry
};

// Who moves the bot on its trip, the one answer for the progress guard's owner and the follower's walk-failure and
// loot gates: a passenger move runs, the bot is getting off a ship first, the current leg is a transport leg, or it is
// aboard, in flight or in a vehicle. Whose boarding a ride is (WT62's BoardedByIntent, StepTravel's ownsBoard) is
// another question
inline TravelOwner OwnerOf(Trip const& trip, bool passengerMoves, Aboard const& aboard)
{
    bool const transportLeg =
        trip.legIdx < trip.legs.size() && trip.legs[trip.legIdx].type == TravelRoute::LegType::Transport;
    bool const passenger = passengerMoves || trip.offFirst.sinceMs || transportLeg || aboard.transport ||
                           aboard.inFlight || aboard.vehicle;
    return passenger ? TravelOwner::Passenger : TravelOwner::Follower;
}
}  // namespace TravelLegs

#endif
