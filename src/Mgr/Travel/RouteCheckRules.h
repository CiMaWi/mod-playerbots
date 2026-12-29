/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_ROUTECHECKRULES_H
#define PLAYERBOTS_ROUTECHECKRULES_H

// `playerbots route check links|pairs` (NV3b, NV11, NV11b): the pure half. The walk a bot makes over a link, modelled
// on the engine's answers as its movement asks them (WalkFollow), a link's class from both directions (ClassifyLink),
// and the gate report's lines (navigation NV1 design §4: tab-separated `check metric key value`, sorted, keys by
// rounded position, never a node id). Header-only so tests/route-check-selftest.cpp runs it without the engine;
// RouteCheck.cpp asks the engine.
//
// One direction (DirectionOf): ok = the walk arrives on navmesh moves only; shortcut = it arrives, but only with a
// straight move off the mesh (not a natural walk); stuck = it gives up; refused = the follower refuses the link; capped
// = WALK_MAX_MOVES moves without arrival, a length cap and not a fault.
// The walk goes as the travel plan's link follower walks (WalkFollow: TravelWalkRules.h, GoToRules.h).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "GoToRules.h"
#include "TravelLegRules.h"
#include "TravelWalkRules.h"

namespace RouteCheck
{
// PathType bits (core PathGenerator.h); RouteCheck.cpp checks them against the engine's enum
constexpr std::uint32_t PATH_NORMAL = 0x01;
constexpr std::uint32_t PATH_SHORTCUT = 0x02;
constexpr std::uint32_t PATH_INCOMPLETE = 0x04;
constexpr std::uint32_t PATH_NOPATH = 0x08;
constexpr std::uint32_t PATH_NOT_USING_PATH = 0x10;
constexpr std::uint32_t PATH_SHORT = 0x20;
constexpr std::uint32_t PATH_FARFROMPOLY = 0xc0;  // FARFROMPOLY_START | FARFROMPOLY_END
static_assert(PATH_NORMAL == TravelWalk::PATH_NORMAL && PATH_INCOMPLETE == TravelWalk::PATH_INCOMPLETE &&
                  PATH_NOPATH == TravelWalk::PATH_NOPATH && PATH_NOT_USING_PATH == TravelWalk::PATH_NOT_USING_PATH &&
                  PATH_SHORT == TravelWalk::PATH_SHORT && (PATH_FARFROMPOLY & TravelWalk::PATH_FARFROMPOLY_END),
              "the follower reads the same PathType bits");

constexpr float OFFMESH_LIMIT = 4.0f;   // yd (3D) from a node to the nearest polygon bots may walk on (NV5's measure)
constexpr float OFFMESH_LISTED = 1.0f;  // yd: the nodes.offmesh rows list nodes over this
constexpr float CAUSE_RADIUS = 20.0f;   // yd (2D): a walk that stopped this near an off-mesh end node blames it

// The gate's check number (PLAN §3.2 check 3)
constexpr char const* CHECK = "3";

struct Vec
{
    float x{0.0f};
    float y{0.0f};
    float z{0.0f};
};

inline float Dist2D(Vec const& a, Vec const& b) { return std::hypot(a.x - b.x, a.y - b.y); }

inline float Dist3D(Vec const& a, Vec const& b)
{
    return std::sqrt(Dist2D(a, b) * Dist2D(a, b) + (a.z - b.z) * (a.z - b.z));
}

constexpr std::uint32_t WALK_MAX_MOVES = 200;

// What a walk's moves were, as bits
constexpr std::uint32_t WALK_MESH = 0x01;        // along a navmesh path
constexpr std::uint32_t WALK_INCOMPLETE = 0x02;  // that path, or the one that chose the order, was INCOMPLETE
constexpr std::uint32_t WALK_FARPOLY = 0x04;     // ... started or ended far from a polygon
constexpr std::uint32_t WALK_STRAIGHT = 0x08;    // a straight line (NOPATH, NOT_USING_PATH, SHORTCUT, SHORT)

// The polygon areas a walk touches (`areas=all` reports them): the bits `AreaBit` makes of the area ids
constexpr std::uint32_t AREA_LAVA = 0x01;
constexpr std::uint32_t AREA_SLIME = 0x02;
constexpr std::uint32_t AREA_FATIGUE = 0x04;  // fatigue water
constexpr std::uint32_t AREA_OTHER = 0x08;    // an area id other than ground, water, steep ground and the above

// The bit of a polygon's area id (the engine's NavTerrain values: ground 1, lava 2, slime 4, water 8, steep 0x10,
// fatigue water 0x20); ground, water, steep ground and no area are the plain ones and make no bit
inline std::uint32_t AreaBit(unsigned area)
{
    switch (area)
    {
        case 0x00:
        case 0x01:
        case 0x08:
        case 0x10:
            return 0;
        case 0x02:
            return AREA_LAVA;
        case 0x04:
            return AREA_SLIME;
        case 0x20:
            return AREA_FATIGUE;
        default:
            return AREA_OTHER;
    }
}

inline std::string AreasWord(std::uint32_t areas)
{
    static constexpr std::array<std::pair<std::uint32_t, char const*>, 4> NAMES{
        {{AREA_FATIGUE, "fatigue"}, {AREA_LAVA, "lava"}, {AREA_SLIME, "slime"}, {AREA_OTHER, "other"}}};
    std::string text;
    for (auto const& [bit, name] : NAMES)
        if (areas & bit)
            text += (text.empty() ? "" : "+") + std::string(name);
    return text.empty() ? "-" : text;
}

// Pieces of a way, first and last point of each
using PointRanges = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

// One engine answer as the walk reads it
struct WalkAnswer
{
    bool result{false};  // CalculatePath's return
    std::uint32_t type{0};
    Vec beforeLast;               // the point before the last one (the first, for two points)
    Vec last;                     // the path's last point
    Vec actualEnd;                // GetActualEndPosition
    float length{0.0f};           // along the path's points
    std::uint32_t pointCount{0};  // the path's points
    std::vector<Vec> points;      // the path's points; only needed when the walk keeps a trace
    std::uint32_t areas{0};       // AREA_* bits of the polygons under the path (set only under `areas=all`)
    // The path's pieces under water, first and last point of each (water-movement WM8a)
    PointRanges dives;
    float swimYd{0.0f};  // CountSwum's: swum at the surface
    float diveYd{0.0f};  // ... and under water
};

// Over water (G35, G53): the engine sets the points of a path owner that is no unit on the ground under them, the
// bed; a swimming unit keeps them at the water level (WorldObject::UpdateAllowedPositionZ). The probe's answer is
// lifted so: the points the walk reads (where it lands, the end its gain is measured at; the length's last step with
// them) and the kept trace. The inner points stay where the engine set them: nothing reads their
// height. A dive's points are under water by intent and keep their heights (water-movement WM8a), but not where the
// dive joins a walk: there it is at the surface, or in a dry room, which has no water level. level(point): the water
// level over a point under water, else no higher than the point; never pulls down
template <class LevelFn>
void LiftToWater(WalkAnswer& answer, LevelFn&& level)
{
    auto const lift = [&level](Vec& point) { point.z = std::max(point.z, level(point)); };
    float const lastStep = answer.pointCount >= 2 ? Dist3D(answer.beforeLast, answer.last) : 0.0f;
    auto const dived = [&answer](std::uint32_t point)
    {
        for (auto const& [from, to] : answer.dives)
            if ((from < point || (!from && !point)) && (point < to || (point == to && point + 1 == answer.pointCount)))
                return true;
        return false;
    };
    if (answer.pointCount < 2 || !dived(answer.pointCount - 2))
        lift(answer.beforeLast);
    if (!answer.pointCount || !dived(answer.pointCount - 1))
    {
        lift(answer.last);
        lift(answer.actualEnd);
    }
    for (std::uint32_t i = 0; i < answer.points.size(); ++i)
        if (!dived(i))
            lift(answer.points[i]);
    if (answer.pointCount >= 2)
        answer.length += Dist3D(answer.beforeLast, answer.last) - lastStep;
}

// The yards an answer is swum (water-movement WM14b), from its points: all of a dive, and of the rest what lies on
// water, told at the middle of each piece of at most this many yards. hops: the connections, which are neither walked
// nor swum
constexpr float SWUM_PIECE = 2.0f;

template <class WaterFn>
void CountSwum(WalkAnswer& answer, PointRanges const& hops, WaterFn&& onWater)
{
    auto const inside = [](PointRanges const& ranges, std::uint32_t point)
    {
        return std::any_of(ranges.begin(), ranges.end(),
                           [point](auto const& range) { return range.first <= point && point < range.second; });
    };
    answer.swimYd = 0.0f;
    answer.diveYd = 0.0f;
    for (std::uint32_t i = 0; i + 1 < answer.points.size(); ++i)
    {
        Vec const& a = answer.points[i];
        Vec const& b = answer.points[i + 1];
        float const yards = Dist3D(a, b);
        if (inside(answer.dives, i))
            answer.diveYd += yards;
        else if (!inside(hops, i))
        {
            int const pieces = std::max(1, static_cast<int>(std::ceil(yards / SWUM_PIECE)));
            for (int piece = 0; piece < pieces; ++piece)
            {
                float const t = (static_cast<float>(piece) + 0.5f) / static_cast<float>(pieces);
                if (onWater(Vec{std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t), std::lerp(a.z, b.z, t)}))
                    answer.swimYd += yards / static_cast<float>(pieces);
            }
        }
    }
}

