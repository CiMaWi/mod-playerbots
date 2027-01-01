/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of the rules near a player the bot keeps away from (src/Ai/Steering/ThreatWalkRules.h, world PvP
// WP67a): the count of the time held up, the places in its reach, where a wait stands, a rest, and the layer beside
// one; then whole walks along a road, driven as Steering.cpp drives them (the watch, the walk's choice, the patience,
// the layer's steps) and as a trip orders them (waypoints, orders of 90 yd), past players that stand, walk, work beside
// the road or keep away themselves. Each walk says whether it arrived, how near it came and how often it turned round.
// Build (module root):
//   clang++ -std=c++20 -O2 -Wall -Wextra -I src/Ai/Steering -I src/Ai/Awareness tests/threat-walk-selftest.cpp
// With a walk's name as argument it prints that walk alone, step by step; with `table` a line for every walk; with
// `seeds 1601 3200` the random walks of these seeds alone

#define STEERING_RULES_MUTANTS
#define WAY_ROUND_RULES_MUTANTS
#define WALK_CHOICE_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "SteeringRanks.h"
#include "ThreatWalkRules.h"
#include "WalkChoiceRules.h"
#include "WayCircleRules.h"
#include "WayRouteRules.h"

using namespace SteeringRules;
using WalkChoiceRules::Answer;
using WayRoundRules::Circle;
using WayRoundRules::Spot;

namespace
{
constexpr float FLAGGED_YARDS = 40.0f;    // WorldPvp::THREAT_REACH_FLAGGED_YARDS
constexpr float UNFLAGGED_YARDS = 25.0f;  // WorldPvp::THREAT_REACH_UNFLAGGED_YARDS
constexpr float LOOK_YARDS = 70.0f;       // WorldPvp::THREAT_LOOK_YARDS
constexpr float KEEP_LOOK_YARDS = 90.0f;  // WorldPvp::THREAT_KEEP_LOOK_YARDS
constexpr float ATTACK_YARDS = 30.0f;     // the walk attacks a creature from here
constexpr std::uint32_t TICK_MS = 100;
constexpr std::uint32_t FIGHT_MS = 10000;
constexpr std::uint64_t BEASTS = 1000;  // the creatures' ids begin here

int passed = 0;
int failed = 0;
bool quiet = false;
float passYards = THREAT_PASS_YARDS;  // a wrong rule's own

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
        if (!quiet)
            std::printf("FAIL %s\n", what.c_str());
    }
}

Unit Player(std::uint64_t id, Point at, float reach)
{
    Unit unit;
    unit.id = id;
    unit.player = true;
    unit.x = unit.homeX = at.x;
    unit.y = unit.homeY = at.y;
    unit.aggroReach = reach;
    unit.bandYards = 30.0f;
    return unit;
}

Unit Creature(std::uint64_t id, Point at, float reach)
{
    Unit unit = Player(id, at, reach);
    unit.player = false;
    return unit;
}

Way WayAlong(std::vector<Point> const& points)
{
    Way way;
    for (Point const& point : points)
        way.points[way.count++] = point;
    return way;
}

// --- The ground: walls ---

struct Wall
{
    Point a;
    Point b;
};

float RayHit(Point from, Point dir, Wall const& wall)
{
    Point const edge = Sub(wall.b, wall.a);
    float const den = CrossOf(dir, edge);
    if (std::fabs(den) < 1e-6f)
        return -1.0f;
    Point const toWall = Sub(wall.a, from);
    float const along = CrossOf(toWall, edge) / den;
    float const at = CrossOf(toWall, dir) / den;
    return along >= 0.0f && at >= 0.0f && at <= 1.0f ? along : -1.0f;
}

GroundAnswer GroundOf(std::vector<Wall> const& walls, Point from, float angle, float yards)
{
    Point const dir{std::cos(angle), std::sin(angle)};
    float reach = yards;
    for (Wall const& wall : walls)
        if (float const hit = RayHit(from, dir, wall); hit >= 0.0f)
            reach = std::min(reach, hit - 0.5f);
    reach = std::max(0.0f, reach);
    Point const end = Add(from, Scale(dir, reach));
    return GroundAnswer{Ground::Floor, reach, end.x, end.y, 0.0f};
}

bool Open(std::vector<Wall> const& walls, Point a, Point b)
{
    Point const d = Sub(b, a);
    float const length = Length(d);
    return length < 0.1f || GroundOf(walls, a, std::atan2(d.y, d.x), length).reached >= length - 0.6f;
}

// --- One walker: a trip and the steering layer's walk, as the glue runs them (Steering.cpp StepWalk, WalkWay.cpp) ---

// WayStore's part
struct WayKeep
{
    WalkChoiceRules::WalkState state;
    WayRouteRules::Route route;
    std::vector<WayEdge> edges;
    std::shared_ptr<WayRoundRules::Floor> floor;
    std::uint32_t calledMs = 0;
    Answer told = Answer::Nothing;
};

struct Walker
{
    std::uint64_t id = 0;
    char const* name = "";
    std::vector<Point> road;    // its waypoints; the last is its goal
    std::size_t next = 1;       // the waypoint in hand
    float speed = 7.0f;         // 0: it stands
    bool flag = true;           // its PvP flag
    bool keepsAway = false;     // it wants no fight: the others with a flag are threats to it
    std::uint32_t pauseMs = 0;  // it stops this long ...
    std::uint32_t walkMs = 0;   // ... after walking this long

    Point at;
    std::vector<Point> spline;  // the points on; empty: it stands
    Point order;                // the trip's order
    bool layerMoves = false;    // the layer's own order moves it
    float layerAngle = 0.0f;
    float moveAngle = 0.0f;
    bool moving = false;

    // Steering::Store's part
    std::vector<Unit> units;
    std::map<std::uint64_t, std::uint32_t> seenMs;  // when the look gave each player last
    ThreatStop stop;
    bool walk = false;  // the walk source holds
    WalkHold hold = WalkHold::None;
    bool threatLed = false;
    WayKeep way;
    std::vector<Entry> entries;
    Way kept;
    Point holdAt;               // where the wait began
    std::uint32_t roundMs = 0;  // the last step of a way round
    std::uint32_t lookMs = 0;
    std::uint32_t nextWatchMs = 0;
    std::uint32_t nextStepMs = 0;
    std::uint32_t nextTripMs = 0;
    std::uint32_t fightsMs = 0;  // until then it fights
    Memory memory;

    // What the walk showed
    std::uint32_t arrivedMs = 0;
    float nearest = std::numeric_limits<float>::max();    // to one it keeps away from, until it goes past
    std::uint32_t passedMs = 0;                           // when it began to go past them; 0: never
    float pastYards = std::numeric_limits<float>::max();  // how near it came while it did
    Point passedAt;
    std::uint32_t onMs = 0;  // when it was 5 yd on from there
    int rounds = 0;
    int waits = 0;
    int straights = 0;
    int fights = 0;
    int broken = 0;  // steps that broke K1, K2 or K4
    int ends = 0;    // legs given up
    float walked = 0.0f;
    std::vector<Point> trace;  // every 5 yd
    std::vector<std::uint32_t> turnsAt;
};

// A creature the bot takes
struct Beast
{
    Point at;
    float reach = 10.0f;
    bool dead = false;
};

// Rock between two places along the road, but for a passage in its middle: no floor on it nor a yard before it, as the
// mesh has it; its faces are walls
struct Rock
{
    float from = 0.0f;
    float to = 0.0f;
    float half = 0.0f;
};

struct Scene
{
    std::vector<Wall> walls;
    std::vector<Rock> rocks;
    std::vector<Walker> all;
    std::vector<Beast> beasts;
    std::uint32_t nowMs = 100000;
};

bool verbose = false;
bool table = false;
char const* only = nullptr;

Spot SpotOf(Point at) { return {at.x, at.y, 0.0f}; }
Point PointOf(Spot const& at) { return {at.x, at.y}; }

Bot BotOf(Walker const& me)
{
    Bot bot;
    bot.x = me.at.x;
    bot.y = me.at.y;
    bot.speed = me.speed;
    bot.facing = me.moveAngle;
    return bot;
}

