/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Standalone check of a walk near a player the bot keeps away from (src/Ai/Steering/ThreatWalkRules.h, world PvP
// WP67a): the count of the time held up, who is in the way, the answer's rows, a rest; then whole walks along a road,
// driven as Steering.cpp drives them (the watch, the choice, the layer's steps, the holds) and as a trip orders them
// (waypoints, orders of 90 yd), past players that stand, walk, work beside the road or keep away themselves. Each walk
// says whether it arrived, how near it came and how often it turned round. Build (module root):
//   clang++ -std=c++20 -Wall -Wextra -I src/Ai/Steering tests/threat-walk-selftest.cpp
// With a walk's name as argument it prints that walk alone, step by step; with `table` a line for every walk
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "SteeringRanks.h"
#include "ThreatWalkRules.h"

using namespace SteeringRules;

namespace
{
constexpr float FLAGGED_YARDS = 40.0f;    // WorldPvp::THREAT_REACH_FLAGGED_YARDS
constexpr float UNFLAGGED_YARDS = 25.0f;  // WorldPvp::THREAT_REACH_UNFLAGGED_YARDS
constexpr float LOOK_YARDS = 70.0f;       // WorldPvp::THREAT_LOOK_YARDS
constexpr float KEEP_LOOK_YARDS = 90.0f;  // WorldPvp::THREAT_KEEP_LOOK_YARDS
constexpr std::uint32_t TICK_MS = 100;

int passed = 0;
int failed = 0;

void Check(bool ok, std::string const& what)
{
    if (ok)
        ++passed;
    else
    {
        ++failed;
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

// --- One walker: a trip and the steering layer's walk, as the glue runs them ---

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
    std::vector<Point> spline;   // the points on; empty: it stands
    std::uint32_t splineMs = 0;  // since when it runs
    Point order;                 // the trip's order
    bool layerMoves = false;     // the layer's own order moves it
    float layerAngle = 0.0f;
    float moveAngle = 0.0f;
    bool moving = false;

    // Steering::Store's part
    std::vector<Unit> units;
    ThreatStop stop;
    bool walk = false;  // the walk source holds
    WalkHold hold = WalkHold::None;
    bool threatLed = false;
    Way kept;
    WalkPast past;
    RoundGain gain;
    Point spot;                // where the wait began
    std::uint32_t goneMs = 0;  // the last step of a way round
    std::uint32_t beginMs = 0;
    std::uint32_t lookMs = 0;
    std::uint32_t nextWatchMs = 0;
    std::uint32_t nextStepMs = 0;
    std::uint32_t nextTripMs = 0;
    Memory memory;
    State state = State::Inactive;

    // What the walk showed
    std::uint32_t arrivedMs = 0;
    float nearest = std::numeric_limits<float>::max();    // to one it keeps away from, until it goes past
    std::uint32_t passedMs = 0;                           // when it began to go past them; 0: never
    float pastYards = std::numeric_limits<float>::max();  // how near it came while it did
    int rounds = 0;
    int waits = 0;
    int fails = 0;
    float walked = 0.0f;
    std::vector<Point> trace;  // every 5 yd
    std::vector<std::uint32_t> turnsAt;
};

struct Scene
{
    std::vector<Wall> walls;
    std::vector<Walker> all;
    std::uint32_t nowMs = 100000;
};

bool verbose = false;
bool table = false;
char const* only = nullptr;

Bot BotOf(Walker const& me)
{
    Bot bot;
    bot.x = me.at.x;
    bot.y = me.at.y;
    bot.speed = me.speed;
    bot.facing = me.moveAngle;
    return bot;
}

// The near picture (Describe, FillNear): the players it keeps away from
void FillNear(Scene const& scene, Walker& me)
{
    std::vector<Unit> const before = std::exchange(me.units, {});
    if (!me.keepsAway)
        return;
    bool near = false;
    for (Walker const& other : scene.all)
    {
        bool const known =
            std::any_of(before.begin(), before.end(), [&](Unit const& unit) { return unit.id == other.id; });
        if (other.id == me.id || !other.flag || Length(Sub(other.at, me.at)) > (known ? KEEP_LOOK_YARDS : LOOK_YARDS))
            continue;
        Unit unit = Player(other.id, other.at, me.flag ? FLAGGED_YARDS : UNFLAGGED_YARDS);
        unit.moving = other.moving;
        unit.moveAngle = other.moveAngle;
        unit.allowedSpeed = other.speed;
        me.units.push_back(unit);
        near = true;
    }
    if (GoesPast(me.stop, me.flag, near, scene.nowMs))
        for (Unit& unit : me.units)
            unit.aggroReach = THREAT_PASS_YARDS;
}

std::vector<Met> MetOf(Walker const& me)
{
    std::vector<Met> met;
    AttentionList const list = Attend(Watcher{me.at.x, me.at.y, Point{}, 0.0f}, me.units.data(), me.units.size());
    for (std::size_t i = 0; i < list.count; ++i)
    {
        Met m;
        m.unit = me.units[list.unit[i]];
        met.push_back(m);
    }
    return met;
}

void Say(Scene const& scene, Walker const& me, char const* what)
{
    if (verbose)
        std::printf("  %6.1f s %s %s at %.0f %.0f\n", static_cast<float>(scene.nowMs - 100000) / 1000.0f, me.name, what,
                    me.at.x, me.at.y);
}

Way LongWay(Walker const& me, std::uint32_t nowMs)
{
    Way way = WayOf(me.at, me.spline.data(), me.spline.size(), SplineFresh(nowMs - me.splineMs), THREAT_WAY_YARDS);
    if (!me.spline.empty())
        OrderEndOf(way, me.spline.back(), me.order, WalkEnd{me.order, me.road[me.next], true});
    way = LegWay(way, THREAT_WAY_YARDS);
    return WayOn(way, me.road.data() + me.next + 1, std::min(THREAT_ONWARD_MAX, me.road.size() - me.next - 1));
}

WalkOut ChooseWalk(Scene& scene, Walker& me, Way const& way, std::vector<Met> const& met)
{
    WalkIn in;
    in.bot = BotOf(me);
    in.way = way;
    in.units = me.units.data();
    in.unitCount = me.units.size();
    in.met = met.data();
    in.metCount = met.size();
    in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
    in.walkRank = Steering::RankValue(Steering::Rank::Walk);
    in.walkSource = Steering::SourceValue(Steering::Source::Walk);
    in.nowMs = scene.nowMs;
    auto const ground = [&](GroundAnswer const* after, float angle, float yards)
    { return GroundOf(scene.walls, after ? Point{after->endX, after->endY} : me.at, angle, yards); };
    WalkOut out = Choose(in, ground);
    AnswerThreats(in, way, me.stop, out, ground);
    Settle(in, out);
    if (out.answer != WalkAnswer::Nothing && HoldsUp(me.stop, me.flag, scene.nowMs))
    {
        me.passedMs = scene.nowMs;
        Say(scene, me, "goes past");
    }
    return out;
}

void Withdraw(Scene& scene, Walker& me, char const* why)
{
    Say(scene, me, why);
    me.walk = false;
    me.hold = WalkHold::None;
    me.past = WalkPast{};
    me.layerMoves = false;
    me.spline.clear();
    me.moving = false;
    me.memory = Memory{};
    me.nextTripMs = scene.nowMs;  // the layer wakes the AI
}

void Hold(Scene& scene, Walker& me)
{
    if (!me.walk || me.hold != WalkHold::Wait)
    {
        ++me.waits;
        Say(scene, me, "waits");
        me.beginMs = me.lookMs = scene.nowMs;
        me.spot = me.at;
    }
    me.walk = true;
    me.hold = WalkHold::Wait;
    me.past = WalkPast{};
}

void ActWalk(Scene& scene, Walker& me, WalkOut const& out, Way const& way)
{
    if (out.answer == WalkAnswer::Nothing)
    {
        if (me.walk)
            Withdraw(scene, me, "way clear");
        return;
    }
    me.kept = way;
    if (!me.walk)
    {
        me.spline.clear();
        me.nextStepMs = scene.nowMs;
        me.memory = Memory{};
    }
    if (out.answer == WalkAnswer::Wait)
    {
        Hold(scene, me);
        return;
    }
    me.past = WalkPast{};
    for (std::size_t i = 0; i < out.count; ++i)
        if (out.each[i].id == out.lead && out.each[i].past.found)
        {
            PastWay const& priced = out.each[i].past;
            me.past = WalkPast{true, priced.seconds, 0, me.at, priced.side, priced.to, 0, out.lead, false};
        }
    ++me.rounds;
    Say(scene, me, me.past.on ? "goes round by the pieces" : "goes round by steps");
    me.walk = true;
    me.hold = WalkHold::None;
    me.beginMs = scene.nowMs;
    me.gain = RoundGain{};
}

void KeepWalk(Scene& scene, Walker& me)
{
    Way const rest = Rest(me.kept, me.at);
    std::vector<Met> const met = MetOf(me);
    if (me.hold == WalkHold::Wait)
    {
        if (scene.nowMs - me.lookMs >= WALK_LOOK_MS)
        {
            me.lookMs = scene.nowMs;
            if (met.empty())
                Withdraw(scene, me, "way clear");
            else
                ActWalk(scene, me, ChooseWalk(scene, me, rest, met), rest);
        }
        else if (HoldsUp(me.stop, me.flag, scene.nowMs))
        {
            me.passedMs = scene.nowMs;
            Say(scene, me, "goes past");
        }
        return;
    }
    me.goneMs = scene.nowMs;
    WalkKeep const keep = KeepRound(BotOf(me), rest, me.units.data(), me.units.size(), met.data(), met.size(), false,
                                    scene.nowMs - me.beginMs, me.past, me.gain, scene.nowMs);
    if (HoldsUp(me.stop, me.flag, scene.nowMs))
    {
        me.passedMs = scene.nowMs;
        Say(scene, me, "goes past");
    }
    NoteRound(me.stop, keep, scene.nowMs);
    if (keep == WalkKeep::Renew)
        return;
    if (keep == WalkKeep::Clear || (keep == WalkKeep::Dry && rest.cut))
    {
        Withdraw(scene, me, WordOf(keep));
        return;
    }
    if (me.stop.failed && me.stop.failedMs == scene.nowMs)
        ++me.fails;
    Say(scene, me, WordOf(keep));
    ActWalk(scene, me, ChooseWalk(scene, me, rest, met), rest);
}

void LayerStep(Scene& scene, Walker& me)
{
    me.nextStepMs = scene.nowMs + 200;
    FillNear(scene, me);
    KeepWalk(scene, me);
    if (!me.walk)
        return;
    std::vector<Met> const met = MetOf(me);
    Way const rest = Rest(me.kept, me.at);
    Point aim = WaitSpot(me.spot, me.at, me.units.data(), me.units.size(), 0.0f);
    if (me.hold == WalkHold::None)
        aim = RoundAim(me.past, BotOf(me),
                       WalkPoint(rest, me.units.data(), me.units.size(), met.data(), met.size(), 0.0f));
    std::array<Entry, LIST_MAX> entries{};
    std::size_t const count = WalkEntries(aim, met.data(), met.size(), Steering::RankValue(Steering::Rank::Walk),
                                          entries.data(), entries.size());
    for (std::size_t e = 0; e < count; ++e)
        entries[e].source = Steering::SourceValue(Steering::Source::Walk);
    Input in;
    in.bot = BotOf(me);
    in.units = me.units.data();
    in.unitCount = me.units.size();
    in.entries = entries.data();
    in.entryCount = count;
    in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
    in.memory = me.memory;
    in.nowMs = scene.nowMs;
    Output const out = Decide(in, [&](float angle, float yards) { return GroundOf(scene.walls, me.at, angle, yards); });
    me.memory = out.memory;
    me.state = out.report.state;
    me.layerMoves = out.decision.move == Move::Go;
    me.layerAngle = out.decision.angle;
}

void Watch(Scene& scene, Walker& me)
{
    me.nextWatchMs = scene.nowMs + WATCH_MS;
    if (me.spline.empty())
        return;
    FillNear(scene, me);
    std::vector<Met> const met = MetOf(me);
    if (met.empty())
        return;
    Way const way = LongWay(me, scene.nowMs);
    ActWalk(scene, me, ChooseWalk(scene, me, way, met), way);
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
        bool covered = me.goneMs && scene.nowMs - me.goneMs < THREAT_FREE_MS && LeftBehind(me.kept, me.at, waypoint);
        for (Unit const& unit : me.units)
        {
            Point centre;
            float radius = 0.0f;
            covered = covered || (IsThreat(unit) && KeepOutOf(unit, 0.0f, centre, radius) &&
                                  Length(Sub(waypoint, centre)) < radius);
        }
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
        // Back to the road's nearest place first
        Point const d = Sub(to, from);
        float const t = std::clamp(Dot(Sub(me.at, from), d) / Dot(d, d), 0.0f, 1.0f);
        me.spline.push_back(Add(from, Scale(d, t)));
    }
    me.spline.push_back(order);
    me.splineMs = scene.nowMs;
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
                "waits %d, "
                "failed %d, walked %.0f yd\n",
                name.c_str(), me.name, seconds, std::min(me.nearest, 999.0f), me.passedMs ? 1 : 0,
                std::min(me.pastYards, 999.0f), turns, me.rounds, me.waits, me.fails, me.walked);
        Check(me.arrivedMs && seconds <= want.seconds, who + ": arrives in time: " + std::to_string(seconds) + " s");
        Check(turns <= 3, who + ": turns round at most 3 times a minute: " + std::to_string(turns));
        Check(me.nearest >= want.yards, who + ": keeps away: " + std::to_string(me.nearest) + " yd");
        Check(me.pastYards >= want.past, who + ": goes past on their far side: " + std::to_string(me.pastYards));
        Check((me.passedMs != 0) == want.passes, who + ": goes past them only where it is held up");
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

void Canyon(Scene& scene, float halfWidth, float from, float to)
{
    scene.walls.push_back({{from, halfWidth}, {to, halfWidth}});
    scene.walls.push_back({{from, -halfWidth}, {to, -halfWidth}});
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
        // An opening of 50 yd: room beside the short reach, none beside the wide one
        Scene scene;
        scene.walls.push_back({{170.0f, 25.0f}, {170.0f, 120.0f}});
        scene.walls.push_back({{170.0f, -25.0f}, {170.0f, -120.0f}});
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({200.0f, 5.0f})};
        Play(scene, "gate" + kind, {flag ? heldUp : Want{round, keep}});
    }
    for (float other : {2.5f, 7.0f, 14.0f})
    {
        std::string const pace = kind + " " + std::to_string(static_cast<int>(other));
        // One that comes straight on faster than the bot walks comes nearer than its reach: nobody outruns it
        bool const outrun = other > speed;
        Scene scene;
        scene.all = {Bot1(flag, speed, road(100.0f)), Goer(other, Road(400.0f, 0.0f, 100.0f))};
        Play(scene, "head-on" + pace, {{round * 1.1f, outrun ? 20.0f : keep}});
        Scene ahead;
        ahead.all = {Bot1(flag, speed, road(100.0f)), Goer(other, Road(60.0f, 600.0f, 100.0f))};
        Play(ahead, "ahead" + pace, {{round, keep, false, other >= speed}});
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
    // or goes past; two whose flags are up on foot wait, each at its end, and go past each other at last
    for (bool narrow : {false, true})
    {
        Scene scene;
        if (narrow)
            Canyon(scene, 15.0f, 120.0f, 280.0f);
        Walker two = Bot1(true, speed, Road(400.0f, 0.0f, 100.0f));
        two.name = "two";
        scene.all = {Bot1(flag, speed, road(100.0f)), two};
        float const seconds = narrow ? straight * 1.5f : round;
        bool const waits = narrow && flag && speed <= 7.0f;
        Play(scene, (narrow ? "pair in a canyon" : "pair") + kind,
             {waits ? heldUp : Want{seconds, keep}, waits ? heldUp : Want{seconds, flag ? keep : 0.0f, false, !flag}});
    }
    {
        // Three side by side: round all of them, or past them after the wait
        Scene scene;
        scene.all = {Bot1(flag, speed, road(100.0f)), Stander({180.0f, 5.0f}), Stander({215.0f, -10.0f}),
                     Stander({240.0f, 12.0f})};
        Play(scene, "three" + kind, {flag ? Want{round * 1.05f, keep} : heldUp});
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
void RandomWalks()
{
    if (only)
        return;
    constexpr int WALKS = 400;
    for (bool stand : {true, false})
    {
        int lost = 0;
        int turning = 0;
        for (int seed = 1; seed <= WALKS; ++seed)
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
            turning += TurnsAMinute(scene.all[0]) > 3 ? 1 : 0;
        }
        if (table)
            std::printf("random walks, %s: %d of %d lost, %d turn round more than 3 times a minute\n",
                        stand ? "players stand" : "players work", lost, WALKS, turning);
        Check(!lost, "random: every walk ends: " + std::to_string(lost));
        Check(!stand || turning * 100 <= WALKS, "random: none to and fro: " + std::to_string(turning));
    }
}

// --- The rules one by one ---

Way WayAlong(std::vector<Point> const& points, bool fresh = true)
{
    return WayOf(points[0], points.data() + 1, points.size() - 1, fresh, THREAT_WAY_YARDS);
}

Bot BotAt(Point at, float speed = 7.0f)
{
    Bot bot;
    bot.x = at.x;
    bot.y = at.y;
    bot.speed = speed;
    return bot;
}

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
    past.on = past.passes = true;
    NoteRound(past, WalkKeep::Closed, 1000);
    Check(!past.straight, "clock: a way past planned anew has not failed");
    NoteRound(past, WalkKeep::Spent, 2000);
    Check(past.straight && !GoesPast(past, false, false, 2000 + THREAT_FREE_MS) && !past.straight,
          "clock: one that failed is not tried again before the next threat");
    // The clock crosses waits and ways round, and starts anew once nobody held the bot up for a while
    ThreatStop stop;
    HoldsUp(stop, false, 0);
    HoldsUp(stop, false, THREAT_FREE_MS - 1);
    Check(stop.sinceMs == 0, "clock: a short pause goes on");
    HoldsUp(stop, false, 3 * THREAT_FREE_MS);
    Check(stop.sinceMs == 3 * THREAT_FREE_MS, "clock: a long one starts it anew");
    // A failed way round: no other for a while
    stop = ThreatStop{};
    NoteRound(stop, WalkKeep::Spent, 1000);
    Check(
        !MayRound(stop, 1000) && !MayRound(stop, 1000 + THREAT_RETRY_MS - 1) && MayRound(stop, 1000 + THREAT_RETRY_MS),
        "clock: a way round that failed is not tried at once again");
    stop = ThreatStop{};
    for (std::uint8_t i = 0; i < THREAT_REPLANS_MAX; ++i)
        NoteRound(stop, WalkKeep::Closed, 1000);
    Check(MayRound(stop, 1000), "clock: a way planned anew a few times has not failed");
    NoteRound(stop, WalkKeep::Closed, 1000);
    Check(!MayRound(stop, 1000), "clock: ... once more, and it has");
    stop = ThreatStop{};
    NoteRound(stop, WalkKeep::Closed, 1000);
    NoteRound(stop, WalkKeep::Clear, 2000);
    Check(MayRound(stop, 2000) && !stop.replans, "clock: one that is over has not failed");
}

void Places()
{
    Way const way = WayAlong({{0.0f, 0.0f}, {150.0f, 0.0f}});
    auto const place = [&](Unit const& unit, Point bot = {0.0f, 0.0f})
    { return PlaceOf(BotAt(bot), unit, bot.x > 0.0f ? WayAlong({bot, {150.0f, 0.0f}}) : way); };
    Unit const stands = Player(9, {100.0f, 10.0f}, 25.0f);
    Check(place(stands).onWay && !place(stands).soon && !place(stands).inside, "place: one that stands far on the way");
    Check(!place(Player(9, {100.0f, 29.0f}, 25.0f)).onWay, "place: one beside it, a yard farther than its reach");
    Check(place(Player(9, {35.0f, 0.0f}, 25.0f)).soon, "place: soon");
    ThreatPlace const inside = place(Player(9, {110.0f, 0.0f}, 25.0f), {100.0f, 0.0f});
    Check(inside.inside && inside.onWay, "place: in the reach, and the way leads nearer");
    Check(!place(Player(9, {90.0f, 0.0f}, 25.0f), {100.0f, 0.0f}).onWay, "place: in the reach, and the way leads out");
    Check(place(Player(9, {150.0f, 5.0f}, 25.0f)).end, "place: the walk's end lies in the reach");
    Check(!PlaceOf(BotAt({0.0f, 0.0f}), Player(9, {150.0f, 5.0f}, 25.0f), WayAlong({{0.0f, 0.0f}, {500.0f, 0.0f}})).end,
          "place: a way that goes on has its end elsewhere");
    // One that walks: where it is within 2 s, not where it stands now
    Unit walks = Player(9, {60.0f, 0.0f}, 25.0f);
    walks.moving = true;
    walks.allowedSpeed = 7.0f;
    Check(!place(walks).onWay, "place: one that walks ahead on the road is not in the way");
    walks.moveAngle = 3.14159f;
    walks.x = 50.0f;
    Check(place(walks).onWay && place(walks).soon, "place: one that comes on is");
    Unit creature = Player(9, {60.0f, 0.0f}, 25.0f);
    creature.player = false;
    Check(!place(creature).onWay, "place: a creature is the other rule's");
    Unit high = Player(9, {60.0f, 0.0f}, 25.0f);
    high.heightToBot = 40.0f;
    Check(!place(high).onWay, "place: nobody from another height");
    Unit busy = Player(9, {60.0f, 0.0f}, 25.0f);
    busy.state = UnitState::FightsOther;
    Check(place(busy).onWay, "place: one that fights a creature is in the way as before");
    Unit hidden = Player(9, {60.0f, 0.0f}, 25.0f);
    hidden.inSight = false;
    hidden.unseenSeconds = 5.0f;
    Check(place(hidden).onWay, "place: one behind a tree is remembered");
    hidden.unseenSeconds = THREAT_LAPSE_SECONDS;
    Check(!place(hidden).onWay, "place: ... for a while");
}

struct Answered
{
    WalkOut out;
    bool led = false;
};

// Choose and AnswerThreats as the glue asks them, over units that all have attention
Answered Ask(std::vector<Unit> const& units, Way const& way, bool walls = false, ThreatStop const& stop = {},
             std::vector<Wall> const& rocks = {})
{
    std::vector<Met> met;
    for (Unit const& unit : units)
    {
        Met m;
        m.unit = unit;
        m.judged = Judged::Take;
        met.push_back(m);
    }
    WalkIn in;
    in.bot = BotAt(way.points[0]);
    in.way = NearPart(way);
    in.units = units.data();
    in.unitCount = units.size();
    in.met = met.data();
    in.metCount = met.size();
    in.fightSeconds = 0.0f;  // no way past a creature is worth it
    in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
    in.walkRank = Steering::RankValue(Steering::Rank::Walk);
    in.walkSource = Steering::SourceValue(Steering::Source::Walk);
    in.nowMs = 100000;
    std::vector<Wall> const sides{{{-50.0f, 10.0f}, {400.0f, 10.0f}}, {{-50.0f, -10.0f}, {400.0f, -10.0f}}};
    auto const ground = [&](GroundAnswer const* after, float angle, float yards)
    { return GroundOf(walls ? sides : rocks, after ? Point{after->endX, after->endY} : way.points[0], angle, yards); };
    Answered answered;
    answered.out = Choose(in, ground);
    AnswerThreats(in, way, stop, answered.out, ground);
    Settle(in, answered.out);
    answered.led = ThreatLeads(answered.out);
    return answered;
}

Unit Creature(std::uint64_t id, Point at, float reach)
{
    Unit unit = Player(id, at, reach);
    unit.player = false;
    return unit;
}

void Answers()
{
    Way const way = WayAlong({{0.0f, 0.0f}, {150.0f, 0.0f}, {300.0f, 0.0f}});
    Answered far = Ask({Player(1, {65.0f, 0.0f}, 25.0f)}, way);
    Check(far.out.answer == WalkAnswer::Round && far.out.lead == 1 && far.led && far.out.each[0].past.found,
          "answer: round one that stands, as soon as it is in the way");
    Check(std::fabs(far.out.each[0].past.side.y) >= 28.0f, "answer: ... outside its reach");
    Check(Ask({Player(1, {65.0f, 0.0f}, 25.0f)}, way, true).out.answer == WalkAnswer::Nothing,
          "answer: with no way round the walk goes on until it is near");
    // Rocks half way to it, 25 yd out on both sides: the nearest way round is closed, a wider one is not
    Answered const wide = Ask({Player(1, {65.0f, 0.0f}, 25.0f)}, way, false, {}, {{{32.0f, -25.0f}, {32.0f, 25.0f}}});
    Check(wide.out.answer == WalkAnswer::Round && std::fabs(wide.out.each[0].past.side.y) >= 45.0f,
          "answer: ... by a wider way where the nearest is closed");
    Answered const near = Ask({Player(1, {38.0f, 0.0f}, 25.0f)}, way, true);
    Check(near.out.answer == WalkAnswer::Round && near.led && near.out.probed && !near.out.each[0].past.found,
          "answer: ... then round by the layer's own steps while they gain ground");
    Answered const goal = Ask({Player(1, {38.0f, 0.0f}, 25.0f)}, WayAlong({{0.0f, 0.0f}, {45.0f, 0.0f}}));
    Check(goal.out.answer == WalkAnswer::Wait && goal.led, "answer: a wait where the walk's own end lies in the reach");
    ThreatStop failed;
    NoteRound(failed, WalkKeep::Spent, 99000);
    Check(Ask({Player(1, {38.0f, 0.0f}, 25.0f)}, way, false, failed).out.answer == WalkAnswer::Wait,
          "answer: after a way round that failed it waits");
    Check(Ask({Player(1, {65.0f, 40.0f}, 25.0f)}, way).out.answer == WalkAnswer::Nothing,
          "answer: nothing for one beside");
    // It goes past them: by the side away from the player, as far off as the ground allows; else straight on, no wait
    ThreatStop passes;
    passes.on = passes.passes = true;
    Unit const aside = Player(1, {50.0f, 4.0f}, THREAT_PASS_YARDS);
    Answered const wideGap = Ask({aside}, way, false, passes);
    Check(wideGap.out.answer == WalkAnswer::Round && wideGap.out.each[0].past.side.y <= -14.0f,
          "answer: past one on the far side");
    Answered const gap = Ask({aside}, way, true, passes);
    Check(gap.out.answer == WalkAnswer::Round && gap.out.each[0].past.side.y <= -4.0f &&
              gap.out.each[0].past.side.y >= -10.0f,
          "answer: ... within the walls of a gap");
    std::vector<Wall> const slit{{{-50.0f, 2.0f}, {45.0f, 2.0f}}, {{-50.0f, -2.0f}, {400.0f, -2.0f}}};
    for (float x : {50.0f, 12.0f})
        Check(
            Ask({Player(1, {x, 1.0f}, THREAT_PASS_YARDS)}, way, false, passes, slit).out.answer == WalkAnswer::Nothing,
            "answer: ... straight on where there is no room");
    passes.straight = true;
    Check(Ask({aside}, way, false, passes).out.answer == WalkAnswer::Nothing,
          "answer: ... and after a way past them that failed");
    // Two: one way round for both
    Answered const two = Ask({Player(1, {60.0f, 8.0f}, 25.0f), Player(2, {68.0f, -8.0f}, 25.0f)}, way);
    int rounds = 0;
    for (std::size_t i = 0; i < two.out.count; ++i)
        rounds += two.out.each[i].answer == WalkAnswer::Round ? 1 : 0;
    Check(rounds == 1 && two.led, "answer: one way round two players");
    // A creature beside: its own answer stays, unless it stands in the player's reach
    Unit const creature = Creature(3, {30.0f, 0.0f}, 10.0f);
    WalkAnswer const alone = Ask({creature}, way).out.each[0].answer;
    Check(alone == WalkAnswer::Attack, "answer: a creature the bot takes is attacked");
    Answered const beside = Ask({creature, Player(1, {60.0f, 60.0f}, 25.0f)}, way);
    Check(beside.out.each[0].answer == alone && !beside.led, "answer: ... also with a player beside the way");
    Answered const guarded = Ask({creature, Player(1, {50.0f, 0.0f}, 25.0f)}, way);
    Check(guarded.out.each[0].answer != WalkAnswer::Attack && guarded.led, "answer: ... not in a player's reach");
    // A player is never the other rule's
    Unit const none = Player(1, {30.0f, 0.0f}, 0.0f);
    Check(Ask({none}, way).out.answer == WalkAnswer::Nothing, "answer: a player with no reach is nobody to the walk");
}

void Ways()
{
    std::vector<Point> const onward{{100.0f, 0.0f}, {100.0f, 100.0f}, {300.0f, 100.0f}};
    Way const on = WayOn(WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}}), onward.data(), onward.size());
    Check(on.cut && on.count == 4 && std::fabs(WayLength(on) - THREAT_WAY_YARDS) < 0.1f,
          "way on: past the walk's end, as far as a player is looked for");
    Check(on.points[2].x == 100.0f && std::fabs(on.points[3].y - 50.0f) < 0.1f, "way on: along the waypoints");
    Way const cut = WayAlong({{0.0f, 0.0f}, {400.0f, 0.0f}});
    Check(WayOn(cut, onward.data(), onward.size()).count == cut.count, "way on: a way cut short has nothing after it");
    Check(WayLength(NearPart(cut)) <= WAY_YARDS + 0.1f && NearPart(cut).cut, "way on: the creatures' part of it");
    Way const close = WayAlong({{0.0f, 0.0f}, {50.0f, 0.0f}});
    Check(NearPart(close).count == close.count && !NearPart(close).cut, "way on: a short one is the same");
    // The waypoints a way round leaves behind
    Way const kept = WayAlong({{0.0f, 0.0f}, {60.0f, 0.0f}, {140.0f, 0.0f}});
    Check(LeftBehind(kept, {80.0f, 40.0f}, {60.0f, 0.0f}), "left behind: a waypoint the bot has gone round");
    Check(!LeftBehind(kept, {40.0f, 40.0f}, {60.0f, 0.0f}), "left behind: not one ahead");
    Check(!LeftBehind(kept, {80.0f, 40.0f}, {60.0f, 20.0f}), "left behind: not a place off the kept way");
    Check(Covers(Player(1, {60.0f, 0.0f}, 25.0f), {80.0f, 0.0f}, 0.0f) &&
              !Covers(Player(1, {60.0f, 0.0f}, 25.0f), {90.0f, 0.0f}, 0.0f) &&
              !Covers(Creature(1, {60.0f, 0.0f}, 25.0f), {60.0f, 0.0f}, 0.0f),
          "covers: a place in a player's reach");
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
        in.bot = BotAt({0.0f, 0.0f});
        in.units = &unit;
        in.unitCount = 1;
        in.entries = &entry;
        in.entryCount = 1;
        in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
        in.nowMs = 1000;
        return Decide(in, [](float angle, float yards) { return GroundOf({}, {0.0f, 0.0f}, angle, yards); });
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
}  // namespace

int main(int argc, char** argv)
{
    std::string const name = argc > 1 ? argv[1] : "";
    table = name == "table";
    verbose = argc > 1 && !table;
    only = verbose ? argv[1] : nullptr;
    Clock();
    Places();
    Answers();
    Ways();
    Waits();
    Layer();
    for (bool flag : {false, true})
        for (float speed : {7.0f, 14.0f})
            Walks(flag, speed);
    RandomWalks();
    std::printf("threat-walk: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