// One move as the walk counts it
struct WalkStep
{
    Vec land;                // where the bot ends
    float meshYd{0.0f};      // walked along the path
    float straightYd{0.0f};  // walked in a straight line
    Vec straightFrom;        // where that line began
    std::uint32_t areas{0};  // AREA_* bits of the path the bot walked
    float swimYd{0.0f};      // of meshYd: swum at the surface, and under water (CountSwum)
    float diveYd{0.0f};
    PointRanges dives;  // the pieces under water, as points of the trace
};

enum class WalkEnd : std::uint8_t
{
    Arrived,
    Stuck,
    Capped,  // WALK_MAX_MOVES moves
    Refused  // the follower refuses the link (TravelWalk::Verdict::Refuse), nothing walked after it
};

struct WalkResult
{
    TravelWalk::Mode followMode{TravelWalk::Mode::None};  // the follower's last mode (TravelWalk::RowWord)
    WalkEnd end{WalkEnd::Capped};
    std::uint32_t moves{0};
    std::uint32_t kinds{0};  // WALK_* bits of every move
    std::uint32_t areas{0};  // AREA_* bits of every move's path
    float meshYd{0.0f};      // walked along navmesh paths
    float straightYd{0.0f};  // walked in straight lines
    Vec reached;             // where the walk ended
    bool straightSeen{false};
    Vec firstStraight;     // where the first straight move began
    bool swumRead{false};  // whether the next three were counted: only a walk with a trace knows them
    float swimYd{0.0f};
    float diveYd{0.0f};
    PointRanges dives;
};