// The near picture (Describe, FillNear): the creatures, and the players it keeps away from
void FillNear(Scene const& scene, Walker& me)
{
    std::vector<Unit> const before = std::exchange(me.units, {});
    if (!me.keepsAway)
        return;
    for (std::size_t i = 0; i < scene.beasts.size(); ++i)
        if (Beast const& beast = scene.beasts[i]; !beast.dead && Length(Sub(beast.at, me.at)) <= LOOK_YARDS)
            me.units.push_back(Creature(BEASTS + i, beast.at, beast.reach));
    bool near = false;
    for (Walker const& other : scene.all)
    {
        auto const last =
            std::find_if(before.begin(), before.end(), [&](Unit const& unit) { return unit.id == other.id; });
        bool const known = last != before.end();
        if (known && other.id != me.id && Length(Sub(other.at, me.at)) > KEEP_LOOK_YARDS)
        {
            // The way round it led out of the look: it stays where it was last
            if (me.walk && !me.stop.passes &&
                StaysKnown({last->x, last->y}, me.at, LOOK_YARDS, scene.nowMs - me.seenMs[other.id]))
            {
                me.units.push_back(*last);
                me.units.back().moving = false;
                me.units.back().aggroReach = me.flag ? FLAGGED_YARDS : UNFLAGGED_YARDS;
            }
            continue;
        }
        if (other.id == me.id || !other.flag || Length(Sub(other.at, me.at)) > (known ? KEEP_LOOK_YARDS : LOOK_YARDS))
            continue;
        Unit unit = Player(other.id, other.at, me.flag ? FLAGGED_YARDS : UNFLAGGED_YARDS);
        unit.moving = other.moving;
        unit.moveAngle = other.moveAngle;
        unit.allowedSpeed = other.speed;
        me.units.push_back(unit);
        me.seenMs[other.id] = scene.nowMs;
        near = true;
    }
    if (GoesPast(me.stop, me.flag, near, scene.nowMs))
        for (Unit& unit : me.units)
            if (unit.player)
                unit.aggroReach = passYards;
}

void Say(Scene const& scene, Walker const& me, char const* what, char const* why = "")
{
    if (verbose)
        std::printf("  %6.1f s %s %s %s at %.0f %.0f\n", static_cast<float>(scene.nowMs - 100000) / 1000.0f, me.name,
                    what, why, me.at.x, me.at.y);
}

bool InRock(Scene const& scene, Spot const& at)
{
    return std::any_of(
        scene.rocks.begin(), scene.rocks.end(), [&at](Rock const& rock)
        { return at.x > rock.from - 1.0f && at.x < rock.to + 1.0f && std::fabs(at.y) > rock.half - 1.0f; });
}

// What WalkChoiceRules::Step asks for (WayAsks)
struct Asks
{
    Scene const& scene;
    Walker& me;

    WayRoundRules::Answer Way(WayRoundRules::Input const& in, WayRoundRules::Walk& walk)
    {
        static std::unique_ptr<WayRoundRules::Scratch> const scratch = std::make_unique<WayRoundRules::Scratch>();
        std::shared_ptr<WayRoundRules::Floor>& floor = me.way.floor;
        if (!floor || WayRoundRules::Yards(floor->middle, in.bot) > WayRoundRules::FLOOR_MOVE_YARDS)
        {
            if (!floor)
                floor = std::make_shared<WayRoundRules::Floor>();
            std::vector<WayRoundRules::FloorPoint> points;
            constexpr int HALF = WayRoundRules::FLOOR_HALF;
            for (int a = -HALF; a <= HALF; ++a)
                for (int b = -HALF; b <= HALF; ++b)
                {
                    Spot const at{
                        static_cast<float>(WayRoundRules::Floor::Index(in.bot.x) + a) * WayRoundRules::FLOOR_STEP_YARDS,
                        static_cast<float>(WayRoundRules::Floor::Index(in.bot.y) + b) * WayRoundRules::FLOOR_STEP_YARDS,
                        0.0f};
                    if (WayRoundRules::Yards(at, in.bot) <= WayRoundRules::FLOOR_RADIUS_YARDS && !InRock(scene, at))
                        points.push_back({at, 1});
                }
            floor->Build(in.bot, points.data(), points.size());
        }
        return WayRoundRules::Ask(in, *floor, walk, *scratch,
                                  [this](Spot const& a, Spot const& b) { return Ground(a, b); });
    }

    float Ground(Spot const& a, Spot const& b) const
    {
        return GroundOf(scene.walls, PointOf(a), std::atan2(b.y - a.y, b.x - a.x), WayRoundRules::Yards(a, b)).reached;
    }

    WalkChoiceRules::NoPast RunPast(std::uint64_t, WayRoundRules::Way const&) const
    {
        return WalkChoiceRules::NoPast::Off;
    }

    std::uint32_t JudgeAll() const { return 0; }
};

// ReadCircles and MarkCircles: the players first, then the creatures, shut in a player's reach
void ReadCircles(Walker const& me, std::vector<Circle>& circles, WalkChoiceRules::WalkIn& in)
{
    circles.clear();
    for (Unit const& unit : me.units)
        if (!(me.stop.passes && me.stop.straight) && WayCircleRules::HasCircle(unit))
        {
            in.players |= 1u << circles.size();
            circles.push_back(WayCircleRules::CircleOf(unit, 0.0f));
            Point const velocity = Velocity(unit);
            WalkChoiceRules::MovesOn(circles.back(), velocity.x, velocity.y, in.way);
        }
    for (Unit const& unit : me.units)
        if (!unit.player)
        {
            circles.push_back(WayCircleRules::CircleOf(unit, 0.0f));
            if (InThreatReach({unit.x, unit.y}, me.units.data(), me.units.size(), 0.0f))
                continue;
            circles.back().entry = WayRoundRules::Entry::Fight;
            circles.back().fightSeconds = static_cast<float>(FIGHT_MS) / 1000.0f;
        }
    in.passes = me.stop.passes;
    in.way.circles = circles.data();
    in.way.circleCount = circles.size();
}

Way LongWay(Walker const& me, WayRouteRules::Route const& route)
{
    Way line;
    for (std::size_t i = 0; i < std::min(route.count, line.points.size()); ++i)
        line.points[line.count++] = PointOf(route.points[i]);
    std::size_t const after = route.final ? me.road.size() - me.next - 1 : 0;
    return WayOn(line, me.road.data() + me.next + 1, std::min(THREAT_ONWARD_MAX, after));
}

void Withdraw(Scene& scene, Walker& me, char const* why)
{
    Say(scene, me, "is given back:", why);
    me.walk = false;
    me.hold = WalkHold::None;
    me.layerMoves = false;
    me.spline.clear();
    me.moving = false;
    me.memory = Memory{};
    me.nextTripMs = scene.nowMs;  // the layer wakes the AI
}

// SetWalk's entries
void SetWalk(Walker& me, WalkChoiceRules::WalkOut const& out, std::vector<Circle> const& circles)
{
    std::array<Entry, LIST_MAX> entries{};
    std::size_t count = 0;
    if (me.hold == WalkHold::None)
    {
        for (WayEdge& edge : me.way.edges)
        {
            auto const circle = std::ranges::find(circles, edge.id, &Circle::id);
            edge.passed = me.way.floor && circle != circles.end() &&
                          WayRoundRules::PassedAtHeight(*circle, *me.way.floor, SpotOf(me.at), out.aim);
        }
        count = WayEntries(PointOf(out.aim), me.way.edges.data(), me.way.edges.size(),
                           Steering::RankValue(Steering::Rank::Walk), entries.data(), entries.size());
    }
    else
    {
        Point const at = me.threatLed ? WaitSpot(me.holdAt, me.at, me.units.data(), me.units.size(), 0.0f) : me.at;
        count = WalkEntries(at, nullptr, 0, Steering::RankValue(Steering::Rank::Walk), entries.data(), entries.size());
    }
    me.entries.assign(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(count));
    for (Entry& entry : me.entries)
        entry.source = Steering::SourceValue(Steering::Source::Walk);
}

