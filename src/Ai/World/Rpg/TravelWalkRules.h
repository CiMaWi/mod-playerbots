/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef PLAYERBOTS_TRAVELWALKRULES_H
#define PLAYERBOTS_TRAVELWALKRULES_H

// A walk leg along graph links (WT58, WT.43), engine-free. Along a link the bot orders the link's stored points in
// order, thinned to SPACING_YARDS (the traversed link's own points; the opposite link's reversed where only it has
// them; a link without either walks to its far node). Each order is judged on the engine's answer before the move:
// a stored point off the mesh, or one the bot makes no progress towards, sends the rest of the link node to node
// (Fallback); an answer of "no path" is never walked as a straight line: at a stored point it falls back, at the
// far node it refuses the link (the follower fails the leg, the replan leaves the link out). The points stay in the
// graph: the state is an index. NewRpgTravelAction feeds it on the bot's map thread (the route in NewRpgRoute.cpp, the
// judged order of MoveFarToImpl in NewRpgTravelWalk.cpp); tests/travel-walk-selftest.cpp drives it with made-up links
// and answers. The walks off the graph (WT56: the bot's start to its first node, the last node to the goal, a direct
// walk) are probed on the navmesh once, when the bot starts them (ProbePiece): one search, the follower's own call to
// the walk's end (pathing PA115b, PA.23: for a bot the corner search, a way of any length or no way and why), judged as
// the follower's order there (GoTo::ProbeCarried, one reader of the engine's answer) and done where the follower stops
// ordering (the waypoint's reach); the bot walks the points probed (PieceTarget), and a refused walk fails its leg at
// once (TravelLegs::FailReason::NoWalk), so that the replan leaves it out. A goal walk with no floor the walk arrives
// on within the goal's reach (the stand rule's fragment) is refused without a call (StartPiece).

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TravelWalkTypes.h"