inline std::uint32_t WalkTypeKinds(std::uint32_t type)
{
    return ((type & PATH_INCOMPLETE) ? WALK_INCOMPLETE : 0u) | ((type & PATH_FARFROMPOLY) ? WALK_FARPOLY : 0u);
}

// One MovePoint order to target on its answer: where the bot ends, how it went and how far (PointMovementGenerator's
// rule); the points it passes go to trace when given. Over water the answer is lifted already (LiftToWater)
inline std::uint32_t LandMove(Vec const& at, Vec const& target, WalkAnswer const& answer, WalkStep& step,
                              std::vector<Vec>* trace)
{
    step = WalkStep{};
    if (!answer.result || (answer.type & (PATH_NOPATH | PATH_NOT_USING_PATH | PATH_SHORTCUT | PATH_SHORT)))
    {
        step.land = target;
        step.straightYd = Dist3D(at, target);
        step.straightFrom = at;
        if (trace)
            trace->push_back(target);
        return WALK_STRAIGHT;
    }
    step.land = answer.last;
    step.areas = answer.areas;
    step.swimYd = answer.swimYd;
    step.diveYd = answer.diveYd;
    if (trace && answer.points.size() > 1)
    {
        // the answer's first point is the trace's last
        std::uint32_t const before = trace->empty() ? 0 : static_cast<std::uint32_t>(trace->size()) - 1;
        for (auto const& [from, to] : answer.dives)
            step.dives.emplace_back(before + from, before + to);
        trace->insert(trace->end(), answer.points.begin() + 1, answer.points.end());
    }
    else if (trace)
        trace->push_back(step.land);
    step.meshYd = answer.length;
    return WALK_MESH | WalkTypeKinds(answer.type);
}

// A move's kinds, yards and areas added to the walk
inline void AddStep(WalkResult& result, std::uint32_t kinds, WalkStep const& step)
{
    if (kinds & WALK_STRAIGHT)
    {
        if (!result.straightSeen)
            result.firstStraight = step.straightFrom;
        result.straightSeen = true;
        result.straightYd += step.straightYd;
    }
    result.meshYd += step.meshYd;
    result.kinds |= kinds;
    result.areas |= step.areas;
    result.swimYd += step.swimYd;
    result.diveYd += step.diveYd;
    result.dives.insert(result.dives.end(), step.dives.begin(), step.dives.end());
}

// The follower's reading of an answer (NewRpgTravelWalk.cpp ReadWalkAnswer): its type, its last step and what its end
// gains on the order from where the bot stands
inline TravelWalk::EngineAnswer FollowAnswer(WalkAnswer const& answer, Vec const& at, Vec const& order)
{
    TravelWalk::EngineAnswer engine;
    engine.result = answer.result;
    engine.type = answer.type;
    engine.gain = Dist3D(at, order) - Dist3D(order, answer.actualEnd);
    return engine;
}