// StepWalk, in its order: the circles, the step, the patience, straight on, the act
void StepWalk(Scene& scene, Walker& me, WayRouteRules::Route const& route, bool look)
{
    std::uint32_t const now = scene.nowMs;
    bool const held = me.walk;
    WayKeep& way = me.way;
    if (!held)
        way.told = Answer::Nothing;
    WalkChoiceRules::WalkIn in;
    in.nowMs = now;
    in.way.bot = SpotOf(me.at);
    in.way.speed = me.speed;
    in.way.goal = route.goal;
    in.way.route = route.points.data();
    in.way.routeCount = route.count;
    in.way.final = route.final;
    std::vector<Circle> circles;
    ReadCircles(me, circles, in);
    if (WayRoundRules::Yards(route.goal, in.way.bot) <= WayRouteRules::ARRIVED_YARDS &&
        !WayRoundRules::Meets(in.way, WayRoundRules::CELL_MARGIN_YARDS, WayRouteRules::ARRIVED_YARDS))
    {
        way = WayKeep{};
        if (held)
            Withdraw(scene, me, "arrived");
        return;
    }
    if (way.state.begun && now - way.calledMs > 1000 && WalkChoiceRules::SameWalk(way.state, route.goal, 0))
        in.busy = WalkChoiceRules::Busy::Eats;
    way.calledMs = now;
    Asks asks{scene, me};
    WalkChoiceRules::WalkOut const out = WalkChoiceRules::Step(way.state, in, asks);

    bool const waitsForThreat = me.threatLed && me.hold == WalkHold::Wait;
    me.threatLed = out.why == WalkChoiceRules::Why::Threat;
    if (me.threatLed && HoldsUp(me.stop, me.flag, now))
    {
        me.passedMs = now;
        me.passedAt = me.at;
        Say(scene, me, "goes past");
    }
    if (out.straight)
    {
        me.stop.straight = true;
        ++me.straights;
        Say(scene, me, "goes straight on");
    }
    if (out.asked && !out.kept)
    {
        way.edges.clear();
        for (std::size_t c = 0; c < circles.size(); ++c)
            way.edges.push_back({circles[c].id, way.state.found.leastEdge[c]});
    }
    if (!way.state.on)
        way.floor.reset();

    // K1: no way enters the circle of a player in sight that the bot is outside of. K2: none ends or runs past while
    // one shuts the route
    if (out.asked && out.answer == Answer::Round)
        for (std::size_t c = 0; c < circles.size(); ++c)
            if ((in.players >> c & 1u) && WayRoundRules::InSight(in.way, circles[c]) &&
                WayRoundRules::EdgeAt(circles[c], in.way.bot, 0.0f) >= 0.0f && way.state.found.leastEdge[c] < 0.0f)
                ++me.broken;
    if (!in.passes && (way.state.found.shuts & in.players) &&
        (out.answer == Answer::GiveUp || out.answer == Answer::RunPast))
        ++me.broken;

    bool const waits = out.answer == Answer::Wait || out.answer == Answer::GiveUp;
    if (!waits && out.answer != Answer::Round && out.answer != Answer::Fight)
    {
        if (held)
            Withdraw(scene, me, WalkChoiceRules::WordOf(out.why));
        return;
    }
    if (out.straight && waits)
        return;
    if (out.answer == Answer::GiveUp)
    {
        // The trip's leg fails (`way_blocked`): it walks by a path of its own again
        way = WayKeep{};
        Withdraw(scene, me, "taken");
        ++me.ends;
        return;
    }
    if (out.answer != way.told)
    {
        me.rounds += out.answer == Answer::Round;
        me.waits += out.answer == Answer::Wait;
        Say(scene, me, WalkChoiceRules::WordOf(out.answer), WalkChoiceRules::WordOf(out.why));
    }
    way.told = out.answer;
    if (!held)
    {
        way.route = route;
        me.kept = Way{};
        me.spline.clear();
        me.nextStepMs = now;
        me.memory = Memory{};
    }
    if (me.threatLed && out.answer == Answer::Round)
    {
        if (!me.kept.count)
            me.kept = LongWay(me, route);
        me.roundMs = now;
    }
    if (!waitsForThreat)
        me.holdAt = me.at;
    me.hold = out.answer == Answer::Wait ? WalkHold::Wait : WalkHold::None;
    me.walk = true;
    if (look && out.answer == Answer::Fight)
    {
        Beast& beast = scene.beasts.at(out.creature - BEASTS);
        if (Length(Sub(beast.at, me.at)) <= ATTACK_YARDS)
        {
            // K4: none in the reach of a player before the bot goes past
            ++me.fights;
            for (Walker const& other : scene.all)
                if (!me.stop.passes && other.id != me.id && other.flag &&
                    Length(Sub(beast.at, other.at)) < (me.flag ? FLAGGED_YARDS : UNFLAGGED_YARDS))
                    ++me.broken;
            beast.dead = true;
            Withdraw(scene, me, "fight");
            me.fightsMs = me.nextTripMs = now + FIGHT_MS;
            return;
        }
    }
    SetWalk(me, out, circles);
}

void LayerStep(Scene& scene, Walker& me)
{
    me.nextStepMs = scene.nowMs + 200;
    FillNear(scene, me);
    bool const look = scene.nowMs - me.lookMs >= WalkChoiceRules::WATCH_MS;
    if (look)
        me.lookMs = scene.nowMs;
    StepWalk(scene, me, WayRouteRules::Rest(me.way.route, SpotOf(me.at)), look);
    if (!me.walk)
        return;
    Input in;
    in.bot = BotOf(me);
    in.units = me.units.data();
    in.unitCount = me.units.size();
    in.entries = me.entries.data();
    in.entryCount = me.entries.size();
    in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
    in.memory = me.memory;
    in.nowMs = scene.nowMs;
    Output const out = Decide(in, [&](float angle, float yards) { return GroundOf(scene.walls, me.at, angle, yards); });
    me.memory = out.memory;
    me.layerMoves = out.decision.move == Move::Go;
    me.layerAngle = out.decision.angle;
}

void Watch(Scene& scene, Walker& me)
{
    me.nextWatchMs = scene.nowMs + WATCH_MS;
    if (me.spline.empty() || !me.keepsAway)
        return;
    FillNear(scene, me);
    std::vector<Spot> path;
    for (Point const& point : me.spline)
        path.push_back(SpotOf(point));
    Spot const end = SpotOf(me.road[me.next]);
    StepWalk(scene, me, WayRouteRules::RouteOf(SpotOf(me.at), path.data(), path.size(), true, &end), true);
}

// The trip's follower: waypoints reached or covered by a threat's reach pass; the order goes along the road, 90 yd at
// most, by a path that does not cross the walls
void Trip(Scene& scene, Walker& me)
{
    me.nextTripMs = scene.nowMs + 500;
    bool moved = false;
    while (me.next + 1 < me.road.size())
    {
        Point const waypoint = me.road[me.next];
        bool covered = me.roundMs && scene.nowMs - me.roundMs < THREAT_FREE_MS && LeftBehind(me.kept, me.at, waypoint);
        covered = covered || InThreatReach(waypoint, me.units.data(), me.units.size(), 0.0f);
        if (!covered && Length(Sub(me.at, waypoint)) > 5.0f && Length(Sub(me.at, me.road[me.next + 1])) > 5.0f)
            break;
        ++me.next;
        moved = true;
    }
    if (Length(Sub(me.at, me.road.back())) <= 5.0f)
    {
        me.arrivedMs = scene.nowMs;
        me.spline.clear();
        me.walk = me.layerMoves = me.moving = false;
        Say(scene, me, "arrived");
        return;
    }
    if (me.walk && moved)
    {
        // The trip walks to another place than the held one (WalkGoesTo)
        me.way = WayKeep{};
        Withdraw(scene, me, "other end");
    }
    if (me.walk)
        return;
    if (!moved && !me.spline.empty() && Length(Sub(me.at, me.spline.back())) > 10.0f)
        return;
    // The furthest place of the road within 90 yd, up to the waypoint in hand
    Point const from = me.road[me.next - 1];
    Point const to = me.road[me.next];
    Point order = to;
    float const leg = Length(Sub(to, from));
    if (Length(Sub(to, me.at)) > 90.0f)
        for (float yards = 25.0f; yards < leg; yards += 25.0f)
        {
            Point const stored = Add(from, Scale(Sub(to, from), yards / leg));
            if (Length(Sub(stored, me.at)) <= 90.0f)
                order = stored;
        }
    me.order = order;
    me.spline.clear();
    if (!Open(scene.walls, me.at, order))
    {
        // By the passage's near mouth, as the mesh's path does; round any other wall back to the road's nearest place
        // first
        for (Rock const& rock : scene.rocks)
            for (float mouth : {rock.from - 3.0f, rock.to + 3.0f})
                if (me.spline.empty() && Open(scene.walls, me.at, {mouth, 0.0f}) &&
                    Open(scene.walls, {mouth, 0.0f}, order))
                    me.spline.push_back({mouth, 0.0f});
        Point const d = Sub(to, from);
        float const t = std::clamp(Dot(Sub(me.at, from), d) / Dot(d, d), 0.0f, 1.0f);
        if (me.spline.empty())
            me.spline.push_back(Add(from, Scale(d, t)));
    }
    me.spline.push_back(order);
}