namespace TravelWalk
{
// PathType bits (core PathGenerator.h; NewRpgBaseAction.cpp and NewRpgRoute.cpp check them against the engine's enum)
constexpr std::uint32_t PATH_NORMAL = 0x01;
constexpr std::uint32_t PATH_INCOMPLETE = 0x04;  // a partial path: it ends closer to the goal
constexpr std::uint32_t PATH_NOPATH = 0x08;
constexpr std::uint32_t PATH_NOT_USING_PATH = 0x10;     // a player's answer when an end has no polygon: a line
constexpr std::uint32_t PATH_SHORT = 0x20;              // longer than the point limit: replaced by a straight line
constexpr std::uint32_t PATH_FARFROMPOLY_START = 0x40;  // the start lies more than 7 yd from a polygon
constexpr std::uint32_t PATH_FARFROMPOLY_END = 0x80;    // the end lies more than 7 yd from a polygon

// Tuning (WT.40, revisable from the nights' walk_link rows)
constexpr float SPACING_YARDS = 25.0f;  // stored points ordered at least this far apart
// The order is the furthest such point within LOOKAHEAD_YARDS of the bot, moved on at every follower tick: the
// follower ticks about every 5-6 s on a lab with 600 bots (WT58 run 1: 75 ticks in 474 s), and an order shorter than
// a tick's walk (6 s at 14 yd/s mounted: 84 yd) stops the bot at each point (25 yd orders: walks 1.6 times slower)
constexpr float LOOKAHEAD_YARDS = 90.0f;
constexpr float REACH_YARDS = 10.0f;  // a stored point counts as reached this close: the next order starts on the move
constexpr float PROGRESS_YARDS = 2.0f;           // an order whose path end gains less on its point makes no progress
constexpr std::uint8_t NO_PROGRESS_STRIKES = 3;  // orders without progress (or repeated) on one point: fallback

enum class Verdict : std::uint8_t
{
    Walk,
    Fallback,  // not walked: the next order is the far node
    Refuse     // not walked: the link is refused
};

// The engine's answer to one order, read before the move
struct EngineAnswer
{
    bool result{false};     // CalculatePath's return
    std::uint32_t type{0};  // PathType bits
    float gain{0.0f};       // yards the path's end gains on the order's point (from the bot's position)
};

template <class A, class B>
float Distance(A const& a, B const& b)
{
    float const dx = a.x - b.x;
    float const dy = a.y - b.y;
    float const dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The point at index i in walking order
template <class Points>
auto const& PointAt(Points const& points, bool reversed, std::uint32_t i)
{
    return points[reversed ? points.size() - 1 - i : i];
}

// The order after index `after` (NO_POINT: from the link's start): the first point at least SPACING_YARDS from prev;
// NO_POINT (the far node) when none is, or that point lies within SPACING_YARDS / 2 of the far node
template <class Points, class Prev, class Far>
std::uint32_t NextPoint(Points const& points, bool reversed, std::uint32_t after, Prev const& prev, Far const& farAt)
{
    std::uint32_t const count = static_cast<std::uint32_t>(points.size());
    for (std::uint32_t i = after == NO_POINT ? 0 : after + 1; i < count; ++i)
    {
        auto const& at = PointAt(points, reversed, i);
        if (Distance(at, prev) < SPACING_YARDS)
            continue;
        return Distance(at, farAt) < SPACING_YARDS / 2.0f ? NO_POINT : i;
    }
    return NO_POINT;
}

// Every order of a link's points in walking order (the selftest's and the debug log's list)
template <class Points, class From, class Far>
std::vector<std::uint32_t> Thinned(Points const& points, bool reversed, From const& from, Far const& farAt)
{
    std::vector<std::uint32_t> orders;
    std::uint32_t i = NextPoint(points, reversed, NO_POINT, from, farAt);
    while (i != NO_POINT)
    {
        orders.push_back(i);
        i = NextPoint(points, reversed, i, PointAt(points, reversed, i), farAt);
    }
    return orders;
}

// Whose stored points a walk from -> to takes: the traversed link's own (a walkable link with points), else the
// opposite link's reversed, else none. linksOf(node) gives a node's links (members to, pathCount); walkable(link)
// leaves the rides out (a ship's stored points are its voyage)
template <class Link>
struct Rows
{
    Link const* link{nullptr};
    bool reversed{false};
};

template <class Link, class LinksOf, class Walkable>
Rows<Link> PickRows(LinksOf const& linksOf, std::uint32_t from, std::uint32_t to, Walkable const& walkable)
{
    for (Link const& link : linksOf(from))
        if (link.to == to && link.pathCount && walkable(link))
            return {&link, false};
    for (Link const& link : linksOf(to))
        if (link.to == from && link.pathCount && walkable(link))
            return {&link, true};
    return {};
}

// A new link: by its stored points when it has some, else by its nodes
template <class Points, class From, class Far>
void Begin(LinkWalk& walk, std::uint32_t from, std::uint32_t to, std::uint32_t link, Points const& points,
           bool reversed, From const& fromAt, Far const& toAt)
{
    walk = LinkWalk{};
    walk.from = from;
    walk.to = to;
    if (points.empty())
    {
        walk.mode = Mode::Nodes;
        return;
    }
    walk.mode = Mode::Stored;
    walk.link = link;
    walk.reversed = reversed;
    walk.point = NextPoint(points, reversed, NO_POINT, fromAt, toAt);
    if (walk.point != NO_POINT)
        walk.after = NextPoint(points, reversed, walk.point, PointAt(points, reversed, walk.point), toAt);
}

// The order now: the furthest stored point within LOOKAHEAD_YARDS of the bot (past the one it reached), or NO_POINT
// for the far node once the last point is reached or the far node lies within LOOKAHEAD_YARDS. Moving on clears the
// strikes
template <class Points, class Bot, class Far>
std::uint32_t Target(LinkWalk& walk, Points const& points, Bot const& bot, Far const& toAt)
{
    if (walk.mode != Mode::Stored)
        return NO_POINT;
    while (walk.point != NO_POINT)
    {
        bool const reached = Distance(bot, PointAt(points, walk.reversed, walk.point)) <= REACH_YARDS;
        bool const ahead = walk.after != NO_POINT
                               ? Distance(bot, PointAt(points, walk.reversed, walk.after)) <= LOOKAHEAD_YARDS
                               : Distance(bot, toAt) <= LOOKAHEAD_YARDS;
        if (!reached && !ahead)
            break;
        walk.point = walk.after;
        walk.after = walk.point == NO_POINT ? NO_POINT
                                            : NextPoint(points, walk.reversed, walk.point,
                                                        PointAt(points, walk.reversed, walk.point), toAt);
        walk.strikes = 0;
    }
    return walk.point;
}

constexpr float NODE_PASS_YARDS = 5.0f;  // a way or a bot this close to a node passes it (TravelLegs::WAYPOINT_YARDS)

// An order may run through a node (pathing-2 PB11), so that the bot does not halt there. The rule:
// - (a) the link has no stored point left to order and its far node lies within LOOKAHEAD_YARDS (ThroughTarget), (b)
//   the next stretch of the same walk leg is a graph link (TravelLegs::NextWalkLink): the order is the next link's,
//   chosen as Target chooses there;
// - (c) the mesh's whole way to it passes within NODE_PASS_YARDS of the node (JudgeThrough). Refused, no farther point
//   is asked for this node: the order stays the last one given through it, else it is the node, as without the rule;
// - an order once given through the node is never taken back to it while the mesh has a way to its point: the bot may
//   be past the node already;
// - the node then counts as passed by TravelLegs::NotePassed.
// The invariant (travel-legs selftest CheckThroughNodes, searched over drawn routes): every node is passed once and in
// order; no order's target lies behind the bot; each link books one outcome, on itself, and a failure names the link
// the bot is on; where (c) held and no link is shorter than a tick's walk, ticks up to 5 s never leave the bot
// standing at an inner node

// The order through the walk's far node: the next link's stored point (in walking order; NO_POINT: its far node
// nextFar), or none. nodeAt: the node between the two links, where nextPoints begin
template <class Points, class Bot, class Node, class Far>
std::optional<std::uint32_t> ThroughTarget(LinkWalk const& walk, Bot const& bot, Node const& nodeAt,
                                           Points const& nextPoints, bool nextReversed, Far const& nextFar)
{
    if (!walk.Active() || walk.mode == Mode::Refused)
        return std::nullopt;
    if (walk.throughRefused)
        return walk.through ? std::optional<std::uint32_t>(walk.throughPoint) : std::nullopt;
    if (!walk.through &&
        ((walk.mode == Mode::Stored && walk.point != NO_POINT) || Distance(bot, nodeAt) > LOOKAHEAD_YARDS))
        return std::nullopt;
    LinkWalk next;
    Begin(next, walk.to, NO_NODE, NO_LINK, nextPoints, nextReversed, nodeAt, nextFar);
    return Target(next, nextPoints, bot, nextFar);
}

// The nearest place to `bot` on the line from -> the link's points in walking order -> farAt
struct LineFoot
{
    std::uint32_t ahead{0};  // the first stored point past the foot; the points' count: only farAt is
    float along{0.0f};       // yards along the line from `from` to the foot
    float away{0.0f};        // yards from the bot to the foot
};

template <class Points, class Bot, class From, class Far>
LineFoot FootOn(Points const& points, bool reversed, Bot const& bot, From const& from, Far const& farAt)
{
    LineFoot foot;
    foot.away = std::numeric_limits<float>::max();
    std::uint32_t const count = static_cast<std::uint32_t>(points.size());
    ProbePoint a{from.x, from.y, from.z};
    float walked = 0.0f;
    for (std::uint32_t index = 0; index <= count; ++index)
    {
        ProbePoint b{farAt.x, farAt.y, farAt.z};
        if (index < count)
        {
            auto const& at = PointAt(points, reversed, index);
            b = {at.x, at.y, at.z};
        }
        ProbePoint const s{b.x - a.x, b.y - a.y, b.z - a.z};
        float const length = Distance(a, b);
        float share = 0.0f;
        if (length > 0.0f)
            share = std::clamp(((bot.x - a.x) * s.x + (bot.y - a.y) * s.y + (bot.z - a.z) * s.z) / (length * length),
                               0.0f, 1.0f);
        float const away = Distance(bot, ProbePoint{a.x + s.x * share, a.y + s.y * share, a.z + s.z * share});
        if (away < foot.away)
            foot = {index, walked + length * share, away};
        walked += length;
        a = b;
    }
    return foot;
}

// (c): the way (the mesh's points, the bot's place first) comes within NODE_PASS_YARDS of the node
template <class Way, class Node>
bool PassesNode(Way const& way, Node const& node)
{
    if (way.empty())
        return false;
    return FootOn(way, false, node, way.front(), way.back()).away <= NODE_PASS_YARDS;
}

// Whether the bot is past the walk's far node after an order through it: within NODE_PASS_YARDS of the node; or past
// the next link's start, within REACH_YARDS of its line and no nearer to the line of the link before (two lanes of a
// hairpin lie close together: the bot is on the nearer one); or at the place the order ran to, where it would stand
inline bool PastNode(LineFoot const& before, LineFoot const& next, float nodeYards, float orderYards)
{
    return nodeYards <= NODE_PASS_YARDS || orderYards <= PROGRESS_YARDS ||
           (next.along > 0.0f && next.away <= REACH_YARDS && next.away <= before.away);
}

// The verdict on one order's answer. Stored points: no path, no polygon at the point or one more than 7 yd off falls
// back, and so do NO_PROGRESS_STRIKES orders without gain or ordered again. The far node: no path refuses the link,
// near it or far (WT64g: no stepping stone is sampled; a refusal is the leg's typed end). broken: a steering step, a
// fight or another move since the last order (as StillSince): nothing to compare with, the strikes start anew (PD23)
inline Verdict Judge(LinkWalk& walk, EngineAnswer const& answer, bool broken = false)
{
    if (walk.mode == Mode::Refused)
        return Verdict::Refuse;
    if (broken)
    {
        walk.strikes = 0;
        walk.orderedOnce = false;
    }
    bool const noPath = !answer.result || (answer.type & PATH_NOPATH);
    if (walk.mode == Mode::Stored)
    {
        bool const offMesh = noPath || (answer.type & (PATH_NOT_USING_PATH | PATH_FARFROMPOLY_END));
        bool const again = walk.orderedOnce && walk.ordered == walk.point;
        if (!offMesh && (again || answer.gain < PROGRESS_YARDS))
            ++walk.strikes;
        if (offMesh || walk.strikes >= NO_PROGRESS_STRIKES)
        {
            walk.mode = Mode::Fallback;
            return Verdict::Fallback;
        }
        walk.ordered = walk.point;
        walk.orderedOnce = true;
    }
    else if (noPath)
    {
        walk.mode = Mode::Refused;
        return Verdict::Refuse;
    }
    if (walk.moves < std::numeric_limits<std::uint16_t>::max())
        ++walk.moves;
    return Verdict::Walk;
}

// The verdict on an order through the node (ThroughTarget's point): true, it is walked. Only a whole way counts, and
// one to a new point must pass the node (c). A refusal is never the link's: ask ThroughTarget again, which answers the
// last point given or none (then the order is the node and Judge's)
template <class Way, class Node>
bool JudgeThrough(LinkWalk& walk, std::uint32_t point, EngineAnswer const& answer, Way const& way, Node const& nodeAt)
{
    bool const given = walk.through && walk.throughPoint == point;
    bool const whole = answer.result && answer.type == PATH_NORMAL;
    if (!whole || (!given && !PassesNode(way, nodeAt)))
    {
        walk.throughRefused = true;
        if (given)
            walk.through = false;
        return false;
    }
    walk.through = true;
    walk.throughPoint = point;
    if (walk.moves < std::numeric_limits<std::uint16_t>::max())
        ++walk.moves;
    return true;
}

// An accepted order that moved nothing counts as refused (WT64g; WT64b's followers that stood while the order to the
// same place was accepted every tick): the follower orders the same place again from within PROGRESS_YARDS of where its
// last accepted order left it, NO_MOTION_STRIKES times in a row. No clock: the walk's 90 s stays the progress
// observer's. movedYards: from where the last accepted order was given (none: a large value). A bot within
// AT_PLACE_YARDS of the place has nothing to move, so it is no strike (WT64g-2: a transport leg's approach orders its
// dock point every tick while the bot waits there for the car, 1 to 2 yd from it). steppedSince (planner-3 PV2,
// PV.1): the steering layer stepped since the last accepted order (SteppedSince): it held or moved the bot, so the
// order is no strike and the count starts again; a hold ends in the layer's decision, never in a refused walk.
// True: refused
constexpr std::uint8_t NO_MOTION_STRIKES = 2;
constexpr float AT_PLACE_YARDS = 3.0f;  // WT.40: a tuning value
inline bool StillOrder(std::uint8_t& strikes, bool samePlace, float movedYards, float placeYards,
                       bool steppedSince = false)
{
    if (steppedSince || !samePlace || movedYards >= PROGRESS_YARDS || placeYards <= AT_PLACE_YARDS)
    {
        strikes = 0;
        return false;
    }
    if (strikes < NO_MOTION_STRIKES)
        ++strikes;
    return strikes >= NO_MOTION_STRIKES;
}

// Whether the steering layer's last step (Steering::LastStepOf, getMSTime, 0: never) came at or after the last
// accepted order (0: none) on the wrapping millisecond clock; a step in the order's own millisecond counts
inline bool SteppedSince(std::uint32_t stepMs, std::uint32_t orderMs)
{
    return stepMs != 0 && orderMs != 0 && static_cast<std::int32_t>(stepMs - orderMs) >= 0;
}

// The walk_link row's reason
inline char const* RowWord(LinkWalk const& walk)
{
    switch (walk.mode)
    {
        case Mode::None:
            return "none";
        case Mode::Stored:
            return "stored";
        case Mode::Nodes:
            return "nodes";
        case Mode::Fallback:
            return "fallback";
        case Mode::Refused:
            return "refused";
    }
    return "?";
}

// One path call's answer: CalculatePath's return, the path's type and its points (the first one is the call's start)
struct ProbeAnswer
{
    bool result{false};
    std::uint32_t type{0};
    std::vector<ProbePoint> points;
};

// Why a search fell short (pathing PA4): Detour's status details (DetourStatus.h), which the corner search sets too
// (PathGenerator::CornerSearch); NewRpgTravelWalk.cpp checks them against the engine's
constexpr std::uint32_t SEARCH_OUT_OF_NODES = 1u << 5;  // DT_OUT_OF_NODES: the search reached its node limit
constexpr std::uint32_t SEARCH_PARTIAL = 1u << 6;       // DT_PARTIAL_RESULT: no way joins the start and the end
constexpr std::uint32_t SEARCH_TOO_LONG = 1u << 4;      // DT_BUFFER_TOO_SMALL: no way within the caller's bound

// One engine call's reason for falling short of its end, from its PathType and its search's status
// (PathGenerator::GetSearchStatus): no floor polygon within 7 yd of an end, or no tile there, is a FARFROMPOLY bit (for
// a bot, pathing PA115b; a map without a mesh answers the engine's straight line, PATH_NOT_USING_PATH: NoEnd); a
// search at its node limit is Nodes, one that found no way joins the two NoJoin. None: the search found its way, or
// none ran
inline ProbeWhy SearchWhy(std::uint32_t type, std::uint32_t status)
{
    if (type & PATH_FARFROMPOLY_START)
        return ProbeWhy::NoStart;
    if (type & (PATH_FARFROMPOLY_END | PATH_NOT_USING_PATH))
        return ProbeWhy::NoEnd;
    if (status & SEARCH_OUT_OF_NODES)
        return ProbeWhy::Nodes;
    if (status & SEARCH_TOO_LONG)
        return ProbeWhy::TooLong;
    if (status & SEARCH_PARTIAL)
        return ProbeWhy::NoJoin;
    return ProbeWhy::None;
}

// The same with the water's word of the search (WaterWay::RefusalOf, empty for none). Without boxes the search answers
// as it always did, so that word counts only where it found no way
inline ProbeWhy WaterWhy(std::string_view water, ProbeWhy why)
{
    if (water == "dive_blocked")
        return ProbeWhy::DiveBlocked;
    if (water == "dive_deep")
        return ProbeWhy::DiveDeep;
    return water == "no_water" && why != ProbeWhy::None ? ProbeWhy::NoWater : why;
}

// The cause word of a walk refused in the water, nullptr for any other reason
constexpr char const* DiveWord(ProbeWhy why)
{
    switch (why)
    {
        case ProbeWhy::DiveBlocked:
            return "dive_blocked";
        case ProbeWhy::DiveDeep:
            return "dive_deep";
        case ProbeWhy::NoWater:
            return "no_water";
        default:
            return nullptr;
    }
}

// A probe's answer with its reason (SearchWhy), as the engine's walk probe asks it; an answer without one
// (ProbeAnswer) names none
struct StepAnswer : ProbeAnswer
{
    ProbeWhy why{ProbeWhy::None};
    bool lake{false};                 // the start lies in a liquid that hurts: points[1] is the shore (WayPoints)
    std::vector<std::uint8_t> dives;  // WayDives of the points; empty for a way that was not asked for them
};

// The points of the engine's way as the executors order them. lakeEnd: the index of the point where the way leaves
// a liquid that hurts (Acore::PathStretches::LakeEnd), 0 without one. The points before it lie in the liquid, where
// no move may end, so they are left out: the first order is the shore, however far it lies (pathing-2 PB46c)
template <class Path>
std::vector<ProbePoint> WayPoints(Path const& path, std::uint32_t lakeEnd)
{
    std::vector<ProbePoint> points;
    points.reserve(path.size());
    for (std::uint32_t i = 0; i < path.size(); ++i)
        if (i == 0 || i >= lakeEnd)
            points.push_back({path[i].x, path[i].y, path[i].z});
    return points;
}

// Which of WayPoints' points belong to a piece under water, one each. dived(i): the point i of the path does (a Dive
// stretch, its ends too)
template <class Path, class DiveFn>
std::vector<std::uint8_t> WayDives(Path const& path, std::uint32_t lakeEnd, DiveFn&& dived)
{
    std::vector<std::uint8_t> dives;
    dives.reserve(path.size());
    for (std::uint32_t i = 0; i < path.size(); ++i)
        if (i == 0 || i >= lakeEnd)
            dives.push_back(dived(i));
    return dives;
}

inline ProbeWhy AnswerWhy(ProbeAnswer const&) { return ProbeWhy::None; }
inline ProbeWhy AnswerWhy(StepAnswer const& answer) { return answer.why; }

// The probe of a walk from `from` to `to` (pathing PA115b, PA.23): one search. step(start, to) -> the engine's answer
// to the follower's own call (forceDest off; for a bot the corner search: a way of any length, or no way and why);
// accepts(answer, start, to) is the judge (GoTo::ProbeCarried: the follower's order from the start to the walk's end).
// Walk when the judge carries the answer and its way ends within arriveYards of `to`, the waypoint's reach, where the
// follower stops ordering it (WT64i round 4); else refused (PathType) with the search's reason (AnswerWhy: no_start,
// no_end, no_join, nodes; none for a way that ends short). The orders: the way's points at least SPACING_YARDS apart,
// none within SPACING_YARDS / 2 of `to` (the follower orders the walk's end itself). Until PA115b: a chain of up to 10
// calls, each from the last one's end and aimed within the engine's point limit (#2747's getPathFromPath), refused at
// a stall or at the step limit, with at most 128 orders
template <class From, class To, class Step, class Accepts>
PieceWalk ProbePiece(From const& from, To const& to, float arriveYards, Step const& step, Accepts const& accepts)
{
    PieceWalk piece;
    ProbePoint const start{from.x, from.y, from.z};
    ProbePoint const end{to.x, to.y, to.z};
    auto const answer = step(start, end);
    piece.steps = 1;
    // accepts reads only an answer with points (ProbeCarried), so the way's end is read after it
    if (!accepts(answer, start, end) || Distance(answer.points.back(), end) > arriveYards)
    {
        piece.probe = Probe::PathType;
        piece.why = AnswerWhy(answer);
        return piece;
    }
    piece.probe = Probe::Walk;
    ProbePoint kept = start;
    for (ProbePoint const& point : answer.points)
    {
        if (Distance(point, kept) >= SPACING_YARDS && Distance(point, end) >= SPACING_YARDS / 2.0f)
        {
            piece.orders.push_back(point);
            kept = point;
        }
    }
    return piece;
}

// A walk off the graph as the bot starts it (WT64i, WT.59): a goal with no floor the walk arrives on within its reach
// (the stand rule's fragment, LastWalkEnd) is refused at once, without a path call (Fragment); an end
// on an unloaded tile or a map without a navmesh is not probed (None: the follower orders the waypoint itself, judged
// by its order); else the probe, done within arriveYards of `to`
template <class From, class To, class Step, class Accepts>
PieceWalk StartPiece(bool fragment, bool tilesLoaded, From const& from, To const& to, float arriveYards,
                     Step const& step, Accepts const& accepts)
{
    if (fragment)
    {
        PieceWalk refused;
        refused.probe = Probe::Fragment;
        return refused;
    }
    return tilesLoaded ? ProbePiece(from, to, arriveYards, step, accepts) : PieceWalk{};
}

// Where a trip's last walk ends (pathing PA47, PA.16): at the stand point the rule found around the trip's goal, which
// lies on the floor the walk arrives on; the walk is refused (StartPiece's fragment) when the rule found no such floor
// within the goal's reach. Any other walk, or a goal the rule found nothing for (no polygon, no tile), keeps its end,
// and the search judges it (no end is refused by its piece's size: PA.16 item 2, PA115b)
struct GoalEnd
{
    bool atStand{false};
    bool fragment{false};
};

inline GoalEnd LastWalkEnd(bool isGoal, bool standFound, bool standFragment)
{
    if (isGoal && standFound)
        return {true, false};
    return {false, isGoal && standFragment};
}

// The order on a probed walk: the furthest probed point within LOOKAHEAD_YARDS of the bot past the one it reached (as
// Target on a link's stored points), or NO_POINT for the walk's end once the last point is passed or the end lies
// within LOOKAHEAD_YARDS
template <class Bot, class End>
std::uint32_t PieceTarget(PieceWalk& piece, Bot const& bot, End const& end)
{
    std::uint32_t const count = static_cast<std::uint32_t>(piece.orders.size());
    while (piece.index < count)
    {
        bool const reached = Distance(bot, piece.orders[piece.index]) <= REACH_YARDS;
        bool const ahead = piece.index + 1 < count ? Distance(bot, piece.orders[piece.index + 1]) <= LOOKAHEAD_YARDS
                                                   : Distance(bot, end) <= LOOKAHEAD_YARDS;
        if (!reached && !ahead)
            break;
        ++piece.index;
    }
    return piece.index < count ? piece.index : NO_POINT;
}

// Why a link walk fell back from its stored points (Judge's Verdict::Fallback; the trace's word, pathing PA54): the
// strikes of orders without progress, else the answer off the mesh
inline char const* FallbackWhy(LinkWalk const& walk)
{
    return walk.strikes >= NO_PROGRESS_STRIKES ? "no progress" : "off mesh";
}

// The order on an approach's judged path (pathing PA5, the follower's way): the furthest point whose length along the
// path lies within lookahead yards, so that the engine's point move is asked a piece of the judged way within that
// length; past a point within REACH_YARDS of the path's start
// (a path that doubles back by the bot), the end at last. NO_POINT for fewer than two points
template <class Points>
std::uint32_t OrderPoint(Points const& points, float lookahead)
{
    std::uint32_t const count = static_cast<std::uint32_t>(points.size());
    if (count < 2)
        return NO_POINT;
    std::uint32_t order = 1;
    float along = 0.0f;
    for (std::uint32_t i = 1; i < count; ++i)
    {
        along += Distance(points[i - 1], points[i]);
        if (along > lookahead)
            break;
        order = i;
    }
    while (order + 1 < count && Distance(points[0], points[order]) <= REACH_YARDS)
        ++order;
    return order;
}

// How far inside the holder's reach a local piece's order ends: the arrival is read there, not on its rim
constexpr float CUT_MARGIN_YARDS = 1.0f;

// The order on a GoTo local piece's judged path (pathing PA47): the point where the path first comes within the
// holder's reach of the place, less CUT_MARGIN_YARDS (half the reach for a reach under twice the margin). The bot's AI
// is asked every few seconds and a local piece of 20 yd is walked between two asks: an order to the place itself
// took the bot onto the banker, the mailbox or the flight master before the holder could ask its stand point. So the
// move ends at the reach and the holder's own approach takes the last yards. The path's end when no point comes that
// close; the path's start for fewer than two points. Under water a place near in a straight line may lie behind rock:
// a way that first comes within the reach there is walked to its end. dives: WayDives of the points, or empty
template <class Points>
ProbePoint ReachCut(Points const& points, ProbePoint const& place, float reach,
                    std::span<std::uint8_t const> dives = {})
{
    if (points.empty())
        return place;
    float const cut = reach > 2.0f * CUT_MARGIN_YARDS ? reach - CUT_MARGIN_YARDS : reach * 0.5f;
    ProbePoint const first{points[0].x, points[0].y, points[0].z};
    ProbePoint const end{points[points.size() - 1].x, points[points.size() - 1].y, points[points.size() - 1].z};
    if (Distance(first, place) <= cut)
        return !dives.empty() && dives[0] ? end : first;
    for (std::size_t i = 1; i < points.size(); ++i)
    {
        ProbePoint const a{points[i - 1].x, points[i - 1].y, points[i - 1].z};
        ProbePoint const b{points[i].x, points[i].y, points[i].z};
        if (Distance(b, place) > cut)
            continue;
        if (i < dives.size() && dives[i - 1] && dives[i])
            return end;
        // a lies outside the cut, b within: the segment's crossing of the sphere around the place
        float const dx = b.x - a.x;
        float const dy = b.y - a.y;
        float const dz = b.z - a.z;
        float const fx = a.x - place.x;
        float const fy = a.y - place.y;
        float const fz = a.z - place.z;
        float const qa = dx * dx + dy * dy + dz * dz;
        float const qb = 2.0f * (fx * dx + fy * dy + fz * dz);
        float const qc = fx * fx + fy * fy + fz * fz - cut * cut;
        float const disc = qb * qb - 4.0f * qa * qc;
        float t = qa > 0.0f && disc >= 0.0f ? (-qb - std::sqrt(disc)) / (2.0f * qa) : 1.0f;
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        return {a.x + t * dx, a.y + t * dy, a.z + t * dz};
    }
    return end;
}

// The probe's word (the refusal's log line)
inline char const* ProbeWord(Probe probe)
{
    switch (probe)
    {
        case Probe::None:
            return "none";
        case Probe::Walk:
            return "walk";
        case Probe::PathType:
            return "path_type";
        case Probe::Fragment:
            return "fragment";
    }
    return "?";
}

// A refusal's reason word (pathing PA4: the refused walk's log line)
inline char const* WhyWord(ProbeWhy why)
{
    switch (why)
    {
        case ProbeWhy::None:
            return "none";
        case ProbeWhy::NoStart:
            return "no_start";
        case ProbeWhy::NoEnd:
            return "no_end";
        case ProbeWhy::NoJoin:
            return "no_join";
        case ProbeWhy::Nodes:
            return "nodes";
        case ProbeWhy::TooLong:
            return "too_long";
        case ProbeWhy::DiveBlocked:
        case ProbeWhy::DiveDeep:
        case ProbeWhy::NoWater:
            return DiveWord(why);
    }
    return "?";
}

// Who asked the walk that was refused (PA29): the trip's walk piece, an approach, a trip's local piece
enum class RefusalCaller : std::uint8_t
{
    TripWalk,
    Approach,
    LocalPiece
};

// The world-log row's choice for a refused walk (PA29): the caller's word
inline char const* RefusalChoice(RefusalCaller caller)
{
    switch (caller)
    {
        case RefusalCaller::TripWalk:
            return "refused_trip_walk";
        case RefusalCaller::Approach:
            return "refused_approach";
        case RefusalCaller::LocalPiece:
            return "refused_local_piece";
    }
    return "?";
}

// The row's reason (PA29): <probe word>:<reason word>, e.g. path_type:no_join, fragment:none
inline std::string RefusalReason(Probe probe, ProbeWhy why)
{
    return std::string(ProbeWord(probe)) + ":" + WhyWord(why);
}
}  // namespace TravelWalk

#endif