// The link walked (NV22a, NV.20, PA7) as the travel plan's follower walks it (MoveFarToImpl in
// NewRpgTravelWalk.cpp), by its own calls and numbers. points: the stored points it walks (TravelWalk::PickRows; none:
// node to node), reversed: from the last. Each order is Target's, asked once and judged before the move as the
// follower judges it: TravelWalk::Judge first (Fallback sends the rest of the link to the far node, Refuse ends the
// walk where it stands), then GoTo::Carried with the follower's
// reach (an order not carried ends the walk refused), then TravelWalk::StillOrder (the same place ordered again
// without motion ends it refused; a new place starts its strikes and its moved yards afresh, as the follower's new
// destination does). The walk arrives within TravelLegs::WAYPOINT_YARDS of the far node, the follower's waypoint, and
// gets stuck after NO_PROGRESS_STRIKES far-node orders in a row that gain under PROGRESS_YARDS on it. A "no path"
// refuses near the far node or far, as the follower does since WT64g (no stepping stone)
template <class Points, class PathFn>
WalkResult WalkFollow(Vec const& start, Vec const& end, Points const& points, bool reversed, PathFn&& path,
                      std::vector<Vec>* trace = nullptr)
{
    WalkResult result;
    result.end = WalkEnd::Capped;
    TravelWalk::LinkWalk walk;
    TravelWalk::Begin(walk, 0, 1, 0, points, reversed, start, end);
    Vec at = start;
    if (trace)
        trace->push_back(at);
    std::uint32_t idle = 0;
    bool asked = false;  // an order given yet: lastOrder is its place (the follower's walkTo)
    Vec lastOrder;
    std::uint8_t still = 0;  // the follower's walkStill
    bool accepted = false;   // an order to this place accepted: orderedAt is where it was given (walkOrderAt)
    Vec orderedAt;
    while (result.moves < WALK_MAX_MOVES)
    {
        std::uint32_t const point = TravelWalk::Target(walk, points, at, end);
        if (point == TravelWalk::NO_POINT && Dist3D(at, end) <= TravelLegs::WAYPOINT_YARDS)
        {
            result.end = WalkEnd::Arrived;
            break;
        }
        Vec order = end;
        if (point != TravelWalk::NO_POINT)
        {
            auto const& stored = TravelWalk::PointAt(points, walk.reversed, point);
            order = {stored.x, stored.y, stored.z};
        }
        bool const samePlace = asked && order.x == lastOrder.x && order.y == lastOrder.y && order.z == lastOrder.z;
        if (!samePlace)
        {
            still = 0;
            accepted = false;
        }
        asked = true;
        lastOrder = order;
        WalkAnswer const answer = path(at, order);
        TravelWalk::EngineAnswer const engine = FollowAnswer(answer, at, order);
        TravelWalk::Verdict const verdict = TravelWalk::Judge(walk, engine);
        if (verdict == TravelWalk::Verdict::Fallback)
            continue;
        if (verdict == TravelWalk::Verdict::Refuse)
        {
            result.end = WalkEnd::Refused;
            break;
        }
        float const yards = Dist3D(at, order);
        bool const carried = answer.result && ::GoTo::Carried(answer.type, Dist3D(order, answer.actualEnd),
                                                              TravelWalk::REACH_YARDS, yards);
        float const moved = accepted ? Dist3D(at, orderedAt) : std::numeric_limits<float>::max();
        if (!carried || TravelWalk::StillOrder(still, samePlace, moved, yards))
        {
            walk.mode = TravelWalk::Mode::Refused;
            result.end = WalkEnd::Refused;
            break;
        }
        accepted = true;
        orderedAt = at;
        float const before = Dist3D(at, end);
        WalkStep step;
        AddStep(result, LandMove(at, order, answer, step, trace), step);
        ++result.moves;
        at = step.land;
        if (point != TravelWalk::NO_POINT)
            continue;  // a stored point: Judge counts its strikes
        if (before - Dist3D(at, end) >= TravelWalk::PROGRESS_YARDS)
            idle = 0;
        else if (++idle >= TravelWalk::NO_PROGRESS_STRIKES)
        {
            result.end = WalkEnd::Stuck;
            break;
        }
    }
    if (result.end == WalkEnd::Capped && Dist3D(at, end) <= TravelLegs::WAYPOINT_YARDS)
        result.end = WalkEnd::Arrived;
    result.reached = at;
    result.followMode = walk.mode;
    return result;
}