void MoveOn(Scene& scene, Walker& me)
{
    float yards = me.speed * static_cast<float>(TICK_MS) / 1000.0f;
    Point const before = me.at;
    std::uint32_t const cycle = me.walkMs + me.pauseMs;
    if (me.pauseMs && !me.walk && (scene.nowMs - 100000) % cycle >= me.walkMs)
        yards = 0.0f;
    if (me.walk)
    {
        if (me.layerMoves)
        {
            GroundAnswer const on = GroundOf(scene.walls, me.at, me.layerAngle, yards);
            me.at = {on.endX, on.endY};
        }
    }
    else
        while (yards > 0.0f && !me.spline.empty())
        {
            Point const d = Sub(me.spline.front(), me.at);
            float const length = Length(d);
            if (length > yards)
            {
                me.at = Add(me.at, Scale(d, yards / length));
                break;
            }
            me.at = me.spline.front();
            me.spline.erase(me.spline.begin());
            yards -= length;
        }
    Point const step = Sub(me.at, before);
    me.moving = Length(step) > 0.01f;
    if (me.moving)
        me.moveAngle = std::atan2(step.y, step.x);
    me.walked += Length(step);
}

// Every 5 yd a place; back towards the place before the last one (more than 120 degrees) is a turn round
void Trace(Scene const& scene, Walker& me)
{
    if (me.trace.empty())
        me.trace.push_back(me.at);
    if (Length(Sub(me.at, me.trace.back())) < 5.0f)
        return;
    std::size_t const count = me.trace.size();
    if (count >= 2)
    {
        Point const a = Sub(me.trace[count - 1], me.trace[count - 2]);
        Point const b = Sub(me.at, me.trace[count - 1]);
        if (Dot(a, b) < -0.5f * Length(a) * Length(b))
        {
            me.turnsAt.push_back(scene.nowMs);
            Say(scene, me, "turned round");
        }
    }
    me.trace.push_back(me.at);
}

// The most turns within 60 s
int TurnsAMinute(Walker const& me)
{
    int most = 0;
    for (std::size_t i = 0; i < me.turnsAt.size(); ++i)
    {
        int in = 0;
        for (std::size_t j = i; j < me.turnsAt.size() && me.turnsAt[j] - me.turnsAt[i] < 60000; ++j)
            ++in;
        most = std::max(most, in);
    }
    return most;
}

// What a walk is to show
struct Want
{
    float seconds = 0.0f;  // the walker arrives within: no walk stands for ever
    float yards = 0.0f;    // never nearer to a player it keeps away from, until it goes past; 0: not asked
    bool passes = false;   // it is held up and goes past them at last
    bool quiet = false;    // it walks on as if nobody was there
    float past = 0.0f;     // never nearer to them while it goes past
    int fights = 0;        // the creatures it takes on its way
};

// Runs until every walker that keeps away and has a goal has arrived, or for `seconds`
void Run(Scene& scene, std::uint32_t seconds)
{
    std::uint32_t const start = scene.nowMs;
    std::uint64_t id = 0;
    for (Walker& me : scene.all)
    {
        me.id = ++id;
        me.at = me.road.front();
    }
    while (scene.nowMs - start < seconds * 1000)
    {
        bool open = false;
        for (Walker& me : scene.all)
        {
            if (me.arrivedMs || me.road.size() < 2)
                continue;
            open = open || me.keepsAway;
            if (scene.nowMs < me.fightsMs)
                continue;
            if (me.walk && scene.nowMs >= me.nextStepMs)
                LayerStep(scene, me);
            else if (!me.walk && scene.nowMs >= me.nextWatchMs)
                Watch(scene, me);
            if (scene.nowMs >= me.nextTripMs)
                Trip(scene, me);
            if (!me.arrivedMs)
                MoveOn(scene, me);
            Trace(scene, me);
        }
        if (!open)
            break;
        scene.nowMs += TICK_MS;
        for (Walker& me : scene.all)
            if (me.passedMs && !me.onMs && Length(Sub(me.at, me.passedAt)) >= 5.0f)
                me.onMs = scene.nowMs;
        for (Walker& me : scene.all)
            for (Walker const& other : scene.all)
                if (me.keepsAway && other.id != me.id && other.flag && !me.arrivedMs)
                {
                    float& nearest = me.passedMs ? me.pastYards : me.nearest;
                    nearest = std::min(nearest, Length(Sub(me.at, other.at)));
                }
    }
}

// Each that keeps away has its want, in their order
void Play(Scene& scene, std::string const& name, std::vector<Want> const& wants)
{
    if (only && name != only)
        return;
    if (verbose)
        std::printf("%s\n", name.c_str());
    std::uint32_t const start = scene.nowMs;
    Run(scene, 400);
    std::size_t next = 0;
    for (Walker const& me : scene.all)
    {
        if (!me.keepsAway)
            continue;
        Want const want = wants.at(next++);
        std::string const who = name + ", " + me.name;
        float const seconds = me.arrivedMs ? static_cast<float>(me.arrivedMs - start) / 1000.0f : 0.0f;
        int const turns = TurnsAMinute(me);
        if (table || verbose)
            std::printf(
                "%-32s %-4s arrived %5.1f s, nearest %5.1f yd, passed %d at %5.1f yd, turns a minute %d, rounds %d, "
                "waits %d, straight %d, fights %d, walked %.0f yd\n",
                name.c_str(), me.name, seconds, std::min(me.nearest, 999.0f), me.passedMs ? 1 : 0,
                std::min(me.pastYards, 999.0f), turns, me.rounds, me.waits, me.straights, me.fights, me.walked);
        Check(me.arrivedMs && seconds <= want.seconds, who + ": arrives in time: " + std::to_string(seconds) + " s");
        Check(turns <= 3, who + ": turns round at most 3 times a minute: " + std::to_string(turns));
        Check(me.nearest >= want.yards, who + ": keeps away: " + std::to_string(me.nearest) + " yd");
        Check(me.pastYards >= want.past, who + ": goes past on their far side: " + std::to_string(me.pastYards));
        Check((me.passedMs != 0) == want.passes, who + ": goes past them only where it is held up");
        Check(!me.passedMs || (me.onMs && me.onMs - me.passedMs <= 22000), who + ": goes on within 22 s of its wait");
        Check(!me.broken, who + ": no step into a reach, no end and no fight there: " + std::to_string(me.broken));
        Check(!me.ends, who + ": gives no leg up: " + std::to_string(me.ends));
        Check(me.fights == want.fights, who + ": fights: " + std::to_string(me.fights));
        Check(!want.quiet || (!me.rounds && !me.waits), who + ": walks on");
    }
}

std::vector<Point> Road(float from, float to, float spacing, float y = 0.0f)
{
    std::vector<Point> road;
    float const step = to > from ? spacing : -spacing;
    for (float x = from; to > from ? x < to : x > to; x += step)
        road.push_back({x, y});
    road.push_back({to, y});
    return road;
}