// One direction of a link, by its walk
enum class Direction : std::uint8_t
{
    Ok,        // arrives on navmesh moves only
    Shortcut,  // arrives, but only with a straight move
    Stuck,     // gives up
    Capped,    // WALK_MAX_MOVES moves without arrival
    Refused    // the follower refuses the link; classed as a walk that gives up
};

inline Direction DirectionOf(WalkResult const& walk)
{
    if (walk.end == WalkEnd::Capped)
        return Direction::Capped;
    if (walk.end == WalkEnd::Stuck)
        return Direction::Stuck;
    if (walk.end == WalkEnd::Refused)
        return Direction::Refused;
    return (walk.kinds & WALK_STRAIGHT) ? Direction::Shortcut : Direction::Ok;
}

inline char const* DirectionWord(Direction direction)
{
    switch (direction)
    {
        case Direction::Ok:
            return "ok";
        case Direction::Shortcut:
            return "shortcut";
        case Direction::Stuck:
            return "stuck";
        case Direction::Capped:
            return "capped";
        case Direction::Refused:
            return "refused";
    }
    return "?";
}

inline std::string WalkKindsWord(std::uint32_t kinds)
{
    static constexpr std::array<std::pair<std::uint32_t, char const*>, 4> NAMES{
        {{WALK_MESH, "mesh"}, {WALK_INCOMPLETE, "incomplete"}, {WALK_FARPOLY, "farpoly"}, {WALK_STRAIGHT, "straight"}}};
    std::string text;
    for (auto const& [bit, name] : NAMES)
        if (kinds & bit)
            text += (text.empty() ? "" : "+") + std::string(name);
    return text.empty() ? "-" : text;
}

// A node's lasting name: `map:node:x,y,z` rounded to a yard. The loaded graph keeps no node kind, so the kind is
// always `node` (NV1 design §4)
inline std::string NodeKey(std::uint32_t mapId, float x, float y, float z)
{
    char text[96];
    std::snprintf(text, sizeof(text), "%u:node:%ld,%ld,%ld", mapId, std::lround(x), std::lround(y), std::lround(z));
    return text;
}

inline std::string LinkKey(std::string const& fromKey, std::string const& toKey)
{
    return fromKey + ">" + toKey + ":walk";
}

inline std::string Line(std::string const& metric, std::string const& key, std::string const& value)
{
    return std::string(CHECK) + "\t" + metric + "\t" + key + "\t" + value;
}

// What a link is, from both directions (PLAN §3.2 check 3); the word names the repair
enum class Verdict : std::uint8_t
{
    Ok,           // the forward walk arrives on the mesh
    ReverseOnly,  // only the other way does: this direction is left out
    EndOffMesh,   // neither walk arrives and an end node off the mesh is the cause: the node is moved
    Dead,         // neither walk arrives, no end node is the cause: the link is left out
    Shortcut,     // neither arrives on the mesh, one only with a straight move: left out like dead
    Capped,       // a length cap, not a fault: listed apart
    NoPath        // the report's no-path column (NV.15); no mode lists it since `mode=path` went (PA7)
};

constexpr int VERDICTS = 7;

inline char const* VerdictWord(Verdict verdict)
{
    switch (verdict)
    {
        case Verdict::Ok:
            return "ok";
        case Verdict::ReverseOnly:
            return "reverse-only";
        case Verdict::EndOffMesh:
            return "end-off-mesh";
        case Verdict::Dead:
            return "dead";
        case Verdict::Shortcut:
            return "shortcut";
        case Verdict::Capped:
            return "capped";
        case Verdict::NoPath:
            return "no-path";
    }
    return "?";
}

enum class Cause : std::uint8_t
{
    None,
    From,
    To,
    Both
};

inline char const* CauseWord(Cause cause)
{
    switch (cause)
    {
        case Cause::From:
            return "from";
        case Cause::To:
            return "to";
        case Cause::Both:
            return "both";
        case Cause::None:
            break;
    }
    return "none";
}

// distance: from a node to the nearest polygon bots may walk on, < 0 when there is none in the search box
inline bool IsOffMesh(float distance) { return distance < 0.0f || distance > OFFMESH_LIMIT; }

struct LinkVerdict
{
    Verdict verdict{Verdict::Ok};
    Cause cause{Cause::None};
};