Walker Bot1(bool flag, float speed, std::vector<Point> road)
{
    Walker me;
    me.name = "bot";
    me.road = std::move(road);
    me.speed = speed;
    me.flag = flag;
    me.keepsAway = true;
    return me;
}

Walker Stander(Point at)
{
    Walker enemy;
    enemy.name = "enemy";
    enemy.road = {at};
    enemy.speed = 0.0f;
    return enemy;
}

Walker Goer(float speed, std::vector<Point> road)
{
    Walker enemy;
    enemy.name = "enemy";
    enemy.road = std::move(road);
    enemy.speed = speed;
    return enemy;
}

void Canyon(Scene& scene, float half, float from, float to)
{
    scene.rocks.push_back({from, to, half});
    for (float side : {1.0f, -1.0f})
    {
        scene.walls.push_back({{from, side * half}, {to, side * half}});
        scene.walls.push_back({{from, side * half}, {from, side * 400.0f}});
        scene.walls.push_back({{to, side * half}, {to, side * 400.0f}});
    }
}

// The road is 400 yd long, on foot and mounted, with the bot's flag down (reach 25) and up (40)
void Walks(bool flag, float speed)
{
    std::string const kind = std::string(flag ? " flag" : " noflag") + (speed > 7.0f ? " mounted" : " foot");
    // The way itself, and room for a way round
    float const straight = 400.0f / speed;
    float const round = straight * 1.15f + 1.0f;
    // Never within 5 yd less than the reach
    float const keep = (flag ? FLAGGED_YARDS : UNFLAGGED_YARDS) - 5.0f;
    // Held up for a minute, then past; with the flag up only after three (WP68 gives the place up before)
    float const patience = static_cast<float>(flag ? THREAT_PATIENCE_FLAGGED_MS : THREAT_PATIENCE_MS) / 1000.0f;
    Want const heldUp{straight + patience + 5.0f, keep, true, false};
    auto const road = [](float spacing) { return Road(0.0f, 400.0f, spacing); };

    for (float side : {0.0f, 6.0f, -20.0f})
        for (float spacing : {60.0f, 100.0f, 400.0f})
        {
            Scene scene;
            scene.all = {Bot1(flag, speed, road(spacing)), Stander({200.0f, side})};
            Play(scene,
                 "stands" + kind + " " + std::to_string(static_cast<int>(side)) + " " +
                     std::to_string(static_cast<int>(spacing)),
                 {{round, keep}});
        }
    {
        Scene scene;
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 60.0f})};
        Play(scene, "beside the road" + kind, {{straight, keep, false, true}});
    }
    {
        // The enemy's flag is down: no reach at all
        Scene scene;
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 5.0f})};
        scene.all[1].flag = false;
        Play(scene, "unflagged" + kind, {{straight, 0.0f, false, true}});
    }
    {
        Scene scene;
        Canyon(scene, 15.0f, 120.0f, 280.0f);
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 5.0f})};
        Want farSide = heldUp;
        farSide.past = 8.0f;  // the road itself runs 5 yd from it
        Play(scene, "canyon" + kind, {farSide});
    }
    {
        Scene scene;
        scene.walls.push_back({{100.0f, 12.0f}, {320.0f, 12.0f}});
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 5.0f})};
        Play(scene, "wall on one side" + kind, {{round, keep}});
    }
    {
        // An opening of 50 yd: room beside the short reach, none beside the wide one. There it may first try the way
        // round the walls' end, about 517 yd, and is held up all the same
        Want tries = heldUp;
        tries.seconds += (517.0f - 400.0f) / speed;
        Scene scene;
        scene.walls.push_back({{170.0f, 25.0f}, {170.0f, 120.0f}});
        scene.walls.push_back({{170.0f, -25.0f}, {170.0f, -120.0f}});
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 5.0f})};
        Play(scene, "gate" + kind, {flag ? tries : Want{round, keep}});
    }
    for (float other : {2.5f, 7.0f, 14.0f})
    {
        std::string const pace = kind + " " + std::to_string(static_cast<int>(other));
        // One that comes straight on faster than the bot walks comes nearer than its reach: nobody outruns it
        bool const outrun = other > speed;
        Scene scene;
        scene.all = {Bot1(flag, speed, road(100.0f)), Goer(other, Road(400.0f, 0.0f, 100.0f))};
        Play(scene, "head-on" + pace, {{round * 1.1f, outrun ? 18.0f : keep}});
        Scene ahead;
        ahead.all = {Bot1(flag, speed, road(100.0f)), Goer(other, Road(60.0f, 600.0f, 100.0f))};
        // It may stand behind a slower one until that has covered its waypoint: the 60 yd of its sight at most (AV.51)
        Play(ahead, "ahead" + pace, {{round + (other < speed ? 60.0f / speed : 0.0f), keep, false, other >= speed}});
        Scene cross;
        cross.all = {Bot1(flag, speed, road(100.0f)), Goer(other, Road(-200.0f, 200.0f, 100.0f))};
        for (Point& p : cross.all[1].road)
            p = {200.0f, p.x};
        Play(cross, "crossing" + pace, {{straight * 1.4f, keep}});
    }
    {
        // One that works beside the road: 10 s here, 4 s of walking to the next place
        Walker enemy = Goer(7.0f, {{200.0f, 10.0f},
                                   {220.0f, 25.0f},
                                   {190.0f, 15.0f},
                                   {215.0f, -5.0f},
                                   {180.0f, 20.0f},
                                   {210.0f, 25.0f},
                                   {190.0f, 5.0f},
                                   {220.0f, 10.0f},
                                   {180.0f, 0.0f},
                                   {200.0f, 30.0f}});
        enemy.walkMs = 4000;
        enemy.pauseMs = 10000;
        Scene scene;
        scene.all = {Bot1(flag, speed, road(100.0f)), enemy};
        Play(scene, "works" + kind, {{round, keep}});
    }
    // Two that keep away from each other. In a narrow place one whose flag is down is nobody's threat and walks through
    // or goes past; two whose flags are up wait, each at its end, and go past each other at last
    for (bool narrow : {false, true})
    {
        Scene scene;
        if (narrow)
            Canyon(scene, 15.0f, 120.0f, 280.0f);
        Walker two = Bot1(true, speed, Road(400.0f, 0.0f, 100.0f));
        two.name = "two";
        scene.all = {Bot1(flag, speed, road(100.0f)), two};
        // The canyon's mouth is free once the other is its reach past it; then the way in from beside the mouth
        float const inside = 280.0f + UNFLAGGED_YARDS;
        float const seconds = narrow ? inside / speed + inside / speed * 1.15f + 1.0f : round * 1.1f;
        bool const waits = narrow && flag;
        Play(scene, (narrow ? "pair in a canyon" : "pair") + kind,
             {waits ? heldUp : Want{seconds, keep}, waits ? heldUp : Want{seconds, flag ? keep : 0.0f, false, !flag}});
    }
    {
        // Three side by side: round all of them
        Scene scene;
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({180.0f, 5.0f}), Stander({215.0f, -10.0f}),
                     Stander({240.0f, 12.0f})};
        Play(scene, "three" + kind, {Want{round * 1.05f, keep}});
    }
    {
        // A crowd round the walk's end, as in a town of the other side
        Scene scene;
        scene.all = {Bot1(flag, speed, Road(0.0f, 300.0f, 100.0f))};
        for (int i = 0; i < 8; ++i)
            scene.all.push_back(Stander({300.0f + 35.0f * std::cos(0.8f * static_cast<float>(i)),
                                         35.0f * std::sin(0.8f * static_cast<float>(i))}));
        Play(scene, "crowd" + kind, {heldUp});
    }
    {
        // A creature the bot takes: one in the reach is gone round with it, or fought once the bot goes past; one
        // elsewhere is fought at once
        float const fight = static_cast<float>(FIGHT_MS) / 1000.0f + 2.0f;
        Scene guarded;
        guarded.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 0.0f})};
        guarded.beasts = {{{185.0f, 0.0f}}};
        Play(guarded, "creature in the reach" + kind, {{round, keep}});
        Scene late;
        Canyon(late, 10.0f, 120.0f, 280.0f);
        late.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 0.0f})};
        late.beasts = {{{185.0f, 0.0f}}};
        Want past = heldUp;
        past.seconds += fight;
        past.fights = 1;
        Play(late, "creature in a canyon" + kind, {past});
        Scene free;
        Canyon(free, 9.0f, 60.0f, 160.0f);
        free.all = {Bot1(flag, speed, road(100.0f)), Stander({300.0f, 70.0f})};
        free.beasts = {{{110.0f, 0.0f}}};
        Want at = {straight + fight, keep};
        at.fights = 1;
        Play(free, "creature before the reach" + kind, {at});
    }
    {
        // The walk's end lies in the reach
        Scene scene;
        scene.all = {Bot1(flag, speed, Road(0.0f, 200.0f, 100.0f)), Stander({200.0f, 5.0f})};
        Play(scene, "goal inside" + kind, {heldUp});
    }
    {
        // The bot stands beside it when it sees it: out first, no nearer than it stood by more than a step
        Scene scene;
        scene.all = {Bot1(flag, speed, Road(0.0f, 200.0f, 100.0f)), Stander({20.0f, 5.0f})};
        Play(scene, "starts inside" + kind, {{straight, 12.0f}});
    }
}

// Winding roads of about 400 yd with walls beside them and one to six players at random within 40 yd of them: every
// walk ends, and before players that stand no bot walks to and fro (one of a hundred may turn round a fourth time a
// minute)
void RandomWalks(int first, int last)
{
    int const walks = last - first + 1;
    for (bool stand : {true, false})
    {
        int lost = 0;
        int turning = 0;
        int broken = 0;
        for (int seed = first; seed <= last; ++seed)
        {
            std::mt19937 rng(static_cast<std::uint32_t>(seed));
            // The generator's own numbers, for the library's distributions differ
            auto const real = [&](float a, float b)
            { return a + (b - a) * static_cast<float>(rng() >> 8) / static_cast<float>(1 << 24); };
            auto const beside = [&](Point at) { return Point{at.x + real(-40.0f, 40.0f), at.y + real(-40.0f, 40.0f)}; };
            Scene scene;
            std::vector<Point> road{{0.0f, 0.0f}};
            float angle = 0.0f;
            for (int i = 0; i < 5; ++i)
            {
                angle += real(-1.0f, 1.0f);
                float const leg = real(50.0f, 110.0f);
                road.push_back(Add(road.back(), {leg * std::cos(angle), leg * std::sin(angle)}));
            }
            scene.all = {Bot1(seed % 2 != 0, seed % 4 < 2 ? 7.0f : 14.0f, road)};
            for (int i = static_cast<int>(real(1.0f, 7.0f)); i > 0; --i)
            {
                Point const at = beside(road[static_cast<std::size_t>(real(1.0f, 6.0f))]);
                if (stand)
                {
                    scene.all.push_back(Stander(at));
                    continue;
                }
                Walker enemy = Goer(real(2.5f, 14.0f), {at});
                for (int k = 0; k < 40; ++k)
                    enemy.road.push_back(beside(at));
                enemy.walkMs = 4000;
                enemy.pauseMs = 10000;
                scene.all.push_back(enemy);
            }
            for (int i = static_cast<int>(real(0.0f, 5.0f)); i > 0; --i)
            {
                std::size_t const k = static_cast<std::size_t>(real(0.0f, 5.0f));
                Point const d = Sub(road[k + 1], road[k]);
                Point const off = Scale(Point{-d.y, d.x}, (i % 2 ? 1.0f : -1.0f) * real(6.0f, 40.0f) / Length(d));
                scene.walls.push_back(
                    {Add(Add(road[k], Scale(d, 0.15f)), off), Add(Add(road[k], Scale(d, 0.85f)), off)});
            }
            Run(scene, 900);
            lost += scene.all[0].arrivedMs ? 0 : 1;
            broken += scene.all[0].broken ? 1 : 0;
            turning += TurnsAMinute(scene.all[0]) > 3 ? 1 : 0;
        }
        if (table)
            std::printf("random walks, %s: %d of %d lost, %d turn round more than 3 times a minute\n",
                        stand ? "players stand" : "players work", lost, walks, turning);
        Check(!broken, "random: no step into a reach and no end before one: " + std::to_string(broken));
        Check(!lost, "random: every walk ends: " + std::to_string(lost));
        Check(!stand || turning * 100 <= walks, "random: none to and fro: " + std::to_string(turning));
    }
}

// --- The rules one by one ---

void Clock()
{
    // Held up for the patience, step by step: past once, with the flag up later, and in a test sooner
    for (bool flag : {false, true})
        for (bool shortened : {false, true})
        {
            ThreatStop stop;
            std::uint32_t firstMs = 0;
            int times = 0;
            for (std::uint32_t ms = 1000; ms <= 200000; ms += 200)
                if (HoldsUp(stop, flag, ms, shortened))
                {
                    ++times;
                    firstMs = firstMs ? firstMs : ms;
                }
                else
                    GoesPast(stop, flag, true, ms);
            std::uint32_t const patienceMs = shortened ? (flag ? 30000 : 10000) : (flag ? 180000 : 60000);
            Check(times == 1 && firstMs == 1000 + patienceMs, "clock: past once, after the patience");
            Check(GoesPast(stop, flag, true, 200000), "clock: it goes past while they are near");
            Check(GoesPast(stop, flag, false, 200000 + THREAT_FREE_MS - 1),
                  "clock: a short while without one is no end");
            ThreatStop over = stop;
            Check(!GoesPast(over, flag, false, 200000 + THREAT_FREE_MS), "clock: a long one is");
            Check(GoesPast(stop, true, true, 200000) == flag, "clock: a flag that goes up on the way ends it");
            Check(flag || (!stop.on && !stop.passes), "clock: ... and the next one counts anew");
            Check(!flag || GoesPast(stop, false, true, 200000), "clock: one that goes down does not");
        }
    // Asked once a second beside them the pass holds; one left standing is over when the next threat comes, an hour
    // later
    for (bool flag : {false, true})
    {
        ThreatStop stop;
        std::uint32_t ms = 1000;
        while (!HoldsUp(stop, flag, ms) && ms < 400000)
            ms += 200;
        bool holds = stop.passes;
        for (std::uint32_t second = 0; second < 300; ++second)
            holds = GoesPast(stop, flag, true, ms += 1000) && holds;
        Check(holds, "clock: beside them the pass holds for 5 minutes");
        ms += 3600000;
        Check(!GoesPast(stop, flag, true, ms) && !HoldsUp(stop, flag, ms) && stop.on,
              "clock: the first near one an hour later is waited for again");
    }
    // At the contested place it came for: a look of a few seconds, whatever its flag and the test
    for (bool flag : {false, true})
    {
        ThreatStop stop;
        bool early = false;
        for (std::uint32_t ms = 1000; ms < 1000 + THREAT_PATIENCE_CONTEST_MS; ms += 200)
            early = HoldsUp(stop, flag, ms, flag, true) || early;
        Check(!early && HoldsUp(stop, flag, 1000 + THREAT_PATIENCE_CONTEST_MS, flag, true),
              "clock: soon past at a contested place");
        // Its way past them does not start the wait anew
        Check(!HoldsUp(stop, flag, 1000 + 5 * THREAT_FREE_MS, flag, false) && stop.passes,
              "clock: a way past them is no wait");
    }
    // A way past them that failed: straight on until none is near
    ThreatStop past;
    past.on = past.passes = past.straight = true;
    past.nearMs = 2000;
    Check(GoesPast(past, false, false, 2000 + THREAT_FREE_MS - 1) && past.straight, "clock: straight on for a while");
    Check(!GoesPast(past, false, false, 2000 + THREAT_FREE_MS) && !past.straight, "clock: ... until the next threat");
    // The clock crosses waits and ways round, and starts anew once nobody held the bot up for a while
    ThreatStop stop;
    HoldsUp(stop, false, 0);
    HoldsUp(stop, false, THREAT_FREE_MS - 1);
    Check(stop.sinceMs == 0, "clock: a short pause goes on");
    HoldsUp(stop, false, 3 * THREAT_FREE_MS);
    Check(stop.sinceMs == 3 * THREAT_FREE_MS, "clock: a long one starts it anew");
}