// rev: the reverse walk, null when it was not walked (the forward walk was ok or capped). A walk that arrives with a
// straight move makes the link a shortcut unless the other direction is ok. When both get stuck, an end node is the
// cause when it is off the mesh (over OFFMESH_LIMIT yd from it, or none) and either walk stopped within CAUSE_RADIUS
// yd (2D) of it. A capped reverse makes the link capped: its fault is unknown.
inline LinkVerdict ClassifyLink(WalkResult const& fwd, WalkResult const* rev, Vec const& from, Vec const& to,
                                bool fromOff, bool toOff)
{
    LinkVerdict out;
    Direction const forward = DirectionOf(fwd);
    if (forward == Direction::Ok)
        return out;
    if (forward == Direction::Capped)
    {
        out.verdict = Verdict::Capped;
        return out;
    }
    Direction const reverse = rev ? DirectionOf(*rev) : Direction::Stuck;
    if (reverse == Direction::Ok)
    {
        out.verdict = Verdict::ReverseOnly;
        return out;
    }
    if (reverse == Direction::Capped)
    {
        out.verdict = Verdict::Capped;
        return out;
    }
    if (forward == Direction::Shortcut || reverse == Direction::Shortcut)
    {
        out.verdict = Verdict::Shortcut;
        return out;
    }
    auto const stoppedNear = [&](Vec const& node)
    { return Dist2D(fwd.reached, node) <= CAUSE_RADIUS || (rev && Dist2D(rev->reached, node) <= CAUSE_RADIUS); };
    bool const fromCause = fromOff && stoppedNear(from);
    bool const toCause = toOff && stoppedNear(to);
    if (fromCause || toCause)
    {
        out.verdict = Verdict::EndOffMesh;
        out.cause = fromCause && toCause ? Cause::Both : fromCause ? Cause::From : Cause::To;
    }
    else
        out.verdict = Verdict::Dead;
    return out;
}

// One direction in a row: `<name>=<ok|shortcut|stuck|capped|refused> moves=N kinds=a+b mesh=Y straight=Y at=x,y,z
// [from=x,y,z] [areas=a+b] [swim=Y dive=Y [dives=i-j+i-j]] [walk=<mode>]` (at: where the walk ended; from: where its
// first straight move began; areas: the hazard areas its paths touched, only when there are some; walk: the follower's
// last mode, its walk_link word). swim, dive: the yards swum at the surface and under water, always there in a `pairs`
// report, so a report without them is older than the count; dives: the pieces under water by the indices of their first
// and last point in the pair.path row, from 0
inline std::string DirectionValue(char const* name, WalkResult const& walk)
{
    char text[256];
    std::snprintf(text, sizeof(text), "%s=%s moves=%u kinds=%s mesh=%.0f straight=%.0f at=%.0f,%.0f,%.0f", name,
                  DirectionWord(DirectionOf(walk)), walk.moves, WalkKindsWord(walk.kinds).c_str(), walk.meshYd,
                  walk.straightYd, walk.reached.x, walk.reached.y, walk.reached.z);
    std::string value = text;
    if (walk.straightSeen)
    {
        std::snprintf(text, sizeof(text), " from=%.0f,%.0f,%.0f", walk.firstStraight.x, walk.firstStraight.y,
                      walk.firstStraight.z);
        value += text;
    }
    if (walk.areas)
        value += " areas=" + AreasWord(walk.areas);
    if (walk.swumRead)
    {
        std::snprintf(text, sizeof(text), " swim=%.1f dive=%.1f", walk.swimYd, walk.diveYd);
        value += text;
        for (std::size_t i = 0; i < walk.dives.size(); ++i)
            value += (i ? "+" : " dives=") + std::to_string(walk.dives[i].first) + "-" +
                     std::to_string(walk.dives[i].second);
    }
    TravelWalk::LinkWalk state;
    state.mode = walk.followMode;
    value += std::string(" walk=") + TravelWalk::RowWord(state);
    return value;
}

// A row's value: the class word, then both walks (rev=- when not walked), the cause of an end-off-mesh link
inline std::string LinkValue(LinkVerdict const& verdict, WalkResult const& fwd, WalkResult const* rev, bool notile)
{
    std::string text = std::string(VerdictWord(verdict.verdict)) + " " + DirectionValue("fwd", fwd) + " " +
                       (rev ? DirectionValue("rev", *rev) : std::string("rev=-"));
    if (verdict.verdict == Verdict::EndOffMesh)
        text += std::string(" cause=") + CauseWord(verdict.cause);
    if (notile)
        text += " notile";
    return text;
}

// distance < 0: no polygon within the search box. steep: the nearest polygon of any kind is steep (NAV_GROUND_STEEP)
// and lies within OFFMESH_LIMIT
inline std::string OffMeshValue(float distance, bool steep)
{
    char text[64];
    if (distance < 0.0f)
        std::snprintf(text, sizeof(text), "none%s", steep ? " steep" : "");
    else
        std::snprintf(text, sizeof(text), "%.1f%s", distance, steep ? " steep" : "");
    return text;
}

struct MapCounts
{
    std::uint32_t mapId{0};
    std::uint32_t links{0};
    std::uint32_t byClass[VERDICTS]{};  // index = Verdict
    std::uint32_t chained{0};           // ok links walked in more than one move
    std::uint32_t nodes{0};
    std::uint32_t offMesh{0};   // nodes over OFFMESH_LISTED yd from the mesh (or none)
    std::uint32_t offMesh4{0};  // nodes over OFFMESH_LIMIT yd from the mesh (or none)
    std::uint32_t offMeshSteep{0};

    // capped and no-path links are listed apart, not faults
    std::uint32_t Broken() const
    {
        return links - byClass[static_cast<int>(Verdict::Ok)] - byClass[static_cast<int>(Verdict::Capped)] -
               byClass[static_cast<int>(Verdict::NoPath)];
    }

    void Add(MapCounts const& other)
    {
        links += other.links;
        for (int i = 0; i < VERDICTS; ++i)
            byClass[i] += other.byClass[i];
        chained += other.chained;
        nodes += other.nodes;
        offMesh += other.offMesh;
        offMesh4 += other.offMesh4;
        offMeshSteep += other.offMeshSteep;
    }
};

// The count lines of one map (key = map id) or of all maps (key "all")
inline void AddCountLines(std::vector<std::string>& lines, std::string const& key, MapCounts const& counts)
{
    lines.push_back(Line("links.checked", key, std::to_string(counts.links)));
    for (int i = 0; i < VERDICTS; ++i)
        lines.push_back(Line(std::string("links.class.") + VerdictWord(static_cast<Verdict>(i)), key,
                             std::to_string(counts.byClass[i])));
    lines.push_back(Line("links.chained", key, std::to_string(counts.chained)));
    lines.push_back(Line("nodes.checked", key, std::to_string(counts.nodes)));
    lines.push_back(Line("nodes.class.offmesh", key, std::to_string(counts.offMesh)));
    lines.push_back(Line("nodes.class.offmesh4", key, std::to_string(counts.offMesh4)));
}

// Per node (key = node key): its non-ok links by class, both ends counted. Capped links are not counted.
using NodeLinkCounts = std::map<std::string, std::array<std::uint32_t, 4>>;  // reverse-only, end-off-mesh, dead,
                                                                             // shortcut

inline void CountNodeLink(NodeLinkCounts& counts, Verdict verdict, std::string const& fromKey, std::string const& toKey)
{
    int const slot = verdict == Verdict::ReverseOnly  ? 0
                     : verdict == Verdict::EndOffMesh ? 1
                     : verdict == Verdict::Dead       ? 2
                     : verdict == Verdict::Shortcut   ? 3
                                                      : -1;
    if (slot < 0)
        return;
    ++counts[fromKey][slot];
    ++counts[toKey][slot];
}

inline void AddNodeLinkLines(std::vector<std::string>& lines, NodeLinkCounts const& counts)
{
    for (auto const& [key, n] : counts)
        lines.push_back(Line("nodes.links", key,
                             "reverse-only=" + std::to_string(n[0]) + " end-off-mesh=" + std::to_string(n[1]) +
                                 " dead=" + std::to_string(n[2]) + " shortcut=" + std::to_string(n[3])));
}

// The walk model's command words (NV19), beside the map words: `steep=excluded|<cost>` (steep ground left out, or
// allowed; the cost only names the report since the corner search prices no area, pathing PA115d3) and `areas=`.
// `model=v21` and `mode=follow` name the one model and walk there are
constexpr float STEEP_COST = 40.0f;  // core v21's headless player filter (PathGenerator::CreateFilter)

struct CheckOptions
{
    bool steepGiven{false};
    bool steepExcluded{false};
    float steepCost{STEEP_COST};
    bool areasAll{false};  // `areas=all`: lava allowed, and the walks' areas reported

    bool SteepExcluded() const { return steepGiven && steepExcluded; }

    std::string SteepWord() const
    {
        if (SteepExcluded())
            return "excluded";
        char text[32];
        std::snprintf(text, sizeof(text), "%g", steepCost);
        return text;
    }

    // The report's name part: `v21-follow-40`, `v21-follow-excluded`
    std::string AreasOption() const { return areasAll ? "all" : "default"; }

    std::string Name() const { return "v21-follow-" + SteepWord() + (areasAll ? "-areas" : ""); }
};

inline bool IsCheckWord(std::string const& word)
{
    return word.rfind("model=", 0) == 0 || word.rfind("mode=", 0) == 0 || word.rfind("steep=", 0) == 0 ||
           word.rfind("areas=", 0) == 0;
}