void Ways()
{
    // The waypoints a way round leaves behind
    Way const kept = WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}, {140.0f, 0.0f}});
    Check(LeftBehind(kept, {80.0f, 40.0f}, {60.0f, 0.0f}), "left behind: a waypoint the bot has gone round");
    Check(!LeftBehind(kept, {40.0f, 40.0f}, {60.0f, 0.0f}), "left behind: not one ahead");
    Check(!LeftBehind(kept, {80.0f, 40.0f}, {60.0f, 20.0f}), "left behind: not a place off the kept way");
    Check(Covers(Player(1, {60.0f, 0.0f}, 25.0f), {80.0f, 0.0f}, 0.0f) &&
              !Covers(Player(1, {60.0f, 0.0f}, 25.0f), {90.0f, 0.0f}, 0.0f) &&
              !Covers(Creature(1, {60.0f, 0.0f}, 25.0f), {60.0f, 0.0f}, 0.0f),
          "covers: a place in a player's reach");
    std::array<Unit, 2> const near{Creature(1, {60.0f, 0.0f}, 25.0f), Player(2, {100.0f, 0.0f}, 25.0f)};
    Check(InThreatReach({80.0f, 0.0f}, near.data(), near.size(), 0.0f) &&
              !InThreatReach({60.0f, 0.0f}, near.data(), near.size(), 0.0f) &&
              InThreatReach({60.0f, 0.0f}, near.data(), near.size(), 16.0f),
          "covers: in the reach of one of those near, its pet's room included");
    // The way kept goes on past the walk's own end, as far as THREAT_WAY_YARDS
    std::array<Point, 3> const onward{Point{60.0f, 0.0f}, Point{60.0f, 50.0f}, Point{60.0f, 300.0f}};
    Way const on = WayOn(WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}}), onward.data(), onward.size());
    Check(on.count == 5 && on.points[3].y == 50.0f && std::fabs(on.points[4].y - 90.0f) < 0.01f,
          "way on: along the trip's next waypoints, as far as it is kept");
    Check(LeftBehind(on, {90.0f, 70.0f}, {60.0f, 50.0f}), "way on: ... and one of them can be left behind");
    Check(WayOn(WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}}), nullptr, 0).count == 2, "way on: any other walk's own way");
    Check(!WayOn(Way{}, onward.data(), onward.size()).count, "way on: none without a way");
}

// A player the way round led out of the look, and one gone nearer
void Known()
{
    Point const last{100.0f, 0.0f};
    Check(StaysKnown(last, {30.0f, 0.0f}, LOOK_YARDS, 0), "known: at the look's edge");
    Check(!StaysKnown(last, {31.0f, 0.0f}, LOOK_YARDS, 0), "known: not one that is gone within the look");
    Check(StaysKnown(last, {0.0f, 0.0f}, LOOK_YARDS, THREAT_FREE_MS - 1), "known: for 10 s");
    Check(!StaysKnown(last, {0.0f, 0.0f}, LOOK_YARDS, THREAT_FREE_MS), "known: ... and no longer");
}

void Waits()
{
    Point const from{0.0f, 0.0f};
    Unit enemy = Player(1, {50.0f, 5.0f}, 40.0f);
    Point spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(spot.x == 0.0f && spot.y == 0.0f, "wait: where it began, while the other stands");
    enemy.moving = true;
    enemy.allowedSpeed = 7.0f;
    enemy.moveAngle = 0.0f;
    spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(spot.x == 0.0f && spot.y == 0.0f, "wait: ... or goes away");
    enemy.moveAngle = 3.14159f;
    spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(std::fabs(spot.x + 3.0f) < 0.1f && spot.y <= -39.0f,
          "wait: beside its way when it comes on, on the bot's side");
    enemy.player = false;
    spot = WaitSpot(from, {-3.0f, 0.0f}, &enemy, 1, 0.0f);
    Check(spot.x == 0.0f && spot.y == 0.0f, "wait: a creature moves no wait");

    // A rest: led off by a player, not by a creature; a recovery by both. It goes on short of the wider reach the
    // layer leads it out of, so no rest is moved to and fro at the edge
    Watcher const bot{0.0f, 0.0f, Point{}, 0.0f};
    auto const near = [&](Unit const& unit, bool creatures, bool led)
    { return AnyRestNear(bot, &unit, 1, creatures, led); };
    Check(near(Player(1, {27.0f, 0.0f}, 25.0f), false, false), "rest: a player near");
    Check(!near(Player(1, {29.0f, 0.0f}, 25.0f), false, false), "rest: one a yard beyond its reach");
    Check(!near(Creature(1, {8.0f, 0.0f}, 10.0f), false, false), "rest: no creature moves it");
    Check(near(Creature(1, {8.0f, 0.0f}, 10.0f), true, false), "rest: ... but a recovery");
    float const wide = 25.0f + THREAT_REST_YARDS;
    Check(near(Player(1, {31.0f, 0.0f}, wide), false, true), "rest: led on past the reach");
    Check(!near(Player(1, {34.0f, 0.0f}, wide), false, true), "rest: ... and at rest before the edge it is led to");
}