// Applies one IsCheckWord word; false when its value is none of the above
inline bool TakeCheckWord(std::string const& word, CheckOptions& options)
{
    std::string const value = word.substr(word.find('=') + 1);
    if (word.rfind("model=", 0) == 0)
        return value == "v21";
    if (word.rfind("mode=", 0) == 0)
        return value == "follow";
    if (word.rfind("areas=", 0) == 0)
    {
        if (value != "all" && value != "default")
            return false;
        options.areasAll = value == "all";
        return true;
    }
    if (value == "excluded")
    {
        options.steepGiven = true;
        options.steepExcluded = true;
        return true;
    }
    char* end = nullptr;
    float const cost = std::strtof(value.c_str(), &end);
    if (value.empty() || !end || *end || !std::isfinite(cost) || cost <= 0.0f)
        return false;
    options.steepGiven = true;
    options.steepExcluded = false;
    options.steepCost = cost;
    return true;
}

// A pair of points checked like a link without a stored link (`route check pairs`)
struct PairSpec
{
    std::uint32_t mapId{0};
    Vec from;
    Vec to;
    std::string label;
};

// `map x1 y1 z1 x2 y2 z2 [label]`; false for a comment, a blank or a malformed line
inline bool ParsePairLine(std::string const& line, PairSpec& out)
{
    std::istringstream in(line);
    std::string first;
    if (!(in >> first) || first[0] == '#')
        return false;
    PairSpec pair;
    try
    {
        std::size_t used = 0;
        unsigned long const map = std::stoul(first, &used);
        if (used != first.size())
            return false;
        pair.mapId = static_cast<std::uint32_t>(map);
    }
    catch (...)
    {
        return false;
    }
    if (!(in >> pair.from.x >> pair.from.y >> pair.from.z >> pair.to.x >> pair.to.y >> pair.to.z))
        return false;
    std::getline(in >> std::ws, pair.label);
    while (!pair.label.empty() && (pair.label.back() == '\r' || pair.label.back() == ' '))
        pair.label.pop_back();
    out = pair;
    return true;
}

inline std::string PairKey(std::string const& fromKey, std::string const& toKey, std::string const& label)
{
    return fromKey + ">" + toKey + ":pair" + (label.empty() ? "" : "#" + label);
}

// The points of a walk, in order: `x,y,z;x,y,z;...`
inline std::string PathValue(std::vector<Vec> const& points)
{
    std::string text;
    char one[64];
    for (Vec const& point : points)
    {
        std::snprintf(one, sizeof(one), "%.1f,%.1f,%.1f", point.x, point.y, point.z);
        text += (text.empty() ? "" : ";") + std::string(one);
    }
    return text;
}

// The report: count lines per map and in total, the status, then the rows; sorted (by metric, then key)
inline std::vector<std::string> ReportLines(std::vector<MapCounts> const& maps, std::vector<std::string> rows)
{
    MapCounts total;
    for (MapCounts const& counts : maps)
    {
        AddCountLines(rows, std::to_string(counts.mapId), counts);
        total.Add(counts);
    }
    AddCountLines(rows, "all", total);
    rows.push_back(Line("status", "-", total.Broken() == 0 && total.offMesh4 == 0 ? "pass" : "fail"));
    std::sort(rows.begin(), rows.end());
    return rows;
}

// One console line per map
inline std::string SummaryLine(std::string const& name, MapCounts const& counts)
{
    char text[400];
    std::snprintf(text, sizeof(text),
                  "%s: %u links: %u ok (%u chained), %u reverse-only, %u end-off-mesh, %u dead, %u shortcut, %u "
                  "capped, %u no-path; %u nodes, %u over %.0f yd from the mesh, %u over %.0f yd (%u by a steep "
                  "polygon)",
                  name.c_str(), counts.links, counts.byClass[static_cast<int>(Verdict::Ok)], counts.chained,
                  counts.byClass[static_cast<int>(Verdict::ReverseOnly)],
                  counts.byClass[static_cast<int>(Verdict::EndOffMesh)],
                  counts.byClass[static_cast<int>(Verdict::Dead)], counts.byClass[static_cast<int>(Verdict::Shortcut)],
                  counts.byClass[static_cast<int>(Verdict::Capped)], counts.byClass[static_cast<int>(Verdict::NoPath)],
                  counts.nodes, counts.offMesh, OFFMESH_LISTED, counts.offMesh4, OFFMESH_LIMIT, counts.offMeshSteep);
    return text;
}
}  // namespace RouteCheck

#endif