// AZ20b: a bot that stands or rests does not stay where a creature it would leave as `strong` comes within reach
void Strong()
{
    Watcher const bot{0.0f, 0.0f, Point{}, 0.0f};
    int asked = 0;
    auto const cause = [&](Unit const& unit, bool strong, bool led = false, std::uint64_t known = 0, bool aside = false)
    {
        return StrongNear(bot, &unit, 1, known, led, aside,
                          [&](Unit const&)
                          {
                              ++asked;
                              return strong;
                          });
    };
    // 2447 at 13 levels above, at a walk
    Unit patrol = Creature(2447, {40.0f, 0.0f}, 33.0f);
    patrol.moving = true;
    patrol.moveAngle = 3.14159f;
    patrol.allowedSpeed = 2.5f;
    Check(cause(patrol, true) == 2447, "stand: one it would leave comes within reach");
    Check(!cause(patrol, false), "stand: one it would take moves it not");
    patrol.moveAngle = 0.0f;
    asked = 0;
    Check(!cause(patrol, true) && !asked, "stand: one that goes away moves it not, nor is it judged");
    patrol.x = 60.0f;
    patrol.moveAngle = 3.14159f;
    Check(!cause(patrol, true) && !asked, "stand: nor one far off");
    patrol.x = 30.0f;
    patrol.moving = false;
    Check(!cause(patrol, true), "stand: nor one that stood there before");
    Check(cause(patrol, true, true) == 2447, "stand: but led off, one that stopped still counts");
    // Led off, the stay ends with yards to spare, and the layer leads the bot farther than that
    float const edge = patrol.aggroReach + AGGRO_MARGIN_YARDS;
    patrol.x = edge + 1.0f;
    Check(cause(patrol, true, true) == 2447, "stand: led off, the edge of its reach is no end");
    patrol.x = edge + STRONG_LEAD_YARDS + 1.0f;
    Check(!cause(patrol, true, true), "stand: but one with yards to spare is");
    Unit led = patrol;
    LeadOffStrong(&led, 1, 1, false);
    Check(led.aggroReach == patrol.aggroReach, "stand: no other creature's reach grows");
    LeadOffStrong(&led, 1, patrol.id, false);
    Check(led.aggroReach > patrol.aggroReach + STRONG_LEAD_YARDS, "stand: led farther than where the stay ends");
    // ... its way ahead is in that whichever way it turns, so a bend of its path neither ends nor begins the stay
    patrol.moving = true;
    patrol.x = edge + ATTENTION_SECONDS * patrol.allowedSpeed - 1.0f;
    patrol.moveAngle = 3.14159f;
    Check(cause(patrol, true) == 2447, "stand: begins with its way ahead");
    patrol.moveAngle = 0.0f;
    Check(cause(patrol, true, true) == 2447, "stand: led off, a bend of its path is no end");
    patrol.x += STRONG_LEAD_YARDS + 2.0f;
    Check(!cause(patrol, true, true), "stand: but one far off on its way is");
    // ... and the bot knows of one it was led off that it comes on behind a hill
    patrol.x = 30.0f;
    patrol.moveAngle = 3.14159f;
    patrol.inSight = false;
    patrol.unseenSeconds = 60.0f;
    Check(!cause(patrol, true), "stand: nor one it never saw");
    Check(cause(patrol, true, false, 2447) == 2447, "stand: but the one it was led off before, behind a hill");
    patrol.inSight = true;
    patrol.unseenSeconds = 0.0f;
    patrol.state = UnitState::FightsOther;
    Check(!cause(patrol, true), "stand: nor one that fights another");
    patrol.state = UnitState::Free;
    patrol.bandYards = 7.5f;
    patrol.heightToBot = 40.0f;
    Check(!cause(patrol, true), "stand: nor one 40 yd above");
    // The place of the four strikes: 2447 on the hillside, 12 yd above, comes down and strikes at once below its band
    patrol.heightToBot = 12.0f;
    Check(cause(patrol, true) == 2447, "stand: but one that comes down the hillside");
    Check(cause(patrol, true, true) == 2447, "stand: led off, its height is no end");
    Unit above = patrol;
    LeadOffStrong(&above, 1, above.id, false);
    Check(above.heightToBot <= above.bandYards, "stand: led off, the layer keeps away from it at any height");
    // The ground stops the bot on its way off: it goes aside of the creature's way, and nowhere once that is past
    patrol.heightToBot = 0.0f;
    patrol.x = 45.0f;
    patrol.y = -10.0f;
    Point const aside = StrongSpot({}, &patrol, 1, patrol.id, 0.0f);
    Check(std::fabs(aside.x) < 0.1f && aside.y > 25.0f, "stand: stopped by the ground, it goes aside");
    Unit own = patrol;
    LeadOffStrong(&own, 1, own.id, true);
    Check(own.aggroReach == patrol.aggroReach, "stand: ... with the creature's own reach alone to keep it out");
    patrol.x = 30.0f;
    Check(cause(patrol, true, true, patrol.id, true) == 2447, "stand: ... for as long as the creature comes");
    patrol.moving = false;
    Check(!cause(patrol, true, true, patrol.id, true), "stand: ... and no longer than that");
    patrol.moving = true;
    patrol.moveAngle = 0.0f;
    Check(Length(StrongSpot({}, &patrol, 1, patrol.id, 0.0f)) == 0.0f, "stand: ... and nowhere for one that leaves");
    Unit enemy = Player(1, {20.0f, 0.0f}, 25.0f);
    enemy.moving = true;
    Check(!cause(enemy, true), "stand: a player is not this rule's");

    // BA15: a follower near a vessel's edge is not led off; the edge is read only once there is a cause
    int edges = 0;
    auto const atEdge = [&](bool near)
    {
        return [&edges, near]()
        {
            ++edges;
            return near;
        };
    };
    Check(!StayBegins(0, atEdge(false)) && !edges, "stand: no cause, no stay and no look for the edge");
    Check(StayBegins(2447, atEdge(false)) && edges == 1, "stand: a creature too strong: the stay begins");
    Check(!StayBegins(2447, atEdge(true)) && edges == 2, "stand: ... not for a follower near a vessel's edge");
}

// The layer beside a player: its keep-out leads a bot out, and a bot that fights has none (the glue gives no reach)
void Layer()
{
    Unit const enemy = Player(1, {20.0f, 0.0f}, 25.0f);
    Entry entry;
    entry.anchor = Anchor::Point;
    entry.kind = Kind::Within;
    entry.range = WAY_POINT_YARDS;
    entry.rank = Steering::RankValue(Steering::Rank::Walk);
    entry.source = Steering::SourceValue(Steering::Source::Walk);
    auto const step = [&](Unit const& unit)
    {
        Input in;
        in.bot.speed = 7.0f;
        in.units = &unit;
        in.unitCount = 1;
        in.entries = &entry;
        in.entryCount = 1;
        in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
        in.nowMs = 1000;
        return Decide(
            in, [](float angle, float yards)
            { return GroundAnswer{Ground::Floor, yards, yards * std::cos(angle), yards * std::sin(angle), 0.0f}; });
    };
    Output const out = step(enemy);
    Check(out.decision.move == Move::Go && std::cos(out.decision.angle) < 0.0f, "layer: out of a player's reach first");
    Unit busy = enemy;
    busy.state = UnitState::FightsOther;
    Check(step(busy).decision.move == Move::Go, "layer: also one's that fights a creature");
    Unit none = enemy;
    none.aggroReach = 0.0f;
    Check(step(none).decision.move != Move::Go, "layer: a player with no reach moves nobody");
    Unit high = enemy;
    high.heightToBot = 40.0f;
    Check(step(high).decision.move != Move::Go, "layer: nor one 40 yd above");
}
// The wrong rules, each caught by one named walk
struct MutantRow
{
    char const* rule;
    char const* walk;
    bool flag;
    WayRoundRules::Mutant way = WayRoundRules::Mutant::None;
    float pass = THREAT_PASS_YARDS;
};

constexpr std::array<MutantRow, 2> MUTANTS{{
    {"the sight's rim ends a way anywhere", "canyon noflag foot", false, WayRoundRules::Mutant::RimAnywhere},
    {"goes past a player with a circle of 2 yd", "canyon noflag foot", false, WayRoundRules::Mutant::None, 2.0f},
}};

constexpr std::array<std::pair<SteeringRules::Mutant, char const*>, 5> STAND_MUTANTS{{
    {SteeringRules::Mutant::StandLeavesAny, "leaves the stand for any creature"},
    {SteeringRules::Mutant::StandLeavesStill, "leaves the stand for a creature that stood there"},
    {SteeringRules::Mutant::StandEndsAtEdge, "ends the stay at the edge of its reach"},
    {SteeringRules::Mutant::StandForgets, "forgets the creature behind a hill"},
    {SteeringRules::Mutant::StandTrustsHeight, "waits for a creature that comes down the hillside"},
}};

void Mutants()
{
    int const passedBefore = passed;
    int const failedBefore = failed;
    int caught = 0;
    quiet = true;
    for (auto const& [wrong, rule] : STAND_MUTANTS)
    {
        failed = 0;
        SteeringRules::mutant = wrong;
        Strong();
        SteeringRules::mutant = SteeringRules::Mutant::None;
        std::printf("mutant \"%s\": %s (%d)\n", rule, failed ? "caught" : "NOT caught", failed);
        caught += failed ? 1 : 0;
    }
    for (MutantRow const& row : MUTANTS)
    {
        failed = 0;
        only = row.walk;
        WayRoundRules::mutant = row.way;
        passYards = row.pass;
        Walks(row.flag, 7.0f);
        WayRoundRules::mutant = WayRoundRules::Mutant::None;
        passYards = THREAT_PASS_YARDS;
        std::printf("mutant \"%s\": %s by \"%s\" (%d)\n", row.rule, failed ? "caught" : "NOT caught", row.walk, failed);
        caught += failed ? 1 : 0;
    }
    quiet = false;
    only = nullptr;
    passed = passedBefore + caught;
    failed = failedBefore + static_cast<int>(MUTANTS.size() + STAND_MUTANTS.size()) - caught;
}
}  // namespace

int main(int argc, char** argv)
{
    std::string const name = argc > 1 ? argv[1] : "";
    if (name == "seeds" && argc > 3)
    {
        table = true;
        RandomWalks(std::atoi(argv[2]), std::atoi(argv[3]));
        std::printf("threat-walk: %d passed, %d failed\n", passed, failed);
        return failed ? 1 : 0;
    }
    table = name == "table";
    verbose = argc > 1 && !table;
    only = verbose ? argv[1] : nullptr;
    Clock();
    Ways();
    Known();
    Waits();
    Strong();
    Layer();
    for (bool flag : {false, true})
        for (float speed : {7.0f, 14.0f})
            Walks(flag, speed);
    if (!only)
    {
        RandomWalks(1, 400);
        Mutants();
    }
    std::printf("threat-walk: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
