/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The rule of a fight's place (src/Ai/Steering/FightPlaceRules.h; PHASES-D-E.md §1, FP1 to FP6; CF13b): FP5's rank
// order, and hand-made fights played forward with SteeringRules::Decide on a flat floor, at least one per invariant:
// I-FP1 one mover (a movement that is not the layer's has the bot until it ended; the far approach is a path), I-FP2 a
// target that can be reached is reached (the entries above FightReach together never close its region, FightDanger's
// case excepted), I-FP3 from a cast's start to its end the layer starts no move unless FightDanger or a test row
// breaks, I-FP4 Fight's entries end with the target, the fight, death, a flight or "stay", I-FP5 in reach with nothing
// broken the bot stands, I-FP6 a step out of an area ends outside it and in no other known one, I-FP7 a reach reported
// granted is served by the layer's next step or taken by a later grant of its own kind, I-FP8 FightBack is on exactly
// while it gains (one after another unit, one that casts, a row that needs distance, a step of I-FP10) for a ranged bot
// or a healer whose row is allowed (AU60a), I-FP10 a step from an enemy that cannot keep up begins, goes and ends as
// awareness-4 INTERFACE.md §8 says: its next cast ends before the enemy is back (AU60c), I-FP9 a cast refused for a
// step between two casts (the default keep-out, the shift, the Back row, a stance) or out of a danger (awareness-8 BA6)
// leaves no hold, for at most STEP_FIRST_MS from the first refused after the bot's last cast, and every other refusal
// holds as FP5 says (AU12b, awareness-4 INTERFACE.md §1, its invariant 13); while such a step runs a class action does
// not stop the bot. I-FP11 a path does not switch the harmful areas off: a bot in one leaves it, a
// path that comes into one waits at its edge, and after EDGE_WAIT_MS the bot crosses once (VP2). Invariant 0 is a
// case's own expectation. Then generated fights (part b): seeded fights of every role, played forward in 0.2 s steps
// with the target moving and turning, casts, harmful areas, free creatures, creatures fighting the group, foreign moves
// and stops, target changes, flight, stay and walls, every invariant checked at each step it applies to, and a calm
// tail that shows whether the bot reaches its target. Then one wrong rule per invariant (the design's table), each
// caught by its invariant, and the time per call at the largest picture.

#define FIGHT_PLACE_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "FightAreaRules.h"
#include "FightPlaceRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

namespace
{
namespace FP = FightPlaceRules;
namespace SR = SteeringRules;
using Steering::Rank;
using Steering::RankValue;

constexpr int INVARIANTS = 14;

struct Tally
{
    long passed = 0;
    long failed = 0;
    std::array<long, INVARIANTS + 1> passedBy{};
    std::array<long, INVARIANTS + 1> failedBy{};
    bool quiet = false;
    int printed = 0;
};

Tally tally;
char const* currentCase = "";
std::uint32_t currentSeed = 0;
int currentStep = -1;

void Check(int invariant, bool pass, char const* what)
{
    if (pass)
    {
        ++tally.passed;
        ++tally.passedBy[invariant];
        return;
    }
    ++tally.failed;
    ++tally.failedBy[invariant];
    if (tally.quiet || tally.printed >= 30)
        return;
    ++tally.printed;
    std::printf("FAIL %s%d: %s (case %s, seed %u, step %d)\n", invariant ? "I-FP" : "invariant ", invariant, what,
                currentCase, currentSeed, currentStep);
}

// One fight: the facts with their own arrays, the rule's and the layer's memories
struct Fight
{
    FP::Facts f;
    std::array<SR::Unit, SR::UNITS_MAX> units{};
    std::array<bool, SR::UNITS_MAX> fightsUs{};
    std::size_t unitCount = 0;
    std::array<FP::Area, FP::AREAS_MAX> areas{};
    std::size_t areaCount = 0;
    FP::Memory memory;
    SR::Memory steer;
    float facing = 0.0f;
    bool wall = false;  // a wall the ground stops at (generated fights)
    SR::Point wallA{};
    SR::Point wallB{};
};

SR::Unit Creature(std::uint64_t id, float x, float y, float aggro)
{
    SR::Unit unit;
    unit.id = id;
    unit.x = x;
    unit.y = y;
    unit.homeX = x;
    unit.homeY = y;
    unit.aggroReach = aggro;
    unit.allowedSpeed = 7.0f;
    unit.closesTo = 2.0f;
    return unit;
}

void Put(Fight& w, SR::Unit const& unit, bool ours)
{
    w.fightsUs[w.unitCount] = ours;
    w.units[w.unitCount++] = unit;
}

SR::Unit& UnitOf(Fight& w, std::uint64_t id)
{
    for (std::size_t u = 0; u < w.unitCount; ++u)
        if (w.units[u].id == id)
            return w.units[u];
    return w.units[0];
}

void PutArea(Fight& w, float x, float y, float radius, float damage)
{
    FP::Area& area = w.areas[w.areaCount++];
    area.x = x;
    area.y = y;
    area.radius = radius;
    area.damagePerSecond = damage;
}

// A fight on a flat floor: the bot at (x, y) on foot, its target (unit 1) at the origin fighting it, standing
Fight Base(FP::Role role, float reach, float x, float y)
{
    Fight w;
    w.f.nowMs = 1000;
    w.f.inFight = true;
    w.f.x = x;
    w.f.y = y;
    w.f.speed = 7.0f;
    w.f.health = 10000.0f;
    w.f.role = role;
    w.f.targetId = 1;
    w.f.reach = reach;
    SR::Unit target = Creature(1, 0.0f, 0.0f, 10.0f);
    target.state = SR::UnitState::FightsBot;
    target.allowedSpeed = 0.0f;
    Put(w, target, true);
    return w;
}

struct StepOut
{
    FP::Result r;
    std::array<SR::Entry, SR::LIST_MAX> entries{};
    SR::Output out;
};

// VP2: whether the bot stands in the keep-out of an area the rule reads, by more than the slack a path may cut
bool InArea(Fight const& w)
{
    bool in = false;
    for (std::size_t a = 0; w.f.allowDanger && a < w.areaCount; ++a)
        in = in || std::hypot(w.f.x - w.areas[a].x, w.f.y - w.areas[a].y) <
                       w.areas[a].radius + FP::DANGER_MARGIN_YARDS - FP::WAY_SLACK_YARDS;
    return in;
}

constexpr float WALL_GAP_YARDS = 0.3f;

// The ground from the bot: a flat floor, which a wall stops WALL_GAP_YARDS short of it
SR::GroundAnswer GroundOf(Fight const& w, float angle, float yards)
{
    SR::Point const from{w.f.x, w.f.y};
    SR::Point const way{std::cos(angle), std::sin(angle)};
    float reached = yards;
    if (w.wall)
    {
        SR::Point const side = SR::Sub(w.wallB, w.wallA);
        SR::Point const to = SR::Sub(w.wallA, from);
        float const cross = way.x * side.y - way.y * side.x;
        if (std::fabs(cross) > 1.0e-6f)
        {
            float const t = (to.x * side.y - to.y * side.x) / cross;
            float const u = (to.x * way.y - to.y * way.x) / cross;
            if (t >= 0.0f && u >= 0.0f && u <= 1.0f)
                reached = std::min(reached, std::max(0.0f, t - WALL_GAP_YARDS));
        }
    }
    SR::GroundAnswer answer;
    answer.status = SR::Ground::Floor;
    answer.reached = reached;
    answer.endX = from.x + way.x * reached;
    answer.endY = from.y + way.y * reached;
    return answer;
}

// One step (0.2 s): the facts -> the rule's entries -> Decide -> the bot moves along the order; a unit that targets
// the bot closes on it at its allowed speed
void Step(Fight& w, StepOut& s, bool move = true)
{
    w.f.units = w.units.data();
    w.f.unitCount = w.unitCount;
    w.f.fightsUs = w.fightsUs.data();
    w.f.areas = w.areas.data();
    w.f.areaCount = w.areaCount;
    s.r = FP::Entries(w.f, w.memory, s.entries.data(), s.entries.size());
    w.memory = s.r.memory;
    s.out = SR::Output{};
    if (s.r.why == FP::Why::Entries && s.r.count)
    {
        SR::Input in;
        in.bot.x = w.f.x;
        in.bot.y = w.f.y;
        in.bot.facing = w.facing;
        in.bot.speed = w.f.speed;
        in.bot.petYards = w.f.petYards;
        in.units = w.units.data();
        in.unitCount = w.unitCount;
        in.entries = s.entries.data();
        in.entryCount = s.r.count;
        in.defaultRank = RankValue(Rank::DefaultKeepOut);
        in.memory = w.steer;
        in.nowMs = w.f.nowMs;
        s.out = SR::Decide(in, [&w](float angle, float yards) { return GroundOf(w, angle, yards); });
        w.steer = s.out.memory;
        if (move && s.out.decision.move == SR::Move::Go)
        {
            w.f.x += std::cos(s.out.decision.angle) * w.f.speed * SR::STEP_SECONDS;
            w.f.y += std::sin(s.out.decision.angle) * w.f.speed * SR::STEP_SECONDS;
            w.facing = s.out.decision.angle;
        }
    }
    if (!move)
        return;
    for (std::size_t u = 0; u < w.unitCount; ++u)
    {
        SR::Unit& unit = w.units[u];
        float const dx = w.f.x - unit.x;
        float const dy = w.f.y - unit.y;
        float const yards = std::sqrt(dx * dx + dy * dy);
        if (!unit.targetsBot || unit.allowedSpeed <= 0.0f || yards <= unit.closesTo)
            continue;
        float const go = std::min(yards - unit.closesTo, unit.allowedSpeed * SR::STEP_SECONDS);
        unit.x += dx / yards * go;
        unit.y += dy / yards * go;
        unit.moving = true;
        unit.moveAngle = std::atan2(dy, dx);
    }
    w.f.nowMs += 200;
}

float Yards(Fight const& w, float x, float y) { return std::hypot(w.f.x - x, w.f.y - y); }

SR::Unit const* UnitIn(Fight const& w, std::uint64_t id)
{
    for (std::size_t u = 0; id && u < w.unitCount; ++u)
        if (w.units[u].id == id)
            return &w.units[u];
    return nullptr;
}
float ToUnit(Fight& w, std::uint64_t id) { return Yards(w, UnitOf(w, id).x, UnitOf(w, id).y); }

int Find(StepOut const& s, Rank rank, SR::Kind kind)
{
    for (std::size_t i = 0; i < s.r.count; ++i)
        if (s.entries[i].rank == RankValue(rank) && s.entries[i].kind == kind)
            return static_cast<int>(i);
    return -1;
}

int FindUnit(StepOut const& s, std::uint64_t id, SR::Kind kind)
{
    for (std::size_t i = 0; i < s.r.count; ++i)
        if (s.entries[i].unitId == id && s.entries[i].kind == kind && s.entries[i].anchor == SR::Anchor::Unit)
            return static_cast<int>(i);
    return -1;
}

// I-FP2's own measure, finer than the rule's samples: whether a point of the reach disc lies outside every keep-out
// the entries leave above FightReach (FightDanger's rows, and each layer default not dropped or ranked below it). The
// rule's own samples are real points of the disc and are tried first; then a grid of at most 80 by 80 points
bool ReachOpen(Fight const& w, StepOut const& s)
{
    SR::Unit const* const target = UnitIn(w, w.f.targetId);
    if (!target)
        return true;
    auto const open = [&w, &s](SR::Point at)
    {
        for (std::size_t i = 0; i < s.r.count; ++i)
        {
            SR::Entry const& e = s.entries[i];
            if (e.kind == SR::Kind::FartherThan && e.rank < RankValue(Rank::FightReach) &&
                e.anchor == SR::Anchor::Point && std::hypot(at.x - e.x, at.y - e.y) < e.range)
                return false;
        }
        for (std::size_t u = 0; u < w.unitCount; ++u)
        {
            SR::Point centre;
            float radius = 0.0f;
            if (!SR::KeepOutOf(w.units[u], w.f.petYards, centre, radius))
                continue;
            int const drop = FindUnit(s, w.units[u].id, SR::Kind::DefaultDrop);
            int const low = FindUnit(s, w.units[u].id, SR::Kind::DefaultRank);
            if (drop >= 0 || (low >= 0 && s.entries[low].rank > RankValue(Rank::FightReach)))
                continue;
            if (std::hypot(at.x - centre.x, at.y - centre.y) < radius)
                return false;
        }
        return true;
    };
    float const reach = w.f.reach;
    std::array<SR::Point, FP::REACH_SAMPLES> samples;
    FP::ReachSamples(SR::Point{target->x, target->y}, reach, samples);
    for (SR::Point const& at : samples)
        if (open(at))
            return true;
    float const grid = std::max(0.25f, reach / 40.0f);
    for (float gx = -reach; gx <= reach; gx += grid)
        for (float gy = -reach; gy <= reach; gy += grid)
            if (gx * gx + gy * gy <= reach * reach && open(SR::Point{target->x + gx, target->y + gy}))
                return true;
    return false;
}

// FP5: the rank table in the design's order, the wake between the hold and the default
void Ranks()
{
    currentCase = "ranks";
    constexpr std::array<Rank, 21> order{Rank::TestKeepOut, Rank::TestHoldStill, Rank::FightDanger,    Rank::Breath,
                                         Rank::Untouchable, Rank::FightHold,     Rank::DefaultKeepOut, Rank::FlightHome,
                                         Rank::FlightReach, Rank::FlightTrail,   Rank::Recover,        Rank::FightShift,
                                         Rank::StandHide,   Rank::FightReach,    Rank::FightKeepLow,   Rank::FightPlace,
                                         Rank::FightBack,   Rank::StandNear,     Rank::TestBand,       Rank::TestPlace,
                                         Rank::Walk};
    bool inOrder = true;
    for (std::size_t i = 0; i < order.size(); ++i)
        inOrder = inOrder && RankValue(order[i]) == i;
    Check(0, inOrder && RankValue(Rank::Count) == order.size(),
          "the ranks are FP5's with FightShift (AU11), the stand's two (VP14a), Breath (WM11b) and Untouchable (BE3), "
          "in its order");
    Check(0, RankValue(Rank::Count) <= SR::RANKS_MAX && SR::RANKS_MAX == 24, "RANKS_MAX is 24 and holds them");
    Check(0,
          Steering::WAKE_RANK == Rank::DefaultKeepOut && RankValue(Rank::FightHold) < RankValue(Steering::WAKE_RANK) &&
              RankValue(Rank::FightReach) > RankValue(Steering::WAKE_RANK),
          "FightDanger and FightHold wake the AI when broken; the goals below the default wake nothing");
}

// I-FP1: with Fight the only source, a movement that is not the layer's has the bot until it ended (a follow or chase
// 5 s, a stop 1 s); with another source active everything is as today; the far approach is a path (FP4)
void ForeignMoves()
{
    currentCase = "foreign";
    StepOut s;
    auto const why = [&s](Fight w)
    {
        Step(w, s, false);
        return s.r.why;
    };
    Fight const base = Base(FP::Role::Melee, 5.0f, 3.0f, 0.0f);
    Check(1, why(base) == FP::Why::Entries && s.r.count > 0, "a melee bot in reach gets entries");
    Fight w = base;
    w.f.foreignMoves = true;
    w.f.foreignMs = 8000;
    Check(1, why(w) == FP::Why::ForeignMove && s.r.count == 0, "a foreign move to a point has the bot until it ends");
    w.f.foreignEnds = false;
    w.f.foreignMs = FP::ENDLESS_MOVE_MS - 1;
    Check(1, why(w) == FP::Why::ForeignMove, "a foreign chase has the bot for 5 s");
    w.f.foreignMs = FP::ENDLESS_MOVE_MS;
    Check(1, why(w) == FP::Why::Entries, "a foreign chase has it no longer than 5 s");
    w = base;
    w.f.sinceForeignStopMs = FP::FOREIGN_STOP_MS - 1;
    Check(1, why(w) == FP::Why::ForeignStop && s.r.count == 0, "a foreign stop has the bot for 1 s");
    w.f.sinceForeignStopMs = FP::FOREIGN_STOP_MS;
    Check(1, why(w) == FP::Why::Entries, "a foreign stop has it no longer than 1 s");
    w = base;
    w.f.foreignMoves = true;
    w.f.otherSource = true;
    Check(1, why(w) == FP::Why::Entries, "with another source active the foreign move is as today");
    currentCase = "path";
    w = base;
    UnitOf(w, 1).x = 45.0f;
    Check(1, why(w) == FP::Why::Path && s.r.count == 0, "beyond 40 yd the approach is a path");
    w = base;
    w.f.targetInSight = false;
    Check(1, why(w) == FP::Why::Path, "out of sight, in range too, the approach is a path");
    w = base;
    w.f.heightOutOfReach = true;
    Check(1, why(w) == FP::Why::Path, "higher or lower than the reach, the approach is a path");
    w = base;
    w.f.straightHasNoFloor = true;
    Check(1, why(w) == FP::Why::Path, "a straight line with no floor makes the approach a path");
    w = base;
    w.f.targetId = 9;
    Check(1, why(w) == FP::Why::Path, "a target not in the near picture is a path");
    w = base;
    w.f.cannotOrder = true;
    Check(1, why(w) == FP::Why::CannotOrder && s.r.count == 0, "where the layer cannot order, Fight orders nothing");
    // CF13f: FP4's path is Fight's own order; another code's move or stop has the bot before it too
    currentCase = "foreign-path";
    w = base;
    UnitOf(w, 1).x = 45.0f;
    w.f.foreignMoves = true;
    w.f.foreignMs = 200;
    Check(1, why(w) == FP::Why::ForeignMove, "far away, a foreign move to a point has the bot, no path over it");
    w = base;
    w.f.targetInSight = false;
    w.f.sinceForeignStopMs = 0;
    Check(1, why(w) == FP::Why::ForeignStop, "behind a wall, a foreign stop has the bot, no path over it");
    w = base;
    w.f.heightOutOfReach = true;
    w.f.foreignMoves = true;
    w.f.foreignEnds = false;
    w.f.foreignMs = FP::ENDLESS_MOVE_MS - 1;
    Check(1, why(w) == FP::Why::ForeignMove, "above the bot, a foreign chase has it for 5 s");
    w.f.foreignMs = FP::ENDLESS_MOVE_MS;
    Check(1, why(w) == FP::Why::Path, "and the path follows it");
    w = base;
    w.f.cannotOrder = true;
    w.f.foreignMoves = true;
    Check(1, why(w) == FP::Why::ForeignMove, "where the layer cannot order, a foreign move has the bot too");
    w.f.otherSource = true;
    Check(1, why(w) == FP::Why::CannotOrder, "with another source active it is as today");
}

// I-FP2: three creatures not in the fight whose keep-outs close the target's reach region together, none alone; a
// creature fighting the group with its home on the way, which keeps no keep-out (AT60 rule 1). The nearest is lifted,
// the bot reaches the target and passes none of the others' keep-outs
void KeepLow()
{
    currentCase = "keep-low";
    Fight w = Base(FP::Role::Melee, 5.0f, -15.0f, 0.0f);
    for (int k = 0; k < 3; ++k)
    {
        float const angle = static_cast<float>(k) * 2.0943951f;
        Put(w, Creature(10 + k, 7.0f * std::cos(angle), 7.0f * std::sin(angle), 5.0f), false);
    }
    SR::Unit other = Creature(20, -9.0f, 0.5f, 6.0f);
    other.state = SR::UnitState::FightsOther;
    Put(w, other, true);
    StepOut s;
    Step(w, s, false);
    Check(0, s.r.lifted == 1 && FindUnit(s, 11, SR::Kind::DefaultRank) >= 0, "the nearest keep-out alone is lifted");
    Check(0, FindUnit(s, 20, SR::Kind::DefaultDrop) < 0 && FindUnit(s, 20, SR::Kind::DefaultRank) < 0,
          "a creature fighting the group has no default, so no row names it");
    Check(2, ReachOpen(w, s), "the entries above FightReach leave a part of the reach region");
    bool passes = true;
    bool reached = false;
    for (int step = 0; step < 60 && !reached; ++step)
    {
        Step(w, s);
        reached = ToUnit(w, 1) <= w.f.reach;
        for (std::uint64_t id : {10, 12})
            passes = passes && ToUnit(w, id) >= 5.0f + SR::AGGRO_MARGIN_YARDS - 0.5f;
        if (!reached)
            Check(2, ReachOpen(w, s), "the entries above FightReach leave a part of the reach region");
    }
    Check(2, reached, "the target was reached");
    Check(0, passes, "the bot passed the keep-outs it need not wake");
}

// I-FP3: a cast holds the bot out of reach (a ranged bot whose target stepped away) and against its place (melee),
// until FightDanger breaks it
void CastHolds()
{
    currentCase = "cast-holds";
    Fight w = Base(FP::Role::Ranged, 30.0f, 33.0f, 0.0f);
    w.f.casting = true;
    StepOut s;
    bool stands = true;
    for (int step = 0; step < 10; ++step)
    {
        Step(w, s);
        stands = stands && s.out.decision.move == SR::Move::Stand && Find(s, Rank::FightHold, SR::Kind::Within) >= 0;
    }
    Check(3, stands, "a ranged bot out of reach stands through its cast");
    w.f.casting = false;
    Step(w, s);
    Check(0, s.out.decision.move == SR::Move::Go, "after the cast it goes into reach");
    w = Base(FP::Role::Melee, 5.0f, 0.0f, 3.0f);
    w.f.placeWanted = true;
    w.f.casting = true;
    stands = true;
    for (int step = 0; step < 10; ++step)
    {
        Step(w, s);
        stands = stands && s.out.decision.move == SR::Move::Stand && Find(s, Rank::FightPlace, SR::Kind::Within) >= 0;
    }
    Check(3, stands, "a melee bot beside the target stands through its cast though its place pulls");
    w.f.casting = false;
    w.f.sinceMoveRefusedMs = 100;
    Step(w, s);
    Check(3, s.out.decision.move == SR::Move::Stand, "a row refused for moving holds a bot in reach 0.5 s");
    w.f.sinceMoveRefusedMs = FP::REFUSED_HOLD_MS;
    Step(w, s);
    Check(0, s.out.decision.move == SR::Move::Go, "after 0.5 s the place pulls again");
    w = Base(FP::Role::Melee, 5.0f, 0.0f, 3.0f);
    w.f.casting = true;
    w.f.health = 500.0f;
    PutArea(w, 0.0f, 3.0f, 3.0f, 100.0f);
    Step(w, s);
    Check(3, s.out.decision.move == SR::Move::Go && Find(s, Rank::FightDanger, SR::Kind::FartherThan) == 0,
          "FightDanger breaks the cast's hold");
}

// I-FP4: Fight's entries end with the target, the fight, death, a flight and "stay"
void Ends()
{
    currentCase = "ends";
    Fight base = Base(FP::Role::Melee, 5.0f, 0.0f, 3.0f);
    base.f.placeWanted = true;
    PutArea(base, 0.0f, 3.0f, 2.0f, 10.0f);
    StepOut s;
    Fight w = base;
    Step(w, s, false);
    Check(4, s.r.count >= 3 && w.memory.targetId == 1, "a fight with a target has its rows");
    for (int end = 0; end < 4; ++end)
    {
        Fight e = w;
        e.f.inFight = end != 0;
        e.f.dead = end == 1;
        e.f.flees = end == 2;
        e.f.stays = end == 3;
        Step(e, s, false);
        Check(4, s.r.why == FP::Why::Ended && s.r.count == 0 && e.memory.targetId == 0,
              "the fight's end, death, a flight and stay end every entry");
    }
    Put(w, Creature(2, 4.0f, 4.0f, 10.0f), true);
    UnitOf(w, 2).state = SR::UnitState::FightsBot;
    w.f.targetId = 2;
    Step(w, s, false);
    bool old = false;
    for (std::size_t i = 0; i < s.r.count; ++i)
        old = old || s.entries[i].unitId == 1;
    Check(4, !old && w.memory.targetId == 2 && FindUnit(s, 2, SR::Kind::Within) >= 0,
          "a new target: no entry outlives the old one");
    w.f.targetId = 0;
    Step(w, s, false);
    Check(4,
          Find(s, Rank::FightReach, SR::Kind::Within) < 0 && Find(s, Rank::FightPlace, SR::Kind::Within) < 0 &&
              Find(s, Rank::FightDanger, SR::Kind::FartherThan) == 0,
          "with no target the target's rows end; the danger stays for the fight");
}

// I-FP5: in reach with nothing broken the bot stands; a lower row that pulls (a healer's FightBack) moves it only
// inside its reach of the patient
void InReachStands()
{
    currentCase = "in-reach";
    Fight w = Base(FP::Role::Ranged, 30.0f, 20.0f, 0.0f);
    w.f.enemyId = 1;
    w.f.enemyReach = 5.0f;
    UnitOf(w, 1).targetsBot = true;
    UnitOf(w, 1).allowedSpeed = 7.0f;
    StepOut s;
    bool stands = true;
    for (int step = 0; step < 10; ++step)
    {
        Step(w, s);
        stands = stands && s.out.decision.move == SR::Move::Stand && Find(s, Rank::FightReach, SR::Kind::Within) >= 0;
    }
    Check(5, stands, "a ranged bot in reach stands, its reach row on");
    w = Base(FP::Role::Healer, 30.0f, 25.0f, 0.0f);
    UnitOf(w, 1).side = SR::Side::Ally;
    SR::Unit enemy = Creature(2, 21.0f, 0.0f, 10.0f);
    enemy.state = SR::UnitState::FightsBot;
    enemy.targetsBot = true;
    enemy.allowedSpeed = 0.0f;
    Put(w, enemy, true);
    w.f.enemyId = 2;
    w.f.enemyMoves = false;
    w.f.enemyHoldEnds = true;
    w.f.enemyReach = 5.0f;
    bool inReach = true;
    bool backs = false;
    for (int step = 0; step < 30; ++step)
    {
        Step(w, s);
        backs = backs || (Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0 && s.out.decision.move == SR::Move::Go);
        inReach = inReach && ToUnit(w, 1) <= w.f.reach + 0.05f;
    }
    Check(5, backs && inReach, "a healer backs from a held enemy only inside its reach of the patient");
}

// I-FP6: a bot in an area steps out to a place outside it and outside the area beside it; the whole reach region
// covered (CF.107): it stays while it would live 10 s there, else it steps out; a ranged bot by the same rule
void Areas()
{
    currentCase = "step-out";
    Fight w = Base(FP::Role::Melee, 5.0f, 3.0f, 0.0f);
    w.f.health = 1000.0f;
    PutArea(w, 3.0f, 0.0f, 3.0f, 50.0f);
    PutArea(w, 3.0f, 8.0f, 3.0f, 50.0f);
    StepOut s;
    bool clear = true;
    for (int step = 0; step < 20; ++step)
    {
        Step(w, s);
        clear = clear && Yards(w, 3.0f, 8.0f) >= 3.0f;
    }
    Check(6, clear && Yards(w, 3.0f, 0.0f) >= 4.5f - 0.05f && Yards(w, 3.0f, 8.0f) >= 4.5f - 0.05f,
          "the step out ends outside the area and the one beside it");
    Check(0, !s.r.covered && ToUnit(w, 1) <= w.f.reach, "with a free part of the region it ends in reach");
    currentCase = "covered";
    for (FP::Role role : {FP::Role::Melee, FP::Role::Ranged})
    {
        bool const melee = role == FP::Role::Melee;
        float const reach = melee ? 5.0f : 30.0f;
        float const radius = reach + 2.0f;
        Fight c = Base(role, reach, reach + 3.0f, 0.0f);
        c.f.health = 5000.0f;
        PutArea(c, 0.0f, 0.0f, radius, 100.0f);
        for (int step = 0; step < 20; ++step)
            Step(c, s);
        Check(0,
              s.r.covered && s.r.stays && s.r.liveSeconds >= FP::LIVE_SECONDS && ToUnit(c, 1) <= reach &&
                  Find(s, Rank::FightKeepLow, SR::Kind::FartherThan) == 0,
              "areas covering the region: a bot that lives 10 s there stays in reach, the rows below the reach");
        c = Base(role, reach, melee ? 2.0f : 20.0f, 0.0f);
        c.f.health = 500.0f;
        PutArea(c, 0.0f, 0.0f, radius, 100.0f);
        bool out = false;
        for (int step = 0; step < 60 && !out; ++step)
        {
            Step(c, s);
            out = ToUnit(c, 1) >= radius + FP::DANGER_MARGIN_YARDS - 0.05f;
        }
        Check(0, out && s.r.covered && !s.r.stays, "areas covering the region: a bot that would die steps out");
    }
}

bool Near(float a, float b) { return std::fabs(a - b) <= 1.0e-3f * std::max(1.0f, std::fabs(b)); }

// FP6's areas (CF.116, FightAreaRules.h): the merge, when a search is due, the damage per second, Fight's gate; I-FP6
// with two areas through the merge; an area of unknown damage that covers the reach region
void AreaRules()
{
    namespace FA = FightAreaRules;
    currentCase = "area-merge";
    SR::Point const origin{0.0f, 0.0f};
    std::array<FA::Hit, 10> ten{};
    for (std::size_t h = 0; h < ten.size(); ++h)
        ten[h] = FA::Hit{4.0f + 2.0f * static_cast<float>(9 - h), 0.0f, 2.0f, 10.0f};
    std::array<FP::Area, FP::AREAS_MAX> out{};
    std::size_t n = FA::Merge(origin, ten.data(), ten.size(), 30.0f, out.data());
    bool nearest = n == FP::AREAS_MAX;
    for (std::size_t k = 0; nearest && k < n; ++k)
        nearest = Near(out[k].x, 4.0f + 2.0f * static_cast<float>(k));
    Check(0, nearest, "of 10 hits the 8 with the nearest edges are kept, nearest first");
    std::array<FA::Hit, 2> odd{{{5.0f, 0.0f, 0.0f, 10.0f}, {5.0f, 0.0f, 40.0f, 10.0f}}};
    Check(0, FA::Merge(origin, odd.data(), odd.size(), 30.0f, out.data()) == 0,
          "a radius of 0 and one above the cap are left out");
    std::array<FA::Hit, 2> twice{{{5.0f, 0.0f, 3.0f, 10.0f}, {5.05f, 0.0f, 3.0f, 40.0f}}};
    n = FA::Merge(origin, twice.data(), twice.size(), 30.0f, out.data());
    Check(0, n == 1 && Near(out[0].damagePerSecond, 40.0f), "the same area twice is one, the higher damage kept");

    currentCase = "area-search";
    Check(0, !FA::SearchDue(FA::SEARCH_MS - 1, true, true, true), "at most one search a second");
    Check(0, FA::SearchDue(FA::SEARCH_MS, true, false, false), "health lost makes a search due");
    Check(0, FA::SearchDue(FA::SEARCH_MS, false, true, false), "a ground aura on the bot makes a search due");
    Check(0, FA::SearchDue(FA::SEARCH_MS, false, false, true),
          "an area the last search found keeps searching after "
          "the harm ended");
    Check(0, !FA::SearchDue(5 * FA::SEARCH_MS, false, false, false), "an unharmed bot does not search");

    currentCase = "area-damage";
    Check(0, Near(FA::PeriodicDps(12.0f, 2000), 6.0f), "12 every 2000 ms is 6 a second");
    Check(0, Near(FA::StrikeDps(1000.0f, 2000), 500.0f), "a strike of 1000 every 2 s is 500 a second");
    Check(0, Near(FA::PercentDps(5.0f, 10000.0f, 1000), 500.0f), "5 % of 10000 every 1000 ms is 500 a second");
    Check(0, Near(FA::PeriodicDps(0.0f, 2000), FA::UNKNOWN_DPS) && Near(FA::StrikeDps(100.0f, 0), FA::UNKNOWN_DPS),
          "no amount or no period is unknown damage");

    currentCase = "area-gate";
    Check(0, FA::FightRuns(false, false, false, 1), "an area in the facts runs Fight's rule");
    Check(0, !FA::FightRuns(false, false, false, 0), "no cast, hold, latch or area: no rule");
    Check(0, FA::FightRuns(true, false, false, 0), "a cast runs Fight's rule");

    // I-FP6: the bot stands in one area with a second ahead, between it and its target; the step out ends outside the
    // first and never enters the second
    currentCase = "two-areas";
    Fight w = Base(FP::Role::Melee, 5.0f, -20.0f, 0.0f);
    w.f.health = 1000.0f;
    std::array<FA::Hit, 2> two{{{-23.0f, 0.0f, 5.0f, 50.0f}, {-13.0f, 0.0f, 5.0f, 50.0f}}};
    w.areaCount = FA::Merge(SR::Point{w.f.x, w.f.y}, two.data(), two.size(), 30.0f, w.areas.data());
    StepOut s;
    bool clear = true;
    for (int step = 0; step < 20; ++step)
    {
        Step(w, s);
        clear = clear && Yards(w, -13.0f, 0.0f) >= 5.0f;
    }
    Check(6, clear && Yards(w, -23.0f, 0.0f) >= 5.0f + FP::DANGER_MARGIN_YARDS - 0.05f,
          "the step out of an area ends outside it and never enters the second one the search found");

    currentCase = "unknown-damage";
    Fight c = Base(FP::Role::Melee, 5.0f, 2.0f, 0.0f);
    c.f.health = 5000.0f;
    PutArea(c, 0.0f, 0.0f, 7.0f, FA::PeriodicDps(0.0f, 2000));
    Step(c, s, false);
    Check(0, s.r.covered && !s.r.stays, "an area of unknown damage covering the reach region is never stayed in");
}

// FightPlace (FP5): two failed tries on a target that keeps turning end the row for 10 s; reaching the place ends the
// tries
void PlaceTries()
{
    currentCase = "place-tries";
    Fight w = Base(FP::Role::Melee, 5.0f, 0.0f, 3.0f);
    w.f.placeWanted = true;
    StepOut s;
    Step(w, s, false);
    Check(0, Find(s, Rank::FightPlace, SR::Kind::Within) >= 0 && w.memory.trying, "a try starts");
    UnitOf(w, 1).facing = 3.1415927f;
    Step(w, s, false);
    Check(0, Find(s, Rank::FightPlace, SR::Kind::Within) >= 0 && w.memory.failed == 1, "one turn fails one try");
    UnitOf(w, 1).facing = 0.0f;
    Step(w, s, false);
    Check(0, Find(s, Rank::FightPlace, SR::Kind::Within) < 0 && w.memory.resting, "two failed tries end the row");
    w.f.nowMs += FP::PLACE_REST_MS - 1;
    Step(w, s, false);
    Check(0, Find(s, Rank::FightPlace, SR::Kind::Within) < 0, "for 10 s");
    w.f.nowMs += 1;
    w.f.x = -3.75f;
    w.f.y = 0.0f;
    Step(w, s, false);
    Check(0, Find(s, Rank::FightPlace, SR::Kind::Within) >= 0 && !w.memory.trying && w.memory.failed == 0,
          "then it is on again, and a bot in its place ends the tries");
    // CF13g: a bot in the target's middle is not in its place, whatever the target's facing (a disc that touched the
    // centre let a bot from the front stop there and end every try)
    w = Base(FP::Role::Melee, 5.0f, 0.0f, 3.0f);
    w.f.placeWanted = true;
    w.f.x = -0.3f;
    w.f.y = 0.0f;
    Step(w, s, false);
    Check(0, w.memory.trying, "a bot in the target's middle is not in its place");
    for (int step = 0; step < 30; ++step)
        Step(w, s);
    Check(0, ToUnit(w, 1) >= 0.5f * w.f.reach - FP::PLACE_SLACK_YARDS && w.f.x < 0.0f,
          "the bot goes behind, half the reach or more from the target");
    w = Base(FP::Role::Tank, 5.0f, 3.0f, 0.0f);
    w.f.placeWanted = true;
    w.f.groupAngle = 0.0f;
    for (int step = 0; step < 30; ++step)
        Step(w, s);
    Check(0, w.f.x < -0.5f && ToUnit(w, 1) <= w.f.reach, "a tank goes to the side away from its group");
}

// VP16: a melee bot leaves the place behind its target alone while its healer sees it and would lose it there; the
// reach stays. The healer's sight here: a wall along x = `wall`, or none
void PlaceHealer()
{
    currentCase = "place-healer";
    struct Asks
    {
        Fight& w;
        bool place;
        bool bot;
        int& rays;
        bool SeesPlace(SR::Point at) const
        {
            ++rays;
            Check(0, at.x < UnitOf(w, 1).x - 1.0f, "the place asked for lies behind the target");
            return place;
        }
        bool SeesBot() const
        {
            ++rays;
            return bot;
        }
    };
    Fight w = Base(FP::Role::Melee, 5.0f, 3.0f, 0.0f);
    StepOut s;
    int rays = 0;
    auto const loses = [&](FP::HealerLook& look, bool place, bool bot)
    { return FP::PlaceLosesHealer(w.f, UnitOf(w, 1), look, Asks{w, place, bot, rays}); };
    FP::HealerLook look;
    Check(0, loses(look, false, true), "the healer would lose the bot there: the place is left alone");
    w.f.placeWanted = false;  // the caller's part (KeepFight)
    Step(w, s, false);
    Check(0, Find(s, Rank::FightPlace, SR::Kind::Within) < 0 && Find(s, Rank::FightReach, SR::Kind::Within) >= 0,
          "without the place the reach stays");
    look = FP::HealerLook{};
    Check(0, !loses(look, true, true), "it would see it there: the bot goes");
    look = FP::HealerLook{};
    Check(0, !loses(look, false, false), "it does not see the bot now either: the bot goes");
    // Ten steps of 200 ms: a look every 500 ms at most, two rays a look
    look = FP::HealerLook{};
    rays = 0;
    for (int step = 0; step < 10; ++step, w.f.nowMs += 200)
        Check(0, loses(look, false, true), "the answer holds between two looks");
    Check(0, rays <= 8, "the healer's sight is asked every half second");
    // In the place nothing is asked and nothing drives the bot out
    rays = 0;
    w.f.x = -3.75f;
    w.f.y = 0.0f;
    look = FP::HealerLook{};
    Check(0, !loses(look, false, true) && !rays, "a bot in its place stays without a look");
    w = Base(FP::Role::Tank, 5.0f, 3.0f, 0.0f);
    Check(0, !loses(look, false, true) && !rays, "a tank's place knows no healer");
}

// I-FP14 (VP17): behind cover the fight neither walks the bot back into sight nor stops it there; danger, its own cast
// and the keep-out of an enemy's reach stay
void Hidden()
{
    currentCase = "hidden";
    StepOut s;
    auto const rows = [&s](Rank rank, SR::Kind kind) { return Find(s, rank, kind) >= 0; };
    Fight w = Base(FP::Role::Ranged, 28.0f, 20.0f, 0.0f);
    w.f.targetInSight = false;
    Step(w, s, false);
    Check(14, s.r.why == FP::Why::Path, "out of sight the approach is a path ...");
    w.f.standHolds = true;
    w.f.sinceMoveRefusedMs = 0;
    Step(w, s, false);
    Check(14, s.r.why == FP::Why::Entries && !rows(Rank::FightReach, SR::Kind::Within), "... but not behind cover");
    w.f.targetInSight = true;
    Step(w, s, false);
    Check(14, !rows(Rank::FightReach, SR::Kind::Within), "nor the reach while the target is still in sight");
    Check(14, !rows(Rank::FightHold, SR::Kind::Within), "a refused cast holds no bot on its way behind cover");
    w.f.casting = true;
    w.areas[0] = FP::Area{20.0f, 0.0f, 4.0f, 500.0f};
    w.areaCount = 1;
    Step(w, s, false);
    Check(14, rows(Rank::FightHold, SR::Kind::Within) && rows(Rank::FightDanger, SR::Kind::FartherThan),
          "its own cast and a harmful area count as ever");
    w = Base(FP::Role::Melee, 5.0f, 3.0f, 0.0f);
    w.f.placeWanted = true;
    w.f.standHolds = true;
    Step(w, s, false);
    Check(14, !rows(Rank::FightPlace, SR::Kind::Within), "no place behind the target");
    // A target the near picture has lost
    w = Base(FP::Role::Healer, 38.0f, 20.0f, 0.0f);
    w.f.targetId = 77;
    w.f.standHolds = true;
    w.f.sinceMoveRefusedMs = 0;
    Step(w, s, false);
    Check(14, s.r.why == FP::Why::Entries && !s.r.inReach && !s.r.count, "without its target it has no rows");
    // An enemy that casts at arm's length: its reach is kept out of, a longer step under way ends
    w = Base(FP::Role::Ranged, 28.0f, 3.0f, 0.0f);
    w.f.enemyId = 1;
    w.f.enemyReach = 5.0f;
    w.f.enemyCasts = true;
    w.f.standHolds = true;
    w.memory.targetId = 1;
    w.memory.back = FP::BackStep{1, 12.0f, 900, false, 0};
    Step(w, s, false);
    int const back = Find(s, Rank::FightBack, SR::Kind::FartherThan);
    Check(14, back >= 0 && s.entries[back].range < 7.0f && w.memory.back.yards <= 0.0f && w.memory.back.ended,
          "a back step ends, the keep-out of the enemy's reach stays");
    // A held enemy that is after the bot: a hide begins no step back, a step out for a control does (VP18b)
    for (bool const yields : {false, true})
    {
        w = Base(FP::Role::Healer, 30.0f, 4.0f, 0.0f);
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        w.f.enemyMoves = false;
        w.f.enemyHoldEnds = true;
        w.f.hardFight = w.f.enemyIsPlayers = true;
        UnitOf(w, 1).targetsBot = true;
        w.f.standHolds = true;
        w.f.standYields = yields;
        Step(w, s, false);
        Check(14, (w.memory.back.yards > 0.0f) == yields && !rows(Rank::FightReach, SR::Kind::Within),
              "a step back is seen on a step out alone, the reach on neither");
    }
}

// CF.114: a point move of other code that has the bot ends the place row and its tries; the row comes back only when
// the caller's grant sets allowPlace again
void PlaceYields()
{
    currentCase = "place-yield";
    float const flank = 0.6f * FP::PI;  // where an encounter's flank mover puts melee: 108 degrees, half the reach
    Fight w = Base(FP::Role::Melee, 5.0f, 2.5f * std::cos(flank), 2.5f * std::sin(flank));
    w.f.placeWanted = true;
    StepOut s;
    Step(w, s, false);
    Check(1, Find(s, Rank::FightPlace, SR::Kind::Within) >= 0 && w.memory.trying,
          "the place row pulls the bot off the flank");
    Fight const on = w;
    w.f.foreignMoves = true;
    Step(w, s, false);
    Check(1, s.r.why == FP::Why::ForeignMove && s.r.placeYields && !w.memory.trying && w.memory.failed == 0,
          "a point move of other code ends the place row and its tries");
    w.f.foreignMoves = false;
    w.f.allowPlace = !s.r.placeYields;  // the caller's part (KeepFight)
    float const x = w.f.x;
    float const y = w.f.y;
    bool none = true;
    for (int step = 0; step < 10; ++step)
    {
        Step(w, s);
        none = none && Find(s, Rank::FightPlace, SR::Kind::Within) < 0;
    }
    Check(1, none && std::hypot(w.f.x - x, w.f.y - y) < 0.5f, "the bot stays where other code put it");
    w.f.allowPlace = true;  // set behind's grant (the bot came into the front half)
    Step(w, s, false);
    Check(1, Find(s, Rank::FightPlace, SR::Kind::Within) >= 0 && w.memory.trying && w.memory.failed == 0,
          "the grant switches the row on with a fresh try");
    Fight chase = on;
    chase.f.foreignMoves = true;
    chase.f.foreignEnds = false;
    chase.f.foreignMs = FP::ENDLESS_MOVE_MS - 1;
    Step(chase, s, false);
    Check(1, s.r.why == FP::Why::ForeignMove && !s.r.placeYields && chase.memory.trying,
          "a foreign chase does not end the place row");
    Fight stop = on;
    stop.f.sinceForeignStopMs = 0;
    Step(stop, s, false);
    Check(1, s.r.why == FP::Why::ForeignStop && !s.r.placeYields && stop.memory.trying,
          "a foreign stop does not end the place row");
    Fight other = on;
    other.f.foreignMoves = true;
    other.f.otherSource = true;
    Step(other, s, false);
    Check(1, !s.r.placeYields && other.memory.trying, "another active source does not end the place row");
    Fight off = on;
    off.f.foreignMoves = true;
    off.f.allowPlace = false;
    Step(off, s, false);
    Check(1, !s.r.placeYields, "a row that is off has nothing to yield");
}

// FightBack gains only from an enemy a step pays from (AU60c) or one after another unit
void BackGains()
{
    currentCase = "back-gains";
    StepOut s;
    for (int kind = 0; kind < 5; ++kind)
    {
        Fight w = Base(FP::Role::Ranged, 30.0f, 4.0f, 0.0f);
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        SR::Unit& enemy = UnitOf(w, 1);
        enemy.targetsBot = kind != 3;
        enemy.allowedSpeed = kind == 1 || kind == 4 ? 4.0f : kind == 2 ? 0.0f : 7.0f;
        w.f.enemyMoves = kind != 2;
        w.f.enemySpeed = kind == 1 || kind == 4 ? 4.0f : 7.0f;
        w.f.hardFight = kind == 1;
        Step(w, s, false);
        bool const on = Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0;
        Check(0, on == (kind != 0 && kind != 4),
              "no back from an equal chaser or a slowed one that does not pay; back from a held, busy or, in a hard "
              "fight, slowed one");
    }
}

// AX19 (AX.3): a creature far from its home gets the step too. AX20: the old slow runs out before the walk and the
// next cast are over, a bolt of the bot's in flight counts until it lands, 2 s long
void BackSlows()
{
    currentCase = "back-slows";
    StepOut s;
    auto const steps = [&](float home, float slowSeconds)
    {
        Fight w = Base(FP::Role::Ranged, 30.0f, 4.0f, 0.0f);
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        SR::Unit& enemy = UnitOf(w, 1);
        enemy.targetsBot = true;
        enemy.allowedSpeed = 4.0f;
        enemy.homeX = enemy.x + (enemy.x > w.f.x ? home : -home);
        w.f.enemySpeed = 4.0f;
        w.f.nextCastSeconds = 1.7f;
        w.f.slowLeftSeconds = slowSeconds;
        w.f.hardFight = true;
        Step(w, s, false);
        return Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0;
    };
    Check(10, steps(40.0f, FP::NO_END_SECONDS), "a creature 40 yd from its home gets a back step");
    Check(10, !steps(0.0f, 3.3f), "a slow that ends before the walk and the cast gives no step");
    FP::SlowFlight const bolt{1, 116, 5000, 3300, 0};
    Check(10, steps(0.0f, FP::SlowLeftSeconds(3.3f, bolt, 1, 3300, 0)), "with a slow in flight it gives one");
    Check(10, !steps(0.0f, FP::SlowLeftSeconds(3.3f, bolt, 2, 3300, 0)), "... not for another enemy's");
    Check(10, !steps(0.0f, FP::SlowLeftSeconds(1.3f, bolt, 1, 1300, FP::SLOW_FLIGHT_MS)), "none 2 s after a miss");
    Check(10, FP::SlowLeftSeconds(4.5f, bolt, 1, 4500, 800) == 4.5f, "once it landed the aura counts");
}

// AU60a: FightBack gains also while its enemy casts (a caster that casts stands, F7) or while a row of the bot's table
// needs a distance it does not have; an equal chaser that does neither still gets none, a place role none at all
void BackCounts()
{
    currentCase = "back-counts";
    struct Row
    {
        FP::Role role;
        bool casts;
        bool distance;
        bool on;
        char const* what;
    };
    constexpr std::array<Row, 8> ROWS{{
        {FP::Role::Ranged, true, false, true, "a ranged bot backs from an equal chaser that casts"},
        {FP::Role::Ranged, false, true, true, "a ranged bot backs from an equal chaser while a row needs distance"},
        {FP::Role::Ranged, true, true, true,
         "a ranged bot backs from an equal chaser that casts, a row needing distance"},
        {FP::Role::Ranged, false, false, false,
         "no back from an equal chaser that does not cast, no row needing distance"},
        {FP::Role::Healer, true, false, true, "a healer backs from an equal attacker that casts"},
        {FP::Role::Healer, false, false, false, "a healer gets no back from an equal attacker that does not cast"},
        {FP::Role::Melee, true, true, false, "a melee bot gets no back row"},
        {FP::Role::Tank, true, true, false, "a tank gets no back row"},
    }};
    StepOut s;
    for (Row const& row : ROWS)
    {
        bool const ranged = row.role == FP::Role::Ranged || row.role == FP::Role::Healer;
        Fight w = Base(row.role, ranged ? 30.0f : 5.0f, 4.0f, 0.0f);
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        w.f.enemyCasts = row.casts;
        w.f.needsDistance = row.distance;
        SR::Unit& enemy = UnitOf(w, 1);
        enemy.targetsBot = true;
        enemy.allowedSpeed = w.f.speed;
        Step(w, s, false);
        Check(8, (Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0) == row.on, row.what);
    }
}

// VP14a: the only place that sees the target lies in the reach of an enemy that is not after the bot. The bot at (20,
// 0) sees it, no longer 1 yd lower; the enemy stands 3 yd above. One step back leaves the sight and the path leads in
// again; then the bot stays for BACK_BLIND_MS
void BackBlind()
{
    currentCase = "back-blind";
    // The sight is asked at every step, or as seldom as the layer asks it: then the row is kept before the loss shows
    for (int const every : {1, 3})
        for (FP::Role const role : {FP::Role::Healer, FP::Role::Ranged})
        {
            Fight w = Base(role, 30.0f, 20.0f, 0.0f);
            Put(w, Creature(2, 20.0f, 3.0f, 0.0f), true);
            w.f.enemyId = 2;
            w.f.enemyReach = 5.0f;
            int left = 0;  // how often it left the sight
            StepOut s;
            for (int step = 0; step < 58; ++step, w.f.nowMs += 200)
            {
                if (step % every == 0)
                    w.f.targetInSight = w.f.y > -1.0f;
                Step(w, s, false);
                int const row = Find(s, Rank::FightBack, SR::Kind::FartherThan);
                if (s.r.why == FP::Why::Path)
                    w.f.y = 0.0f;
                else if (row >= 0 && 3.0f - w.f.y < s.entries[row].range)
                {
                    left += w.f.y > -1.0f;
                    w.f.y = -3.5f;  // out of the reach within one order
                }
            }
            Check(8, left == 2, "a step back out of sight is taken again once the row has rested, and not before");
            w.f.y = 0.0f;
            w.f.targetInSight = true;
            w.f.enemyId = 1;
            Step(w, s, false);
            Check(8, Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0, "another enemy is stepped back from");
        }
}

template <std::size_t N>
std::uint64_t EnemyOf(FP::Role role, std::array<FP::Attacker, N> const& near, std::uint64_t last = 0,
                      std::uint64_t stepFrom = 0)
{
    FP::BackPick pick;
    pick.role = role;
    pick.selected = 1;
    pick.last = last;
    pick.stepFrom = stepFrom;
    for (FP::Attacker const& unit : near)
        pick.Offer(unit);
    return pick.Enemy();
}

// I-FP12 (VP4): the enemy a ranged bot steps back from: the nearest melee attacker that is after it, else its target
void BackPicks()
{
    currentCase = "back-picks";
    using FP::Role;
    using FP::Style;
    using Pair = std::array<FP::Attacker, 2>;
    // The target (1) far off and after another unit, the other one (2) at the bot
    FP::Attacker const target{1, 25.0f, 5.0f, false, Style::Melee};
    auto const second = [&](float yards, bool afterBot, Style style, std::uint64_t last = 0, std::uint64_t step = 0)
    { return EnemyOf(Role::Ranged, Pair{{target, {2, yards, 5.0f, afterBot, style}}}, last, step); };
    Check(12, second(4.0f, true, Style::Melee) == 2, "a ranged bot backs from the melee attacker, not from its target");
    Check(12, second(4.0f, false, Style::Melee) == 1, "not from an enemy that a tank or a pet holds");
    Check(12, second(4.0f, true, Style::Range) == 1, "not from a caster that is after it");
    Check(12, second(4.0f, true, Style::Close) == 2 && second(12.0f, true, Style::Close) == 1,
          "from one that fights either way only where it fights in melee");
    Check(12, second(12.0f, true, Style::Close, 2) == 2, "... and it stays named while it comes back from a step");
    Check(12, second(FP::CHASER_YARDS + 1.0f, true, Style::Melee, 2) == 1, "an attacker far off is not named");

    // Several: the nearest; the step under way keeps its enemy while that is after the bot
    using Three = std::array<FP::Attacker, 3>;
    Three three{{target, {2, 5.0f, 5.0f, true, Style::Melee}, {3, 3.0f, 5.0f, true, Style::Melee}}};
    Check(12, EnemyOf(Role::Ranged, three) == 3, "from the nearest of two");
    Check(12, EnemyOf(Role::Ranged, three, 2, 2) == 2 && EnemyOf(Role::Healer, three, 2, 2) == 2,
          "a step under way goes on from its own enemy");
    three[1].afterBot = false;
    Check(12, EnemyOf(Role::Ranged, three, 2, 2) == 3, "... until that one is after somebody else");

    // The target in reach, an attacker that is not: the target's reach comes first
    Three const reach{{{1, 4.0f, 5.0f, false, Style::Range}, {2, 15.0f, 5.0f, true, Style::Melee}, {}}};
    Check(12, EnemyOf(Role::Ranged, reach) == 1, "the target in reach goes before an attacker that is not");
    std::array<FP::Attacker, 1> const alone{{target}};
    Check(12, EnemyOf(Role::Ranged, alone) == 1, "with no attacker, from the target");
    for (int order = 0; order < 6; ++order)
    {
        Three mixed{{target, {2, 5.0f, 5.0f, true, Style::Melee}, {3, 3.0f, 5.0f, true, Style::Melee}}};
        std::swap(mixed[0], mixed[static_cast<std::size_t>(order % 3)]);
        std::swap(mixed[1], mixed[static_cast<std::size_t>(1 + order / 3)]);
        Check(12, EnemyOf(Role::Ranged, mixed) == 3, "the order the units come in does not count");
    }
}

// I-FP12 (VP4): a leap away from the target against a chaser that is another enemy
void Leaps()
{
    currentCase = "leaps";
    // The bot at 5 yd from its target, both enemies at it: 20 yd away leaves both and keeps the target
    Check(12, FP::LeapServes(20.0f, 5.0f, 5.0f, 25.0f, 28.0f), "a leap that leaves the chaser and keeps the target");
    Check(12, !FP::LeapServes(20.0f, 5.0f, 25.0f, 45.0f, 28.0f), "none that takes the bot out of its own reach");
    Check(12, !FP::LeapServes(4.0f, 5.0f, 5.0f, 9.0f, 28.0f), "none that ends in the chaser's reach");
    Check(12, FP::LeapServes(20.0f, 5.0f, 35.0f, 33.0f, 28.0f) && !FP::LeapServes(20.0f, 5.0f, 35.0f, 40.0f, 28.0f),
          "from beyond its own reach none that leads farther off");
}

// VP28: the runner turns a corner; the chaser sees it there `lag` later, and at once without a lag
void ChaseLate()
{
    currentCase = "chase-late";
    Check(0,
          FP::ChaseLagMs(300.0f, 0.0f) == 450 && FP::ChaseLagMs(300.0f, 50.0f) == 300 &&
              FP::ChaseLagMs(300.0f, 100.0f) == 150 && !FP::ChaseLagMs(0.0f, 1.0f),
          "the lag by skill");
    for (std::uint32_t const lag : {0u, 150u, 300u, 450u, 900u})
    {
        FP::ChaseView view;
        auto const runner = [](std::uint32_t ms)
        {
            float const yards = 0.007f * static_cast<float>(ms);
            SR::Unit unit;
            unit.id = 7;
            unit.moving = true;
            unit.x = std::min(yards, 14.0f);
            unit.y = std::max(0.0f, yards - 14.0f);
            unit.moveAngle = yards < 14.0f ? 0.0f : 1.57f;
            return unit;
        };
        bool late = true, begins = true, twice = true, heading = true;
        for (std::uint32_t ms = 0; ms <= 6000; ms += 200)
        {
            SR::Unit const seen = FP::SeenLate(view, runner(ms), 1000 + ms, lag);
            SR::Unit const again = FP::SeenLate(view, runner(ms), 1000 + ms, lag);
            SR::Unit const was = runner(ms > lag ? ms - lag : 0);
            // Between two samples the older one's way holds, so a step round the corner is left out
            heading = heading && (std::fabs(static_cast<float>(ms) - static_cast<float>(lag) - 2000.0f) <= 200.0f ||
                                  seen.moveAngle == was.moveAngle);
            late = late && std::hypot(seen.x - was.x, seen.y - was.y) < 0.01f;
            begins = begins && (ms || (seen.x == 0.0f && seen.y == 0.0f));
            twice = twice && again.x == seen.x && again.y == seen.y;
        }
        Check(0, late && begins && twice, "an enemy is seen where it was a lag ago");
        Check(0, heading, "and on the way it had then");
        SR::Unit other = runner(0);
        other.id = 8;
        other.x = 50.0f;
        Check(0, FP::SeenLate(view, other, 7100, lag).x == 50.0f, "another enemy is seen where it is at first");
        Check(0, FP::SeenLate(view, runner(0), 90000, lag).x == 0.0f, "the first enemy is new again after another");
        Check(0, FP::SeenLate(view, runner(1000), 99000, lag).x == 7.0f, "an old chase of the same enemy is forgotten");
    }
    // Steps as close as they may come still hold the longest lag, and the clock may wrap on the way
    FP::ChaseView dense;
    SR::Unit runs;
    runs.id = 7;
    float seenAt = 0.0f;
    for (std::uint32_t step = 0; step < 60; ++step)
    {
        runs.x = static_cast<float>(step);
        seenAt = FP::SeenLate(dense, runs, 0u - 3000u + step * 100, 1500).x;
    }
    Check(0, std::fabs(seenAt - 44.0f) < 0.01f, "the samples span the longest lag, across the clock's wrap");
    // The nearer to the reach the less late: a runner out of reach never looks caught, and nothing jumps
    float last = 0.0f;
    for (float yards = 5.0f; yards <= 30.0f; yards += 0.1f)
    {
        FP::ChaseView view;
        SR::Unit unit;
        unit.id = 7;
        unit.moving = true;
        unit.x = yards - 3.15f;
        FP::SeenLate(view, unit, 1000, 450);
        unit.x = yards;
        unit.moveAngle = 1.0f;
        SR::Unit const seen = FP::ChasedAt(view, unit, {0.0f, 0.0f}, 5.0f, 1450, 450);
        Check(0, seen.x >= 5.0f && (yards < 5.05f || seen.x > 5.0f), "a runner out of reach is not seen in it");
        Check(0, yards < 5.05f || std::fabs(seen.x - last) < 0.2f, "the seen place does not jump");
        Check(0, yards < 11.1f || std::fabs(seen.x - unit.x + 3.15f) < 0.01f, "farther off the lag is whole");
        Check(0, seen.moveAngle == (yards < 7.99f ? 1.0f : 0.0f) || std::fabs(yards - 8.0f) < 0.05f,
              "its way is the true one near the reach");
        last = seen.x;
    }
    // Only the reach and the place behind the target are marked
    Fight w = Base(FP::Role::Melee, 5.0f, 12.0f, 0.0f);
    w.f.allowReach = w.f.allowPlace = w.f.placeWanted = true;
    StepOut s;
    Step(w, s, false);
    std::size_t marked = 0;
    for (std::size_t i = 0; i < s.r.count; ++i)
    {
        SR::Entry const& entry = s.entries[i];
        marked += entry.late;
        Check(0, !entry.late || entry.kind == SR::Kind::Within, "no keep-out is late");
    }
    Check(0, marked == 2, "the reach and the place are late");
}

// I-FP13 (VP4): a fight with an enemy player that can hurt the bot is hard, whatever is judged; and both rules at once:
// the slowed player that chases the bot while it fights another one
void HardFights()
{
    currentCase = "hard-fights";
    Check(13, FP::HardFight(false, 1.0f, true), "a fight with a player is hard with no judgement");
    Check(13, !FP::HardFight(false, 0.1f, false), "a forecast of a fight that is not judged counts for nothing");
    Check(13, FP::HardFight(true, 0.4f, false) && !FP::HardFight(true, 0.6f, false),
          "a judged fight is hard by its forecast, as before");
    Check(13, FP::PlayerCanHurt(true, true, 80, 71), "a player the bot perceives can hurt it");
    Check(13, !FP::PlayerCanHurt(false, true, 80, 71), "one it does not perceive makes no fight hard");
    Check(13, !FP::PlayerCanHurt(true, false, 80, 71) && !FP::PlayerCanHurt(true, true, 71, 71),
          "nor one that may not attack it, nor one of a grey level");

    // The case: a player slowed by half at the bot, between it and its target; the step stays in the bot's own reach
    StepOut s;
    for (int kind = 0; kind < 3; ++kind)
    {
        bool const player = kind > 0;
        bool const room = kind < 2;
        float const x = room ? 15.0f : 24.0f;
        Fight w = Base(FP::Role::Ranged, 40.0f, x, 0.0f);
        Put(w, Creature(2, x - 3.5f, 0.0f, 0.0f), true);
        SR::Unit& chaser = UnitOf(w, 2);
        chaser.targetsBot = true;
        chaser.allowedSpeed = 4.0f;
        w.f.enemyId = EnemyOf(FP::Role::Ranged, std::array<FP::Attacker, 2>{{{1, x, 5.0f, true, FP::Style::Range},
                                                                             {2, 3.5f, 5.0f, true, FP::Style::Melee}}});
        w.f.enemyReach = 5.0f;
        w.f.enemySpeed = 4.0f;
        w.f.enemyFreeSpeed = 8.0f;
        w.f.hardFight = FP::HardFight(false, 1.0f, player);
        w.f.enemyIsPlayers = player;
        Step(w, s, false);
        int const at = Find(s, Rank::FightBack, SR::Kind::FartherThan);
        Check(13, player && room ? at >= 0 && std::fabs(s.entries[at].range - 12.5f) < 0.01f : at < 0,
              "a long step from a slowed player; none from a creature slowed as much, nor out of its own reach");
        Check(12, !player || !room || (at >= 0 && s.entries[at].unitId == 2), "the step leads away from the chaser");
    }
}

// CF13g: the place and back facts from today's conditions (FP5), a veto switching a row off (FP2), and the rows an
// action latched ending with the selected target, their anchor and reach with them (I-FP4)
void PlaceBackFacts()
{
    currentCase = "place-back-facts";
    using FP::Role;
    Check(0, FP::PlaceWanted(Role::Melee, true, true, false, false),
          "a melee bot goes behind a standing target in reach that is after somebody else");
    Check(0,
          !FP::PlaceWanted(Role::Melee, true, true, true, false) &&
              !FP::PlaceWanted(Role::Melee, false, true, false, false) &&
              !FP::PlaceWanted(Role::Melee, true, false, false, false),
          "not behind a target after the bot, a moving one or one out of melee range");
    Check(0, FP::PlaceWanted(Role::Tank, true, true, true, true), "a tank turns its target away from the group");
    Check(
        0,
        !FP::PlaceWanted(Role::Tank, true, true, true, false) && !FP::PlaceWanted(Role::Tank, true, true, false, true),
        "not with no group to turn it from, nor a target after somebody else");
    Check(0,
          !FP::PlaceWanted(Role::Ranged, true, true, false, true) &&
              !FP::PlaceWanted(Role::Healer, true, true, false, true),
          "no place for ranged bots and healers");

    // The bot at 4 yd from its target (1), attackers at 8 (2) and 4 (3), a unit nearer that is after nobody (4)
    std::array<FP::Attacker, 4> near{{{1, 4.0f, 5.0f, false, FP::Style::Melee},
                                      {2, 8.0f, 5.0f, true, FP::Style::Range},
                                      {3, 4.0f, 5.0f, true, FP::Style::Range},
                                      {4, 2.0f, 5.0f, false, FP::Style::Melee}}};
    Check(0, EnemyOf(Role::Ranged, near) == 1, "a ranged bot keeps out of its target's reach");
    Check(0, EnemyOf(Role::Healer, near) == 3, "a healer out of its nearest attacker's");
    near[1].afterBot = false;
    near[2].afterBot = false;
    Check(0, EnemyOf(Role::Healer, near) == 1, "a healer no unit attacks keeps out of its target's");
    Check(0, EnemyOf(Role::Melee, near) == 0 && EnemyOf(Role::Tank, near) == 0, "the place roles have no back");

    StepOut s;
    Fight place = Base(Role::Melee, 5.0f, 0.0f, 3.0f);
    place.f.placeWanted = true;
    Fight vetoed = place;
    Step(place, s, false);
    bool const placeOn = Find(s, Rank::FightPlace, SR::Kind::Within) >= 0;
    vetoed.f.allowPlace = false;
    Step(vetoed, s, false);
    Check(0, placeOn && Find(s, Rank::FightPlace, SR::Kind::Within) < 0, "a veto switches the place row off");
    Fight back = Base(Role::Ranged, 30.0f, 4.0f, 0.0f);
    back.f.enemyId = 1;
    back.f.enemyReach = 5.0f;
    Fight backVetoed = back;
    Step(back, s, false);
    bool const backOn = Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0;
    backVetoed.f.allowBack = false;
    Step(backVetoed, s, false);
    Check(0, backOn && Find(s, Rank::FightBack, SR::Kind::FartherThan) < 0, "a veto switches the back row off");

    // Steering::FightRow's bits: reach, place, back
    constexpr std::uint8_t REACH = 1u << 1;
    constexpr std::uint8_t PLACE = 1u << 2;
    constexpr std::uint8_t BACK = 1u << 3;
    FP::Latch latch;
    FP::Allow(latch, REACH, 1, 1, 5.5f);
    FP::Allow(latch, PLACE, 1, 1, 0.0f);
    FP::Allow(latch, BACK, 1, 0, 0.0f);
    Check(4, latch.rows == (REACH | PLACE | BACK) && latch.anchor == 1 && latch.reach == 5.5f,
          "the rows an action switches on keep the anchor and reach named for the target");
    FP::Select(latch, 1);
    Check(4, latch.rows == (REACH | PLACE | BACK), "the same selection keeps them");
    FP::Select(latch, 2);
    Check(4, latch.rows == 0 && latch.anchor == 0 && latch.reach == 0.0f && latch.target == 2,
          "a new selection ends them, their anchor and reach with them");
    FP::Allow(latch, BACK, 2, 0, 0.0f);
    Check(4, latch.rows == BACK && latch.anchor == 0, "a row of the new target names no old anchor");
    // extra-reach-ends (CF.120): the walk-in's reach and anchor end with the extra role's node, the row stays on
    FP::Latch walked;
    FP::Allow(walked, REACH, 1, 7, 5.0f, true);
    bool const melee = walked.melee;
    FP::Allow(walked, PLACE, 1, 0, 0.0f);
    Check(0, melee && walked.melee, "a melee grant names a melee reach; a row with no reach keeps it");
    FP::RoleReach(walked);
    Check(4,
          walked.rows == (REACH | PLACE) && walked.anchor == 0 && walked.reach == 0.0f && !walked.melee &&
              walked.target == 1,
          "an extra role's reach ends with its node: anchor and reach the role's, the row kept");
    place.f.allowPlace = (latch.rows & PLACE) != 0;
    Step(place, s, false);
    Check(4, Find(s, Rank::FightPlace, SR::Kind::Within) < 0, "no place row outlives its target");
}

// AU13 (I-FP7): one step's interval of reach grants, in turn, as an off-healer makes them: the heal reach on a patient
// and the melee reach on the target, into the one latch
struct ReachGrant
{
    std::uint64_t anchor;
    float reach;
    bool melee;
};

// Whether every grant the action reports is served by the step after the interval (its anchor and reach, by
// Steering's FightAnchor) or taken by a later grant of its own kind; a refused grant orders its own path
bool IntervalServed(FP::Latch& latch, std::uint64_t selected, ReachGrant const* grants, std::size_t count)
{
    constexpr std::uint8_t REACH = 1u << 1;
    std::array<bool, 4> reported{};
    for (std::size_t i = 0; i < count; ++i)
        reported[i] = FP::Allow(latch, REACH, selected, grants[i].anchor, grants[i].reach, grants[i].melee);
    std::uint64_t const served = latch.rows && latch.anchor ? latch.anchor : selected;
    for (std::size_t i = 0; i < count; ++i)
    {
        if (!reported[i])
            continue;
        bool ownKindLater = false;
        for (std::size_t j = i + 1; j < count; ++j)
            ownKindLater = ownKindLater || (reported[j] && grants[j].melee == grants[i].melee);
        bool const stepServes =
            served == grants[i].anchor && latch.reach == grants[i].reach && latch.melee == grants[i].melee;
        if (!stepServes && !ownKindLater)
            return false;
    }
    return true;
}

void ReachKinds()
{
    currentCase = "reach-kinds";
    constexpr std::uint8_t PLACE = 1u << 2;
    constexpr std::uint64_t TARGET = 1;
    constexpr std::uint64_t PATIENT = 9;
    ReachGrant const melee{TARGET, 5.0f, true};
    ReachGrant const heal{PATIENT, 38.5f, false};

    FP::Latch meleeOnly;
    std::array<ReachGrant, 2> const swings{melee, ReachGrant{TARGET, 5.5f, true}};
    Check(7, IntervalServed(meleeOnly, TARGET, swings.data(), swings.size()) && meleeOnly.reach == 5.5f,
          "a melee bot's grants on its target are served as before");
    FP::Latch healOnly;
    std::array<ReachGrant, 2> const patients{heal, ReachGrant{8, 38.5f, false}};
    Check(7, IntervalServed(healOnly, TARGET, patients.data(), patients.size()) && healOnly.anchor == 8,
          "a healer's grants on two patients are served as before, the last one by the step");

    FP::Latch healFirst;
    std::array<ReachGrant, 2> const healThenMelee{heal, melee};
    Check(7, IntervalServed(healFirst, TARGET, healThenMelee.data(), healThenMelee.size()),
          "heal then melee reach: each grant reported is served");
    Check(7, healFirst.anchor == PATIENT && !healFirst.melee,
          "a melee grant on another reach's anchor leaves the latch to it and orders its own path");
    FP::Latch meleeFirst;
    std::array<ReachGrant, 2> const meleeThenHeal{melee, heal};
    Check(7, IntervalServed(meleeFirst, TARGET, meleeThenHeal.data(), meleeThenHeal.size()),
          "melee then heal reach: each grant reported is served");
    Check(7, meleeFirst.anchor == TARGET && meleeFirst.melee, "so does a heal grant on the melee reach's");

    FP::Latch inTurn;
    bool served = true;
    for (int interval = 0; interval < 4; ++interval)
    {
        std::array<ReachGrant, 1> const one{interval % 2 ? melee : heal};
        served = served && IntervalServed(inTurn, TARGET, one.data(), one.size());
    }
    Check(7, served, "heal and melee reach in turn, a step between: every grant reported is served");

    FP::Latch ended;
    std::array<ReachGrant, 1> const healOne{heal};
    std::array<ReachGrant, 1> const meleeOne{melee};
    IntervalServed(ended, TARGET, healOne.data(), healOne.size());
    FP::RoleReach(ended);
    bool const afterNode = IntervalServed(ended, TARGET, meleeOne.data(), meleeOne.size());
    Check(7, afterNode && ended.anchor == TARGET && ended.melee,
          "after the heal node's reach ended, the melee grant takes the latch");
    FP::Latch reselected;
    IntervalServed(reselected, TARGET, healOne.data(), healOne.size());
    std::array<ReachGrant, 1> const newTarget{ReachGrant{2, 5.0f, true}};
    Check(7, IntervalServed(reselected, 2, newTarget.data(), newTarget.size()) && reselected.anchor == 2,
          "a new selection ends the heal reach; the melee grant on it takes the latch");

    FP::Latch placed;
    FP::Allow(placed, PLACE, TARGET, PATIENT, 38.5f);
    bool const refused = !FP::Allow(placed, 1u << 1, TARGET, TARGET, 5.0f, true);
    Check(7, refused && placed.rows == PLACE && placed.anchor == PATIENT,
          "a refused grant switches no row on and keeps the latched anchor");
}

// CF.122: walk first. A melee reach row on, beyond it, under Fight's order: the gate refuses the casts a move breaks;
// in reach, under no order, or for a spell or heal reach: not. A bot that steps without casting 3 s and gains under
// 0.5 yd gets its casts back until a gain or a new anchor or reach; a step a cast holds runs no clock
void WalkFirst()
{
    currentCase = "walk-first";
    StepOut s;
    auto const walker = [](float x)
    {
        Fight w = Base(FP::Role::Melee, 5.0f, x, 0.0f);
        w.f.reachMelee = true;
        return w;
    };
    // One step that does not move the bot, 0.2 s on
    auto const stand = [&s](Fight& w)
    {
        Step(w, s, false);
        w.f.nowMs += 200;
    };
    Fight w = walker(12.0f);
    stand(w);
    Check(0, s.r.why == FP::Why::Entries && s.r.walkFirst, "beyond a melee reach under Fight's order: walk first");
    w = walker(3.0f);
    stand(w);
    Check(0, s.r.why == FP::Why::Entries && !s.r.walkFirst, "in reach: no walk first");
    w = walker(12.0f);
    w.f.allowReach = false;
    stand(w);
    Check(0, !s.r.walkFirst, "with the reach row off: no walk first");
    w = walker(12.0f);
    w.f.flees = true;
    stand(w);
    Check(0, !s.r.walkFirst, "a flight: no walk first");
    w = walker(12.0f);
    w.f.stays = true;
    stand(w);
    Check(0, !s.r.walkFirst, "stay: no walk first");
    w = walker(12.0f);
    w.f.foreignMoves = true;
    stand(w);
    Check(0, s.r.why == FP::Why::ForeignMove && !s.r.walkFirst, "a foreign move: no walk first");
    w = walker(12.0f);
    w.f.targetInSight = false;
    stand(w);
    Check(0, s.r.why == FP::Why::Path && !s.r.walkFirst, "a path: no walk first");
    w = walker(12.0f);
    w.f.cannotOrder = true;
    stand(w);
    Check(0, s.r.why == FP::Why::CannotOrder && !s.r.walkFirst, "the layer cannot order: no walk first");
    bool walks = true;
    w = walker(12.0f);
    for (int step = 0; step < 40 && ToUnit(w, 1) > w.f.reach; ++step)
    {
        Step(w, s);
        walks = walks && (s.r.inReach || s.r.walkFirst);
    }
    Step(w, s);
    Check(0, walks && s.r.inReach && !s.r.walkFirst, "a walk that gains stays first until in reach, then ends");

    currentCase = "walk-first-spell";
    w = Base(FP::Role::Ranged, 30.0f, 35.0f, 0.0f);
    stand(w);
    Check(0, s.r.why == FP::Why::Entries && !s.r.inReach && !s.r.walkFirst, "beyond a spell reach: no walk first");
    w = Base(FP::Role::Healer, 20.0f, 25.0f, 0.0f);
    stand(w);
    Check(0, s.r.why == FP::Why::Entries && !s.r.inReach && !s.r.walkFirst, "beyond a heal reach: no walk first");

    currentCase = "walk-first-ends";
    w = walker(12.0f);
    int gaveUp = 0;
    bool firstWhileYoung = true;
    for (int step = 0; step < 20; ++step)
    {
        stand(w);
        gaveUp += s.r.walkGaveUp ? 1 : 0;
        if (step < 14)
            firstWhileYoung = firstWhileYoung && s.r.walkFirst;
    }
    Check(0, firstWhileYoung && !s.r.walkFirst && gaveUp == 1,
          "no 0.5 yd gain in 3 s of uncast steps ends walk first, once");
    Check(0, FP::WalkGivenUp(w.memory, 1, 5.0f) && FP::WalkGivenUp(w.memory, 1, 5.3f),
          "the grant finds the walk ended for the same anchor and reach");
    Check(0, !FP::WalkGivenUp(w.memory, 2, 5.0f) && !FP::WalkGivenUp(w.memory, 1, 6.0f),
          "a new anchor or reach finds no ended walk");
    stand(w);
    Check(0, !s.r.walkFirst && !s.r.walkGaveUp, "still off at a later step without gain");
    w.f.x -= 1.0f;
    stand(w);
    Check(0, s.r.walkFirst, "a gain gives walk first back");
    for (int step = 0; step < 20; ++step)
        stand(w);
    bool const offAgain = !s.r.walkFirst;
    w.f.reach = 6.0f;
    stand(w);
    Check(0, offAgain && s.r.walkFirst, "a new reach gives walk first back");
    for (int step = 0; step < 20; ++step)
        stand(w);
    bool const offThird = !s.r.walkFirst;
    UnitOf(w, 1).id = 2;
    w.f.targetId = 2;
    stand(w);
    Check(0, offThird && s.r.walkFirst, "a new anchor gives walk first back");

    currentCase = "walk-first-cast";
    w = walker(12.0f);
    w.f.casting = true;
    for (int step = 0; step < 16; ++step)
        stand(w);
    bool const casts = s.r.walkFirst;
    w.f.casting = false;
    for (int step = 0; step < 5; ++step)
        stand(w);
    Check(0, casts && s.r.walkFirst, "3 s held by a cast and 1 s uncast: still walk first");
}

// The largest picture: UNITS_MAX creatures in the group's fight that have not turned on anyone yet (free, so each
// keeps its default, AT60 rule 1), three areas, a cast, the place. The rows come first; what finds no room is the
// farthest units' drops, counted
Fight FullPicture()
{
    Fight w = Base(FP::Role::Melee, 5.0f, 0.0f, 3.0f);
    w.f.placeWanted = true;
    w.f.casting = true;
    w.unitCount = 0;
    for (std::size_t i = 0; i < SR::UNITS_MAX; ++i)
    {
        float const angle = static_cast<float>(i) * 0.7f;
        float const yards = 2.0f + static_cast<float>(i) * 0.9f;
        Put(w, Creature(1 + i, std::cos(angle) * yards, std::sin(angle) * yards, 8.0f), true);
    }
    UnitOf(w, 1).x = 0.0f;
    UnitOf(w, 1).y = 0.0f;
    for (int a = 0; a < 3; ++a)
        PutArea(w, static_cast<float>(a) * 2.0f, 4.0f, 1.5f, 10.0f);
    return w;
}

void Full()
{
    currentCase = "full";
    Fight w = FullPicture();
    StepOut s;
    Step(w, s, false);
    bool const rows =
        s.r.count == SR::LIST_MAX && s.r.dangerRows == 3 && Find(s, Rank::FightDanger, SR::Kind::FartherThan) == 0 &&
        Find(s, Rank::FightHold, SR::Kind::Within) == 3 && Find(s, Rank::FightReach, SR::Kind::Within) == 4 &&
        Find(s, Rank::FightPlace, SR::Kind::Within) == 5;
    Check(0, rows && s.r.lost == 6, "the rows come first, then 26 drops; 6 are counted lost");
    float farthestKept = 0.0f;
    float nearestLost = 1.0e9f;
    for (std::size_t u = 0; u < w.unitCount; ++u)
    {
        SR::Point centre;
        float radius = 0.0f;
        SR::KeepOutOf(w.units[u], 0.0f, centre, radius);
        float const edge = std::hypot(w.f.x - centre.x, w.f.y - centre.y) - radius;
        if (FindUnit(s, w.units[u].id, SR::Kind::DefaultDrop) >= 0)
            farthestKept = std::max(farthestKept, edge);
        else
            nearestLost = std::min(nearestLost, edge);
    }
    Check(0, farthestKept <= nearestLost, "the drops lost are the farthest");
    SR::List list;
    Check(0, SR::Replace(list, 7, s.entries.data(), s.r.count, 0, 1000), "the entries fit the layer's list");
}

// Part b: generated fights. A small fixed-seed generator (xorshift32), as the steering selftest's: the same fights on
// every run and every compiler
struct Generator
{
    explicit Generator(std::uint32_t seed) : state(seed ? seed : 1u) {}

    std::uint32_t state;

    std::uint32_t Next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }

    float Range(float low, float high) { return low + (high - low) * static_cast<float>(Next() % 10001) / 10000.0f; }
    int Int(int low, int high) { return low + static_cast<int>(Next() % static_cast<std::uint32_t>(high - low + 1)); }
    bool Chance(float share) { return Range(0.0f, 1.0f) < share; }
};

constexpr std::uint32_t SEED = 20261217;
constexpr int FIGHTS = 400;
constexpr int MUTANT_FIGHTS = 120;
constexpr int FIGHT_STEPS = 110;
constexpr int CALM_FROM = 50;  // the episodes start only before this step; then a calm tail with a standing target
constexpr std::size_t PLANNED_AREAS = 3;
constexpr float SLACK_YARDS = 0.1f;
bool tracing = false;  // `fight-place-selftest trace <seed>`: one fight, step by step

void Trace(Fight const& before, Fight const& after, StepOut const& s)
{
    FP::Facts const& f = before.f;
    std::printf(
        "step %3d bot (%6.2f, %6.2f) -> (%6.2f, %6.2f) target %llu why %d count %zu move %d angle %.2f covered %d "
        "stays %d lifted %u%s%s%s%s\n",
        currentStep, f.x, f.y, after.f.x, after.f.y, static_cast<unsigned long long>(f.targetId),
        static_cast<int>(s.r.why), s.r.count, static_cast<int>(s.out.decision.move), s.out.decision.angle, s.r.covered,
        s.r.stays, static_cast<unsigned>(s.r.lifted), f.casting ? " cast" : "", f.foreignMoves ? " foreign" : "",
        f.allowDanger ? "" : " no-danger", f.otherSource ? " other" : "");
    for (std::size_t a = 0; a < before.areaCount; ++a)
        std::printf("    area %zu (%6.2f, %6.2f) r %.2f: bot %.2f -> %.2f\n", a, before.areas[a].x, before.areas[a].y,
                    before.areas[a].radius, std::hypot(f.x - before.areas[a].x, f.y - before.areas[a].y),
                    std::hypot(after.f.x - before.areas[a].x, after.f.y - before.areas[a].y));
    for (std::size_t e = 0; e < s.out.prepared.entryCount; ++e)
    {
        SR::Entry const& entry = s.out.prepared.entries[e];
        std::printf("    entry %zu kind %d rank %u unit %llu at (%.2f, %.2f) range %.2f state %d\n", e,
                    static_cast<int>(entry.kind), static_cast<unsigned>(entry.rank),
                    static_cast<unsigned long long>(entry.unitId), entry.x, entry.y, entry.range,
                    static_cast<int>(s.out.report.entries[e].state));
    }
}

// Whether the decided movement breaks an entry of this rank or a higher one, now or within the horizon
bool Breaks(StepOut const& s, std::uint8_t rank)
{
    for (std::size_t e = 0; e < s.out.prepared.entryCount; ++e)
    {
        SR::EntryState const state = s.out.report.entries[e].state;
        if (s.out.prepared.entries[e].rank <= rank &&
            (state == SR::EntryState::Broken || state == SR::EntryState::BreaksIn))
            return true;
    }
    return false;
}

// What the calm tails show: whether the bot reached its standing target. Informational, not I-FP2: whether the bot
// can walk to a free part is the path's (FP4); the misses are sorted by what was near
struct Calm
{
    long fights = 0;
    long reached = 0;
    long excused = 0;              // no order at the end (a path), or areas over the region the bot cannot bear
    std::array<long, 3> missed{};  // with harmful ground near, with a wall, else
    std::array<std::array<std::uint32_t, 4>, 3> seeds{};  // the first misses of each kind, for `trace`
};

// The episodes of one fight, in steps still to run
struct Episodes
{
    int cast = 0;
    int foreign = 0;
    SR::Point foreignTo{};
    int other = 0;
    int ended = 0;
    int endKind = 0;
    int path = 0;
    int pathKind = 0;
    int cannot = 0;
    std::array<int, 4> veto{};
    float wanderSpeed = 0.0f;
    float wander = 0.0f;
    bool turns = false;
};

// Counts an episode down; true while it runs
bool Runs(int& left)
{
    if (left <= 0)
        return false;
    --left;
    return true;
}

void CheckKite(Fight const& before, FP::Memory const& after, StepOut const& s);

// The invariants at one step: `before` is the fight the rule saw, `after` the fight once the bot and the units moved
void CheckStep(Fight const& before, Fight const& after, StepOut const& s, std::array<int, FP::AREAS_MAX>& inside)
{
    FP::Facts const& f = before.f;
    if (!f.inFight || f.dead || f.flees || f.stays)
    {
        Check(4, s.r.why == FP::Why::Ended && s.r.count == 0 && after.memory.targetId == 0,
              "the fight's end, death, a flight and stay end every entry");
        inside.fill(0);
        return;
    }
    bool named = true;
    for (std::size_t i = 0; i < s.r.count; ++i)
    {
        SR::Entry const& e = s.entries[i];
        if ((e.kind == SR::Kind::Within || e.kind == SR::Kind::FartherThan) && e.anchor != SR::Anchor::Point)
            named = named && e.unitId &&
                    (e.unitId == f.targetId || (e.rank == RankValue(Rank::FightBack) && e.unitId == f.enemyId));
    }
    Check(4, named && after.memory.targetId == f.targetId, "every row names the target of this step");

    SR::Unit const* const target = UnitIn(before, f.targetId);
    float const toTarget = target ? std::hypot(target->x - f.x, target->y - f.y) : 0.0f;
    bool const path = f.targetId && (!target || toTarget > FP::FAR_YARDS || !f.targetInSight || f.heightOutOfReach ||
                                     f.straightHasNoFloor);
    bool const foreign = !f.otherSource && ((f.foreignMoves && (f.foreignEnds || f.foreignMs < FP::ENDLESS_MOVE_MS)) ||
                                            f.sinceForeignStopMs < FP::FOREIGN_STOP_MS);
    // I-FP11 (VP2): a path leaves the bot to its action, except that it leaves a harmful area first
    bool const yields = path && s.r.pathYields;
    if (path && !foreign && !f.cannotOrder)
    {
        Check(11, s.r.pathYields || !InArea(before) || s.r.crosses,
              "on a path, a bot in a harmful area leaves it, unless it crosses");
        bool only = true;
        for (std::size_t i = 0; yields && i < s.r.count; ++i)
            only = only && s.entries[i].rank != RankValue(Rank::FightPlace) &&
                   s.entries[i].rank != RankValue(Rank::FightBack) && s.entries[i].kind != SR::Kind::DefaultRank &&
                   (s.entries[i].kind == SR::Kind::DefaultDrop || s.entries[i].rank != RankValue(Rank::FightReach));
        Check(11, only && (!yields || s.r.dangerRows > 0), "... by the danger rows, with no reach, place or back");
    }
    if (f.cannotOrder || (path && !yields) || foreign)
        Check(1, s.r.count == 0 && s.r.why != FP::Why::Entries,
              "a movement not the layer's, the far approach or no order: Fight gives none");
    else
        Check(0, s.r.why == FP::Why::Entries, "with nothing foreign Fight gives its order");
    if (foreign)
        Check(1, s.r.why == FP::Why::ForeignMove || s.r.why == FP::Why::ForeignStop,
              "a movement not the layer's has the bot, before the far approach's path (CF13f)");
    if (s.r.why != FP::Why::Entries || s.r.crosses)
    {
        inside.fill(0);
        return;
    }

    // I-FP8 (AU60a): FightBack is on exactly while it gains, for a ranged bot or a healer whose row is allowed; a row
    // the list had no room for may be missing
    if (!yields)
    {
        SR::Unit const* const enemy = f.enemyId ? UnitIn(before, f.enemyId) : nullptr;
        bool const placeRole = f.role == FP::Role::Melee || f.role == FP::Role::Tank;
        // I-FP10 (CheckKite) says whether that step is right
        bool const gains =
            enemy && (!enemy->targetsBot || f.enemyCasts || f.needsDistance || after.memory.back.yards > 0.0f);
        // VP14a: it rests after a step from this enemy that led out of the target's sight
        FP::Memory const& m = after.memory;
        bool const blind = m.blindFrom == f.enemyId && f.nowMs - m.blindMs < FP::BACK_BLIND_MS;
        bool const due = target && enemy && !placeRole && f.allowBack && !blind && gains;
        bool on = false;
        for (std::size_t i = 0; i < s.r.count; ++i)
            on = on || (s.entries[i].rank == RankValue(Rank::FightBack) && s.entries[i].kind == SR::Kind::FartherThan &&
                        s.entries[i].unitId == f.enemyId);
        if (on || s.r.lost == 0)
            Check(8, on == due, "FightBack is on exactly while it gains");
        CheckKite(before, after.memory, s);
    }

    bool const reachOn = target && f.allowReach && !yields;
    if (reachOn && s.r.lost == 0 && !(s.r.covered && !s.r.stays))
        Check(2, ReachOpen(before, s), "the entries above FightReach leave a part of the reach region");

    if (f.casting)
        Check(3, s.out.decision.move != SR::Move::Go || Breaks(s, RankValue(Rank::FightDanger)),
              "a cast's hold is broken only by FightDanger or a test row");

    if (reachOn && toTarget <= f.reach)
    {
        bool row = false;
        bool lower = false;
        for (std::size_t i = 0; i < s.r.count; ++i)
        {
            row = row || (s.entries[i].rank == RankValue(Rank::FightReach) && s.entries[i].kind == SR::Kind::Within &&
                          s.entries[i].unitId == f.targetId);
            lower = lower || s.entries[i].rank > RankValue(Rank::FightReach);
        }
        Check(5, row, "in reach, the reach row is on");
        if (!Breaks(s, RankValue(Rank::FightReach) - 1))
        {
            SR::Unit const* const moved = UnitIn(after, f.targetId);
            bool const still = moved && moved->x == target->x && moved->y == target->y && !target->moving;
            float const fromStart = Yards(after, target->x, target->y);
            float const fromEnd = moved ? Yards(after, moved->x, moved->y) : fromStart;
            Check(5, std::min(fromStart, fromEnd) <= f.reach + SLACK_YARDS,
                  "in reach, nothing broken: it stays in reach");
            if (still && !lower)
                Check(5, s.out.decision.move != SR::Move::Go, "in reach, nothing broken, nothing below: it stands");
        }
    }

    // I-FP6: a step from outside every area enters none; a bot in one does not stand there and is out within the time
    // its radius takes (on its way out it may cross the sliver where two areas overlap: the step out ends in neither)
    bool inNone = true;
    for (std::size_t a = 0; a < before.areaCount; ++a)
        inNone = inNone && std::hypot(f.x - before.areas[a].x, f.y - before.areas[a].y) >= before.areas[a].radius;
    for (std::size_t a = 0; a < before.areaCount; ++a)
    {
        FP::Area const& area = before.areas[a];
        bool const applies = f.allowDanger && !s.r.stays && before.areaCount <= FP::DANGER_ROWS_MAX;
        bool const is = Yards(after, area.x, area.y) < area.radius;
        if (!applies)
        {
            inside[a] = 0;
            continue;
        }
        if (inNone)
            Check(6, !is, "a step from outside every harmful area ends in none");
        Check(6, !is || s.out.decision.move == SR::Move::Go, "a bot in a harmful area does not stand in it");
        inside[a] = is ? inside[a] + 1 : 0;
        int const bound =
            static_cast<int>(std::ceil((area.radius + FP::DANGER_MARGIN_YARDS) / (f.speed * SR::STEP_SECONDS))) + 5;
        Check(6, inside[a] <= bound, "a step out of a harmful area ends outside it");
    }
}

// How FightBack's enemy moves from here on (AU60c)
void Pace(Generator& g, FP::Facts& f)
{
    f.enemyMoves = g.Chance(0.6f);
    f.enemyHoldEnds = !f.enemyMoves && g.Chance(0.8f);
    f.enemyFreeSpeed = g.Range(6.0f, 9.0f);
    f.enemySpeed = g.Chance(0.3f) ? f.enemyFreeSpeed : f.enemyFreeSpeed * g.Range(0.1f, 0.7f);
    f.slowLeftSeconds = g.Range(0.0f, 10.0f);
    f.nextCastSeconds = 0.25f * static_cast<float>(g.Int(4, 14));
    f.hardFight = g.Chance(0.5f);
    f.enemyIsPlayers = g.Chance(0.5f);
}

// The episodes of one step before the calm tail
// `back`: FightBack's engine facts (AU60a) drawn from their own stream, so the other episodes of a seed stay as before
void Events(Generator& g, Generator& back, Fight& w, Episodes& e, bool change, int fighters)
{
    FP::Facts& f = w.f;
    if (e.cast == 0 && g.Chance(0.06f))
        e.cast = g.Int(2, 12);
    f.casting = Runs(e.cast);
    if (back.Chance(0.05f))
        f.enemyCasts = !f.enemyCasts;
    if (back.Chance(0.03f))
        f.needsDistance = !f.needsDistance;
    if (back.Chance(0.05f))
        Pace(back, f);
    if (!f.foreignMoves && g.Chance(0.03f))
    {
        f.foreignMoves = true;
        f.foreignEnds = g.Chance(0.5f);
        f.foreignMs = 0;
        e.foreign = f.foreignEnds ? g.Int(2, 15) : g.Int(10, 40);
        float const angle = g.Range(0.0f, SR::TWO_PI);
        float const yards = g.Range(5.0f, 15.0f);
        e.foreignTo = {f.x + std::cos(angle) * yards, f.y + std::sin(angle) * yards};
    }
    if (g.Chance(0.03f))
        f.sinceForeignStopMs = 0;
    if (e.other == 0 && g.Chance(0.02f))
        e.other = g.Int(2, 10);
    f.otherSource = Runs(e.other);
    if (g.Chance(0.05f))
        f.sinceMoveRefusedMs = 0;
    if (e.ended == 0 && g.Chance(0.015f))
    {
        e.ended = g.Int(1, 5);
        e.endKind = g.Int(0, 3);
    }
    bool const ended = Runs(e.ended);
    f.inFight = !(ended && e.endKind == 0);
    f.dead = ended && e.endKind == 1;
    f.flees = ended && e.endKind == 2;
    f.stays = ended && e.endKind == 3;
    for (int& veto : e.veto)
        if (veto == 0 && g.Chance(0.015f))
            veto = g.Int(2, 10);
    f.allowDanger = !Runs(e.veto[0]);
    f.allowReach = !Runs(e.veto[1]);
    f.allowPlace = !Runs(e.veto[2]);
    f.allowBack = !Runs(e.veto[3]);
    if (e.path == 0 && g.Chance(0.01f))
    {
        e.path = g.Int(1, 5);
        e.pathKind = g.Int(0, 2);
    }
    bool const path = Runs(e.path);
    f.targetInSight = !(path && e.pathKind == 0);
    f.heightOutOfReach = path && e.pathKind == 1;
    f.straightHasNoFloor = path && e.pathKind == 2;
    if (e.cannot == 0 && g.Chance(0.005f))
        e.cannot = g.Int(1, 3);
    f.cannotOrder = Runs(e.cannot);
    if (g.Chance(0.03f))
        f.placeWanted = !f.placeWanted && f.role != FP::Role::Ranged && f.role != FP::Role::Healer;
    if (SR::Unit const* const target = UnitIn(w, f.targetId); target && e.turns && g.Chance(0.25f))
        UnitOf(w, f.targetId).facing += g.Range(-2.5f, 2.5f);
    if (g.Chance(0.1f))
        f.groupAngle += g.Range(-1.0f, 1.0f);
    if (change)
    {
        f.targetId = f.role == FP::Role::Healer || fighters == 0 ? 0 : 2;
        f.enemyId = f.role == FP::Role::Ranged ? f.targetId : f.enemyId;
    }
}

// The calm tail: nothing foreign, every row allowed, a target that stands
void Settle(Fight& w, Episodes& e)
{
    FP::Facts& f = w.f;
    e = Episodes{};
    f.casting = false;
    f.enemyCasts = false;
    f.needsDistance = false;
    f.foreignMoves = false;
    f.sinceForeignStopMs = FP::NEVER_MS;
    f.sinceMoveRefusedMs = FP::NEVER_MS;
    f.otherSource = false;
    f.inFight = true;
    f.dead = false;
    f.flees = false;
    f.stays = false;
    f.allowDanger = f.allowReach = f.allowPlace = f.allowBack = true;
    f.targetInSight = true;
    f.heightOutOfReach = false;
    f.straightHasNoFloor = false;
    f.cannotOrder = false;
    f.targetId = f.targetId ? f.targetId : 1;
    f.enemyId = f.role == FP::Role::Ranged ? f.targetId : f.enemyId;
    SR::Unit& target = UnitOf(w, f.targetId);
    target.targetsBot = false;
    target.allowedSpeed = 0.0f;
    target.moving = false;
}

// One generated fight, played forward; the calm tail's end counted
void RunFight(std::uint32_t seed, Calm& calm)
{
    Generator g(seed);
    Generator back(seed ^ 0x9E3779B9u);
    currentSeed = seed;
    currentCase = "generated";
    currentStep = -1;
    auto const role = static_cast<FP::Role>(g.Int(0, 3));
    bool const melee = role == FP::Role::Melee || role == FP::Role::Tank;
    bool const healer = role == FP::Role::Healer;
    float const reach = melee ? (g.Chance(0.2f) ? 8.0f : 5.0f) : healer ? 40.0f : (g.Chance(0.3f) ? 20.0f : 30.0f);
    bool const ring = melee && g.Chance(0.35f);
    bool const covered = !ring && g.Chance(0.1f);
    float const ringYards = reach + g.Range(1.5f, 3.0f);
    float const ringRadius = ringYards + g.Range(0.5f, 2.0f);
    float const startYards = g.Chance(0.05f) ? g.Range(41.0f, 50.0f)
                             : ring          ? g.Range(ringYards + ringRadius + 1.0f, ringYards + ringRadius + 8.0f)
                                             : g.Range(1.0f, std::min(38.0f, reach + 15.0f));
    float const startAngle = g.Range(0.0f, SR::TWO_PI);
    Fight w = Base(role, reach, std::cos(startAngle) * startYards, std::sin(startAngle) * startYards);
    FP::Facts& f = w.f;
    f.speed = g.Chance(0.2f) ? 4.5f : 7.0f;
    f.health = g.Range(300.0f, 8000.0f);
    f.placeWanted = melee && g.Chance(0.7f);
    f.groupAngle = g.Range(0.0f, SR::TWO_PI);
    f.enemyReach = 5.0f;
    Pace(back, f);
    Episodes e;
    {
        SR::Unit& target = w.units[0];
        target.facing = g.Range(0.0f, SR::TWO_PI);
        if (healer)
        {
            target.side = SR::Side::Ally;
            target.state = SR::UnitState::Free;
            target.aggroReach = 0.0f;
            w.fightsUs[0] = false;
        }
        float const speed = ring || covered || g.Chance(0.6f) ? 0.0f : g.Range(1.0f, 7.0f);
        target.targetsBot = !healer && speed > 0.0f && g.Chance(0.5f);
        target.allowedSpeed = speed;
        e.wanderSpeed = target.targetsBot ? 0.0f : speed;
        e.wander = g.Range(0.0f, SR::TWO_PI);
        e.turns = g.Chance(0.4f);
    }
    int const fighters = g.Int(0, 3);
    for (int k = 0; k < fighters; ++k)
    {
        float const angle = g.Range(0.0f, SR::TWO_PI);
        float const yards = g.Range(3.0f, 15.0f);
        SR::Unit unit =
            Creature(2 + k, f.x + std::cos(angle) * yards, f.y + std::sin(angle) * yards, g.Range(5.0f, 10.0f));
        if (g.Chance(0.6f))
        {
            unit.state = SR::UnitState::FightsBot;
            unit.targetsBot = true;
            unit.allowedSpeed = g.Range(2.0f, 7.0f);
        }
        else
        {
            unit.state = SR::UnitState::FightsOther;
            unit.homeX = unit.x + g.Range(-5.0f, 5.0f);
            unit.homeY = unit.y + g.Range(-5.0f, 5.0f);
        }
        Put(w, unit, true);
    }
    f.enemyId = role == FP::Role::Ranged ? 1 : healer && fighters ? 2 : 0;
    int const free = g.Int(0, 5);
    for (int k = 0; k < free; ++k)
    {
        float const angle = g.Range(0.0f, SR::TWO_PI);
        float const yards = g.Range(4.0f, 25.0f);
        Put(w, Creature(10 + k, std::cos(angle) * yards, std::sin(angle) * yards, g.Range(3.0f, 10.0f)), false);
    }
    if (ring)
    {
        int const count = g.Int(3, 5);
        float const first = g.Range(0.0f, SR::TWO_PI);
        for (int k = 0; k < count; ++k)
        {
            float const angle = first + SR::TWO_PI * static_cast<float>(k) / static_cast<float>(count);
            SR::Unit const unit = Creature(20 + k, std::cos(angle) * ringYards, std::sin(angle) * ringYards,
                                           ringRadius - SR::AGGRO_MARGIN_YARDS);
            Put(w, unit, false);
        }
    }
    std::size_t const planned = static_cast<std::size_t>(covered ? 1 + g.Int(0, 2) : g.Int(0, 3));
    std::array<int, PLANNED_AREAS> spawnAt{};
    std::array<int, PLANNED_AREAS> where{};
    std::array<float, PLANNED_AREAS> radius{};
    std::array<float, PLANNED_AREAS> damage{};
    for (std::size_t a = 0; a < planned; ++a)
    {
        spawnAt[a] = g.Chance(0.4f) ? 0 : g.Int(1, CALM_FROM - 1);
        where[a] = g.Int(0, 2);
        radius[a] = g.Range(2.0f, 8.0f);
        damage[a] = g.Range(20.0f, 400.0f);
    }
    if (covered)
    {
        spawnAt[0] = 0;
        where[0] = 3;
        radius[0] = reach + 2.0f;
        damage[0] = f.health / g.Range(4.0f, 20.0f);
    }
    if (g.Chance(0.2f))
    {
        w.wall = true;
        float const along = g.Range(0.3f, 0.7f);
        float const angle = g.Range(0.0f, SR::TWO_PI);
        float const half = g.Range(2.0f, 7.0f);
        SR::Point const mid{f.x * along + g.Range(-3.0f, 3.0f), f.y * along + g.Range(-3.0f, 3.0f)};
        w.wallA = {mid.x - std::cos(angle) * half, mid.y - std::sin(angle) * half};
        w.wallB = {mid.x + std::cos(angle) * half, mid.y + std::sin(angle) * half};
    }
    int const change = g.Chance(0.3f) ? g.Int(10, CALM_FROM - 1) : -1;

    StepOut s;
    std::array<int, FP::AREAS_MAX> inside{};
    for (int step = 0; step < FIGHT_STEPS; ++step)
    {
        currentStep = step;
        if (step < CALM_FROM)
            Events(g, back, w, e, step == change, fighters);
        else if (step == CALM_FROM)
            Settle(w, e);
        for (std::size_t a = 0; a < planned; ++a)
        {
            if (spawnAt[a] != step)
                continue;
            SR::Unit const& target = UnitOf(w, f.targetId ? f.targetId : 1);
            float const angle = g.Range(0.0f, SR::TWO_PI);
            float const off = where[a] == 0   ? g.Range(0.0f, radius[a] * 0.8f)
                              : where[a] == 1 ? g.Range(0.0f, reach + 3.0f)
                                              : g.Range(0.0f, 15.0f);
            SR::Point const at = where[a] == 0 ? SR::Point{f.x, f.y} : SR::Point{target.x, target.y};
            float const shift = where[a] == 3 ? 0.0f : off;
            PutArea(w, at.x + std::cos(angle) * shift, at.y + std::sin(angle) * shift, radius[a], damage[a]);
        }
        Fight const before = w;
        Step(w, s);
        if (f.foreignMoves)
        {
            if (s.r.why == FP::Why::Entries && s.out.decision.move != SR::Move::None)
                f.foreignMoves = false;  // the layer's order replaced it
            else
            {
                SR::Unit const* const target = UnitIn(w, f.targetId);
                SR::Point const to = f.foreignEnds || !target ? e.foreignTo : SR::Point{target->x, target->y};
                float const yards = std::hypot(to.x - f.x, to.y - f.y);
                float const go = std::min(yards - (f.foreignEnds ? 0.0f : 2.0f), f.speed * SR::STEP_SECONDS);
                float const angle = std::atan2(to.y - f.y, to.x - f.x);
                if (go > 0.0f && GroundOf(w, angle, go).reached >= go)
                {
                    f.x += std::cos(angle) * go;
                    f.y += std::sin(angle) * go;
                }
                f.foreignMs += 200;
                f.foreignMoves = Runs(e.foreign);
            }
        }
        if (e.wanderSpeed > 0.0f && step < CALM_FROM && f.targetId == 1)
        {
            SR::Unit& target = UnitOf(w, 1);
            if (g.Chance(0.1f))
                e.wander += g.Range(-1.0f, 1.0f);
            target.x += std::cos(e.wander) * e.wanderSpeed * SR::STEP_SECONDS;
            target.y += std::sin(e.wander) * e.wanderSpeed * SR::STEP_SECONDS;
            target.moving = true;
            target.moveAngle = e.wander;
        }
        if (tracing)
            Trace(before, w, s);
        CheckStep(before, w, s, inside);
        f.sinceForeignStopMs = f.sinceForeignStopMs == FP::NEVER_MS ? FP::NEVER_MS : f.sinceForeignStopMs + 200;
        f.sinceMoveRefusedMs = f.sinceMoveRefusedMs == FP::NEVER_MS ? FP::NEVER_MS : f.sinceMoveRefusedMs + 200;
    }
    ++calm.fights;
    SR::Unit const* const target = UnitIn(w, f.targetId);
    if (s.r.why != FP::Why::Entries || !target || (s.r.covered && !s.r.stays))
        ++calm.excused;
    else if (Yards(w, target->x, target->y) <= f.reach + SLACK_YARDS)
        ++calm.reached;
    else
    {
        int const kind = s.r.dangerRows ? 0 : w.wall ? 1 : 2;
        if (calm.missed[kind] < static_cast<long>(calm.seeds[kind].size()))
            calm.seeds[kind][calm.missed[kind]] = seed;
        ++calm.missed[kind];
    }
}

// Generated fights; the failing checks found
long Search(int fights, bool report)
{
    long const before = tally.failed;
    Calm calm;
    for (int i = 0; i < fights; ++i)
        RunFight(SEED + static_cast<std::uint32_t>(i) * 7919u, calm);
    currentSeed = 0;
    currentStep = -1;
    long const found = tally.failed - before;
    if (report)
    {
        std::printf("generated fights: %d of %d steps; counterexamples: %ld\n", fights, FIGHT_STEPS, found);
        std::printf(
            "calm tails: %ld of %ld reached, %ld excused (no order at the end, or areas over the region the bot "
            "cannot bear)\n",
            calm.reached, calm.fights, calm.excused);
        char const* const kinds[] = {"near harmful ground", "by a wall", "else"};
        for (std::size_t k = 0; k < calm.missed.size(); ++k)
        {
            std::printf("calm tails missed %s: %ld; seeds", kinds[k], calm.missed[k]);
            for (long i = 0; i < std::min<long>(calm.missed[k], static_cast<long>(calm.seeds[k].size())); ++i)
                std::printf(" %u", calm.seeds[k][i]);
            std::printf("\n");
        }
    }
    return found;
}

// I-FP9, the refusals one by one
void StepFirst()
{
    currentCase = "step first";
    using SR::Move;
    auto const between = [](std::uint8_t rank)
    {
        return rank == RankValue(Rank::FightDanger) || rank == RankValue(Rank::Untouchable) ||
               rank == RankValue(Rank::DefaultKeepOut) || rank == RankValue(Rank::FightShift) ||
               rank == RankValue(Rank::FightBack) || rank == RankValue(Rank::StandHide) ||
               rank == RankValue(Rank::StandNear);
    };
    for (std::uint8_t rank = 0; rank < RankValue(Rank::Count); ++rank)
        for (Move const move : {Move::Go, Move::Stand})
            for (bool const broken : {true, false})
            {
                FP::CastWait wait;
                bool const first = FP::StepGoesFirst(wait, move, broken, rank, 1000);
                Check(9, first == (move == Move::Go && broken && between(rank)),
                      "only a step out of a danger, for the default keep-out, the shift, the Back row or a stance goes "
                      "before a cast");
                Check(9, wait.waits == first, "... and only its refusal starts the casts' clock");
            }
    // awareness-8 BA6: a class action asks to stop the bot (AttackAction::Attack) while it steps out of a danger
    std::uint8_t const danger = RankValue(Rank::FightDanger);
    Check(9, FP::StepsBetweenCasts(Move::Go, true, danger), "a class action stops the bot on its way out of a danger");
    Check(9, !FP::StepsBetweenCasts(Move::Stand, false, 0), "... or cannot once it is out");
    Check(9, !FP::StepsBetweenCasts(Move::Stand, true, danger), "... or cannot while the layer finds no way out");
    std::uint8_t const shift = RankValue(Rank::FightShift);
    FP::CastWait wait;
    Check(9, FP::StepGoesFirst(wait, Move::Go, true, shift, 1000), "the first cast refused waits");
    Check(9, FP::StepGoesFirst(wait, Move::Go, true, RankValue(Rank::DefaultKeepOut), 1000 + FP::STEP_FIRST_MS - 1),
          "... to the bound, whichever of the three rows the step is for");
    Check(9, !FP::StepGoesFirst(wait, Move::Go, true, shift, 1000 + FP::STEP_FIRST_MS), "... and no longer");
    wait = FP::CastWait{};
    FP::StepGoesFirst(wait, Move::Go, true, shift, 1000);
    Check(9, !FP::StepGoesFirst(wait, Move::Stand, false, 0, 2000), "a refusal after the step's end holds");
    Check(9, !FP::StepGoesFirst(wait, Move::Go, true, shift, 1000 + FP::STEP_FIRST_MS),
          "a step's end does not restart the clock");
    wait = FP::CastWait{};
    Check(9, FP::StepGoesFirst(wait, Move::Go, true, shift, 9000), "the bot's own cast does");
    Check(0, FP::CastEnded(true, false) && !FP::CastEnded(true, true) && !FP::CastEnded(false, false),
          "the step is due once the cast the last step saw is over");
}

// I-FP9, played: the layer's decisions at random every step, the engine asking for a cast every 100 ms, casts of any
// length; FP5's hold stands the bot in its reach, as Entries does. The test keeps its own clock
void StepFirstPlayed()
{
    currentCase = "step first, played";
    constexpr std::uint32_t UPDATE_MS = 50;
    constexpr std::uint32_t CHECK_MS = 100;
    constexpr std::array<Rank, 5> ROWS{Rank::DefaultKeepOut, Rank::FightShift, Rank::FightBack, Rank::FightReach,
                                       Rank::FightPlace};
    for (std::uint32_t seed = 1; seed <= 300; ++seed)
    {
        currentSeed = seed;
        Generator g(seed);
        bool const presses = seed % 3 == 0;  // a creature that never lets the bot be
        FP::CastWait wait;
        std::uint32_t castEndMs = 0;
        std::uint32_t refusedMs = 0;
        std::uint32_t segmentEndMs = 0;
        std::uint32_t firstMs = 0;  // the first cast refused for a step since the last cast; 0: none
        SR::Move wanted = SR::Move::Stand;
        Rank row = Rank::FightReach;
        SR::Move move = SR::Move::Stand;
        for (std::uint32_t now = 1000; now < 41000; now += UPDATE_MS)
        {
            bool const casting = castEndMs > now;
            if (casting)
                wait = FP::CastWait{};
            if (now >= segmentEndMs)
            {
                segmentEndMs = now + 200 + g.Next() % 3000;
                wanted = presses || g.Next() % 4 ? SR::Move::Go : SR::Move::Stand;
                row = ROWS[g.Next() % (presses ? 3 : ROWS.size())];
            }
            bool const holds = refusedMs && now - refusedMs < FP::REFUSED_HOLD_MS;
            move = casting || holds ? SR::Move::Stand : wanted;
            if (casting || now % CHECK_MS)
                continue;
            if (move == SR::Move::Stand)
            {
                Check(9, !firstMs || now - firstMs <= FP::STEP_FIRST_MS + FP::REFUSED_HOLD_MS,
                      "a cast waits longer than STEP_FIRST_MS and FP5's hold");
                castEndMs = now + 500 + g.Next() % 5000;
                firstMs = refusedMs = 0;
                continue;
            }
            bool const between = row == Rank::DefaultKeepOut || row == Rank::FightShift || row == Rank::FightBack;
            if (between && !firstMs)
                firstMs = now;
            bool const first = FP::StepGoesFirst(wait, move, true, RankValue(row), now);
            Check(9, first == (between && now - firstMs < FP::STEP_FIRST_MS),
                  "a refusal holds the bot exactly when no step between casts goes first");
            if (!first)
                refusedMs = now;
            Check(9, !firstMs || now - firstMs <= FP::STEP_FIRST_MS + CHECK_MS,
                  "a cast is still refused after the bound");
        }
    }
    currentSeed = 0;
}

// AU60c, INTERFACE.md section 8 read a second time, with the times themselves, not the rule's products: whether a step
// begins at this state and how far it goes. A shortened step's distance is found by trying them. `slack` widens every
// limit (or narrows it, negative); a state the slack decides is left out
struct Kite
{
    bool begins = false;
    double yards = 0.0;
    bool whole = false;  // the full distance: it covers the bot's next cast
    bool most = false;   // from a player in a hard fight: all a step can open
};

Kite KiteOf(Fight const& w, SR::Unit const& target, SR::Unit const& enemy, double slack)
{
    FP::Facts const& f = w.f;
    Kite kite;
    double const least = f.enemyReach + FP::BACK_MARGIN_YARDS;
    double const bot = f.speed;
    double const follows = f.enemyMoves ? f.enemySpeed : 0.0;
    double const returns = follows > 0.0 ? follows : f.enemyHoldEnds ? f.enemyFreeSpeed : 0.0;
    double const cast = f.nextCastSeconds;
    double const dx = f.x - enemy.x;
    double const dy = f.y - enemy.y;
    double const apart = std::hypot(dx, dy);
    double const from = f.enemyIsPlayers && f.hardFight && follows <= 0.0 ? std::max(least, 12.0) : least;
    if (follows >= bot || !enemy.targetsBot || f.casting || apart >= from + slack)
        return kite;
    double const ux = dx / apart;
    double const uy = dy / apart;
    auto const seconds = [&](double yards) { return (yards - apart) / (bot - follows); };
    auto const fits = [&](double yards)
    {
        double const walk = seconds(yards);
        double const drawn = target.id == enemy.id ? follows * walk : 0.0;
        double const reach =
            std::hypot(f.x + ux * bot * walk - target.x - ux * drawn, f.y + uy * bot * walk - target.y - uy * drawn);
        return yards - apart <= 15.0 + slack && walk <= 3.0 + slack && reach <= f.reach + slack;
    };
    double const full = least + returns * cast;
    double const most = apart + std::min(15.0, 3.0 * (bot - follows));
    if (f.hardFight && f.enemyIsPlayers && most > least - slack && fits(most))
    {
        kite.begins = true;
        kite.whole = most >= full;
        kite.most = true;
        kite.yards = most;
        return kite;
    }
    if (follows > 0.0)
    {
        double const walk = seconds(full);
        bool const lasts = f.slowLeftSeconds >= walk + cast - slack;
        bool const pays = (full - f.enemyReach) / follows >= walk - slack;
        kite.whole = kite.begins = fits(full) && lasts && (pays || f.hardFight);
        kite.yards = kite.begins ? full : 0.0;
        return kite;
    }
    kite.begins = true;
    kite.whole = fits(full);
    kite.yards = kite.whole ? full : least;
    for (double yards = least; !kite.whole && yards <= full; yards += 0.05)
        if (fits(yards))
            kite.yards = yards;
    kite.begins = kite.yards > apart + SR::KEPT_YARDS - slack;
    if (!kite.begins)
        kite.yards = 0.0;
    return kite;
}

struct KiteTally
{
    long whole = 0;
    long shortened = 0;
    long refused = 0;
    long unsure = 0;
};
KiteTally kites;

// I-FP10 at one step whose facts gave entries: the step under way, kept or ended as section 8 says; a new one exactly
// where it says, as far as it says; and the row's distance
void CheckKite(Fight const& before, FP::Memory const& after, StepOut const& s)
{
    constexpr double SLACK = 0.02;
    FP::Facts const& f = before.f;
    SR::Unit const* const target = UnitIn(before, f.targetId);
    SR::Unit const* const enemy = UnitIn(before, f.enemyId);
    bool const placeRole = f.role == FP::Role::Melee || f.role == FP::Role::Tank;
    bool const blind = after.blindFrom == f.enemyId && f.nowMs - after.blindMs < FP::BACK_BLIND_MS;
    bool const allowed = target && enemy && !placeRole && f.allowBack && !blind;
    FP::BackStep const& was = before.memory.back;
    FP::BackStep const& is = after.back;
    if (was.yards > 0.0f)
    {
        bool const ends = !allowed || before.memory.targetId != f.targetId || was.enemyId != f.enemyId ||
                          !enemy->targetsBot || f.casting || (f.enemyMoves && f.enemySpeed >= f.speed) ||
                          f.speed <= 0.0f || f.nowMs - was.beganMs >= FP::STEP_FIRST_MS;
        double const apart = enemy ? std::hypot(f.x - enemy->x, f.y - enemy->y) : 0.0;
        if (ends || apart >= was.yards)
            Check(10, is.yards == 0.0f && is.ended && is.endedMs == f.nowMs,
                  "a step ends where it arrives, with its gain, its target, a cast or its time");
        else if (apart < was.yards - SLACK)
            Check(10, is.yards == was.yards && is.beganMs == was.beganMs, "a step under way keeps its distance");
    }
    else
    {
        bool const rested = !was.ended || static_cast<double>(f.nowMs - was.endedMs) >= f.nextCastSeconds * 1000.0;
        bool const began = is.yards > 0.0f;
        if (!allowed || !rested)
            Check(10, !began, "no step without its row, nor before a cast's time has passed since the last");
        else if (std::hypot(f.x - enemy->x, f.y - enemy->y) > 0.05)
        {
            Kite const wide = KiteOf(before, *target, *enemy, SLACK);
            Kite const narrow = KiteOf(before, *target, *enemy, -SLACK);
            if (wide.begins != narrow.begins || wide.most != narrow.most)
                ++kites.unsure;
            else
            {
                Check(10, began == wide.begins, "a step begins exactly where it fits and pays");
                if (began && wide.begins)
                    Check(10, is.yards >= narrow.yards - 0.1 && is.yards <= wide.yards + 0.1,
                          "a step goes to the distance the next cast needs, or as far as it fits");
                kites.whole += narrow.whole ? 1 : 0;
                kites.shortened += wide.begins && !wide.whole ? 1 : 0;
                kites.refused += wide.begins ? 0 : 1;
            }
        }
    }
    float const least = f.enemyReach + FP::BACK_MARGIN_YARDS;
    if (int const row = Find(s, Rank::FightBack, SR::Kind::FartherThan); row >= 0)
        Check(10, std::fabs(s.entries[row].range - std::max(is.yards, least)) < 0.001f,
              "the row keeps the step's distance, else the enemy's reach and the margin");
}

// An instant on the walk leaves the global cooldown running past the step's end: the bot goes on so far that the next
// cast still ends before the enemy is back. A player slowed by half, the step's own end 14 yd (KiteExamples' last row)
void KiteGlobal()
{
    currentCase = "kite-global";
    struct Row
    {
        float at;          // where the bot stands in the step
        std::uint32_t ms;  // since it began
        float global;
        bool moves;
        float reach;
        float yards;  // 0: the step is over
        char const* what;
    };
    constexpr std::array<Row, 9> ROWS{{
        {14.0f, 2000, 0.0f, true, 30.0f, 0.0f, "a step that arrived is over"},
        {14.0f, 2000, 1.0f, true, 30.0f, 14.75f, "... but goes on while the global cooldown runs"},
        {8.0f, 3000, 0.5f, true, 30.0f, 9.75f, "... as one whose time is up"},
        {8.0f, 2000, 1.0f, true, 30.0f, 14.0f, "one under way keeps its end"},
        {14.75f, 2000, 1.0f, true, 30.0f, 0.0f, "far enough for the next cast it ends"},
        {18.0f, 2000, 1.0f, false, 30.0f, 0.0f, "from a rooted enemy too"},
        {14.0f, 4500, 1.0f, true, 30.0f, 0.0f, "instants do not keep it going without end"},
        {14.0f, 2000, 1.0f, true, 14.2f, 0.0f, "nor out of the bot's own reach"},
        {14.0f, 2000, 9.0f, true, 30.0f, 16.5f, "a cooldown counts as the longest there is"},
    }};
    StepOut s;
    for (Row const& row : ROWS)
    {
        Fight w = Base(FP::Role::Ranged, row.reach, row.at, 0.0f);
        w.f.nowMs = 20000;
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        w.f.enemyMoves = row.moves;
        w.f.enemyHoldEnds = !row.moves;
        w.f.enemySpeed = row.moves ? 3.5f : 7.0f;
        w.f.enemyFreeSpeed = 7.0f;
        w.f.hardFight = w.f.enemyIsPlayers = true;
        w.f.globalSeconds = row.global;
        UnitOf(w, 1).targetsBot = true;
        w.memory.targetId = 1;
        w.memory.back.enemyId = 1;
        w.memory.back.yards = 14.0f;
        w.memory.back.beganMs = w.f.nowMs - row.ms;
        Step(w, s, false);
        int const at = Find(s, Rank::FightBack, SR::Kind::FartherThan);
        float const yards = at >= 0 ? s.entries[at].range : 0.0f;
        Check(10, std::fabs(yards - row.yards) < 0.01f, row.what);
    }
}

// Section 8's examples: R 5, M 1, the bot at 7 yd/s, begun at 3.5 yd, C 1.5
void KiteExamples()
{
    currentCase = "kite-examples";
    struct Row
    {
        float run;
        float slow;  // 1: rooted
        bool hard;
        bool player;
        float yards;  // 0: no step
        char const* what;
    };
    constexpr std::array<Row, 14> ROWS{{
        {8.0f, 1.0f, false, false, 18.0f, "from a rooted enemy to where the next cast ends in time"},
        {8.0f, 0.5f, false, true, 0.0f, "none from an enemy slowed by half: it costs more than it wins"},
        {8.0f, 0.5f, true, false, 12.0f, "... but in a hard fight"},
        {8.0f, 0.5f, true, true, 12.5f, "... and from a player all it can open in the time"},
        {8.0f, 0.7f, false, true, 9.6f, "from an enemy slowed by 70 %"},
        {8.0f, 0.7f, true, false, 9.6f, "... in a hard fight as far"},
        {8.0f, 0.7f, true, true, 17.3f, "... and from a player farther"},
        {8.0f, 0.4f, false, true, 0.0f, "none from an enemy slowed by 40 %"},
        {8.0f, 0.4f, true, false, 0.0f, "... nor in a hard fight: it takes too long"},
        {8.0f, 0.4f, true, true, 10.1f, "... but from a player, though the next cast needs more"},
        {8.0f, 0.2f, true, true, 0.0f, "none from a player hardly slower: it would end in its reach"},
        {7.0f, 0.5f, false, true, 0.0f, "none from a slower runner slowed by half"},
        {7.0f, 0.5f, true, false, 11.25f, "... but in a hard fight"},
        {7.0f, 0.5f, true, true, 14.0f, "... and from a player farther"},
    }};
    StepOut s;
    for (Row const& row : ROWS)
    {
        Fight w = Base(FP::Role::Ranged, 30.0f, 3.5f, 0.0f);
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        w.f.enemyMoves = row.slow < 1.0f;
        w.f.enemyHoldEnds = !w.f.enemyMoves;
        w.f.enemySpeed = w.f.enemyMoves ? row.run * (1.0f - row.slow) : row.run;
        w.f.enemyFreeSpeed = row.run;
        w.f.hardFight = row.hard;
        w.f.enemyIsPlayers = row.player;
        UnitOf(w, 1).targetsBot = true;
        Step(w, s, false);
        int const at = Find(s, Rank::FightBack, SR::Kind::FartherThan);
        float const yards = at >= 0 ? s.entries[at].range : 0.0f;
        Check(10, std::fabs(yards - row.yards) < 0.01f, row.what);
    }
    Fight w = Base(FP::Role::Ranged, 30.0f, 3.5f, 0.0f);
    w.f.enemyId = 1;
    w.f.enemyReach = 5.0f;
    w.f.enemyMoves = false;
    UnitOf(w, 1).targetsBot = true;
    Step(w, s, false);
    int const at = Find(s, Rank::FightBack, SR::Kind::FartherThan);
    Check(10, at >= 0 && std::fabs(s.entries[at].range - 6.0f) < 0.001f,
          "from a hold nothing ends, out of the enemy's reach and no farther");
    // VW: a held enemy player is worth the whole way, from within 12 yd too
    for (auto const& [apart, hard, player, yards] : {std::tuple{8.0f, true, true, 23.0f},
                                                     {8.0f, false, true, 0.0f},
                                                     {8.0f, true, false, 0.0f},
                                                     {12.5f, true, true, 0.0f}})
    {
        Fight held = Base(FP::Role::Ranged, 30.0f, apart, 0.0f);
        held.f.enemyId = 1;
        held.f.enemyReach = 5.0f;
        held.f.enemyMoves = false;
        held.f.enemyHoldEnds = true;
        held.f.hardFight = hard;
        UnitOf(held, 1).targetsBot = true;
        held.f.enemyIsPlayers = player;
        Step(held, s, false);
        int const row = Find(s, Rank::FightBack, SR::Kind::FartherThan);
        Check(10, std::fabs((row >= 0 ? s.entries[row].range : 0.0f) - yards) < 0.01f, "a held enemy in a hard fight");
    }
    // ... once: a bot that came nearer again by itself, as to its place near cover, does not start over while he is
    // held
    for (bool const moved : {false, true})
    {
        Fight held = Base(FP::Role::Ranged, 30.0f, 8.0f, 0.0f);
        held.f.enemyId = 1;
        held.f.enemyReach = 5.0f;
        held.f.enemyMoves = false;
        held.f.enemyHoldEnds = true;
        held.f.hardFight = true;
        UnitOf(held, 1).targetsBot = true;
        held.f.enemyIsPlayers = true;
        FP::BackStep step;
        step.heldYards = 20.0f;
        if (moved)
        {
            held.f.enemyMoves = true;
            FP::KeepBack(held.f, UnitOf(held, 1), UnitOf(held, 1), step);
            held.f.enemyMoves = false;
        }
        float const yards = FP::KeepBack(held.f, UnitOf(held, 1), UnitOf(held, 1), step);
        Check(10, (yards > 0.0f) == moved, "one long step for each hold");
    }
    // AU.18: the layer goes round a creature that is not in the fight, or stops before it
    w.f.enemyHoldEnds = true;
    w.memory = FP::Memory{};
    Put(w, Creature(9, 16.0f, 0.0f, 6.0f), false);
    bool clear = true;
    for (int step = 0; step < 20; ++step)
    {
        Step(w, s);
        clear = clear && Yards(w, 16.0f, 0.0f) >= 6.0f;
    }
    Check(10, clear, "a step never enters the reach of a creature that is not in the fight");
}

// I-FP10, the counterexample search: single steps at random speeds, holds, slows, casts, homes, reaches and memories
void KiteStates()
{
    currentCase = "kite states";
    StepOut s;
    for (std::uint32_t seed = 1; seed <= 6000; ++seed)
    {
        currentSeed = seed;
        Generator g(seed * 2654435761u);
        bool const healer = g.Chance(0.3f);
        float const apart = g.Range(0.0f, 7.5f);
        float const angle = g.Range(0.0f, SR::TWO_PI);
        Fight w = Base(healer ? FP::Role::Healer : FP::Role::Ranged, g.Range(8.0f, 40.0f), std::cos(angle) * apart,
                       std::sin(angle) * apart);
        FP::Facts& f = w.f;
        f.nowMs = 100000;
        f.enemyId = 1;
        if (healer)
        {
            Put(w, Creature(2, g.Range(-25.0f, 25.0f), g.Range(-25.0f, 25.0f), 0.0f), true);
            f.targetId = 2;
        }
        SR::Unit& enemy = UnitOf(w, 1);
        enemy.targetsBot = g.Chance(0.9f);
        float const home = g.Range(0.0f, 32.0f);
        float const homeAngle = g.Range(0.0f, SR::TWO_PI);
        enemy.homeX = std::cos(homeAngle) * home;
        enemy.homeY = std::sin(homeAngle) * home;
        f.speed = g.Chance(0.2f) ? g.Range(0.0f, 9.0f) : 7.0f;
        f.enemyReach = g.Range(3.0f, 7.0f);
        f.enemyFreeSpeed = g.Range(5.0f, 10.0f);
        f.enemySpeed = f.enemyFreeSpeed * (g.Chance(0.1f) ? 1.0f : g.Range(0.1f, 0.8f));
        f.enemyMoves = g.Chance(0.6f);
        f.enemyHoldEnds = !f.enemyMoves && g.Chance(0.8f);
        f.slowLeftSeconds = g.Chance(0.3f) ? FP::NO_END_SECONDS : g.Range(0.0f, 10.0f);
        f.nextCastSeconds = 0.25f * static_cast<float>(g.Int(4, 14));
        f.hardFight = g.Chance(0.5f);
        f.casting = g.Chance(0.05f);
        f.enemyCasts = g.Chance(0.1f);
        FP::Memory& m = w.memory;
        m.targetId = g.Chance(0.95f) ? f.targetId : 7;
        int const kind = g.Int(0, 3);
        if (kind == 1)
        {
            m.back.ended = true;
            m.back.endedMs = f.nowMs - static_cast<std::uint32_t>(g.Int(0, 5000));
        }
        else if (kind == 2)
        {
            m.back.enemyId = g.Chance(0.95f) ? 1 : 3;
            m.back.yards = g.Range(4.0f, 20.0f);
            m.back.beganMs = f.nowMs - static_cast<std::uint32_t>(g.Int(0, 3500));
        }
        f.enemyIsPlayers = g.Chance(0.5f);
        Fight const before = w;
        Step(w, s, false);
        if (s.r.why == FP::Why::Entries)
            CheckKite(before, w.memory, s);
    }
    currentSeed = 0;
}

struct Played
{
    long steps = 0;
    long arrived = 0;
    long covered = 0;
};
Played played;

// I-FP10, played: an enemy held or slowed for a while, creatures beside the way, the bot casting whenever no step runs.
// The test keeps its own clocks
void KitePlayed()
{
    currentCase = "kite, played";
    StepOut s;
    for (std::uint32_t seed = 1; seed <= 400; ++seed)
    {
        currentSeed = seed;
        Generator g(seed * 40503u + 7u);
        float const from = g.Range(0.0f, SR::TWO_PI);
        float const apart = g.Range(1.0f, 5.5f);
        float const reach = g.Range(18.0f, 35.0f);
        Fight w = Base(FP::Role::Ranged, reach, std::cos(from) * apart, std::sin(from) * apart);
        FP::Facts& f = w.f;
        f.enemyId = 1;
        f.enemyReach = 5.0f;
        SR::Unit& enemy = w.units[0];
        enemy.targetsBot = true;
        enemy.closesTo = 4.0f;
        float const run = g.Range(6.0f, 9.0f);
        float const slowed = run * g.Range(0.1f, 0.7f);
        bool const roots = g.Chance(0.5f);
        float rootLeft = roots ? g.Range(0.5f, 8.0f) : 0.0f;
        float slowLeft = !roots || g.Chance(0.3f) ? g.Range(1.0f, 12.0f) : 0.0f;
        f.nextCastSeconds = 0.25f * static_cast<float>(g.Int(4, 14));
        f.hardFight = g.Chance(0.5f);
        std::array<SR::Point, 4> free{};
        std::array<float, 4> keep{};
        int const creatures = g.Int(0, 4);
        int beside = 0;
        for (int k = 0; k < creatures; ++k)
        {
            float const angle = g.Range(0.0f, SR::TWO_PI);
            float const yards = g.Range(10.0f, 24.0f);
            SR::Unit const unit =
                Creature(10 + k, std::cos(angle) * yards, std::sin(angle) * yards, g.Range(3.0f, 8.0f));
            SR::Point centre;
            float radius = 0.0f;
            if (!SR::KeepOutOf(unit, 0.0f, centre, radius) || Yards(w, centre.x, centre.y) < radius)
                continue;
            Put(w, unit, false);
            free[beside] = centre;
            keep[beside++] = radius;
        }
        f.enemyIsPlayers = g.Chance(0.5f);
        bool const longSteps = f.hardFight && f.enemyIsPlayers;
        bool on = false;
        bool rooted = false;
        bool whole = false;
        std::uint32_t onMs = 0;
        std::uint32_t offMs = 0;  // 0: no step yet
        float walk = 0.0f;
        std::uint32_t castEndMs = 0;
        bool covers = false;
        for (int step = 0; step < 60; ++step)
        {
            currentStep = step;
            f.enemyMoves = rootLeft <= 0.0f;
            f.enemyHoldEnds = rootLeft > 0.0f;
            f.enemyFreeSpeed = run;
            f.enemySpeed = slowLeft > 0.0f ? slowed : run;
            f.slowLeftSeconds = slowLeft > 0.0f ? slowLeft : FP::NO_END_SECONDS;
            enemy.allowedSpeed = f.enemyMoves ? f.enemySpeed : 0.0f;
            f.casting = castEndMs > f.nowMs;
            float const yards = ToUnit(w, 1);
            if (covers)
                Check(10, yards > f.enemyReach, "the cast begun where a step ended is over before the enemy is back");
            covers = covers && f.casting;
            std::uint32_t const now = f.nowMs;
            Fight const before = w;
            Step(w, s);
            CheckKite(before, w.memory, s);
            bool const runs = w.memory.back.yards > 0.0f;
            if (runs && !on)
            {
                Check(10, !offMs || static_cast<float>(now - offMs) >= f.nextCastSeconds * 1000.0f,
                      "a cast fits between two steps");
                rooted = !f.enemyMoves;
                float const back = rooted ? run : f.enemySpeed;
                float const full = f.enemyReach + FP::BACK_MARGIN_YARDS + back * f.nextCastSeconds;
                whole = w.memory.back.yards >= full - 0.01f;
                Check(10, rooted || whole || longSteps,
                      "a step from an enemy that follows is shortened only from a player in a hard fight");
                Check(10, w.memory.back.yards > f.enemyReach + FP::BACK_MARGIN_YARDS - 0.01f,
                      "no step ends in the enemy's reach");
                walk = (std::max(full, w.memory.back.yards) - yards) / (f.speed - (rooted ? 0.0f : f.enemySpeed));
                // The longest step promises the next cast only where the enemy's hold or slow lasts for it
                if (longSteps)
                    whole = whole && (rooted ? rootLeft >= walk : f.slowLeftSeconds >= walk + f.nextCastSeconds);
                onMs = now;
                ++played.steps;
            }
            if (runs)
                Check(10, now - onMs < FP::STEP_FIRST_MS, "a step ends within STEP_FIRST_MS");
            if (!runs && on)
            {
                offMs = now;
                if (yards + 0.01f >= before.memory.back.yards)
                {
                    ++played.arrived;
                    // A slow must outlast the walk the judgement reckoned; creatures in the way make it longer
                    covers = whole && (rooted || static_cast<float>(now - onMs) <= walk * 1000.0f + 200.0f);
                    played.covered += covers ? 1 : 0;
                }
            }
            on = runs;
            if (!runs && !f.casting)
                castEndMs = now + static_cast<std::uint32_t>(f.nextCastSeconds * 1000.0f);
            for (int k = 0; k < beside; ++k)
                Check(10, Yards(w, free[k].x, free[k].y) >= keep[k] - 0.05f,
                      "a step never enters the reach of a creature that is not in the fight");
            Check(10, ToUnit(w, 1) <= reach + SLACK_YARDS, "a step never leaves the bot's reach of its target");
            rootLeft -= SR::STEP_SECONDS;
            slowLeft -= SR::STEP_SECONDS;
        }
    }
    currentSeed = 0;
    currentStep = -1;
}

// VP2: a way round a wall to the target's place, played with the action's part: where the rule answers Path the action
// orders the rest of the way, as Steering::FightPathMoving takes it (PathWaits before the first yard)
struct Trip
{
    int enters = 0;  // times the bot came from outside into a keep-out
    int leaves = 0;  // ... and went out of one
    int orders = 0;  // paths that began to walk
    int waited = 0;  // steps it stood at an edge, or left an area, for the path's sake
    int caught = 0;  // ... or an area came where it was
    int turns = 0;   // times it turned back towards the start by 1 yd in all, after it had first come out
    bool arrived = false;
};

struct Ground
{
    float x = 0.0f;
    float y = 0.0f;
    float radius = 0.0f;
    int from = 0;  // the steps it lies there
    int until = 0;
};

constexpr int LASTS = 100000;
constexpr int TRIP_STEPS = 250;

// The bot starts at `points`' first and goes to its last, where it sees the target; `sees`: from this x on already
Trip Play(Fight w, std::array<SR::Point, 3> const& points, Ground const* grounds, std::size_t count, float sees)
{
    Trip trip;
    StepOut s;
    bool runs = false;
    std::size_t next = 1;
    bool wasIn = false;
    float farthest = -1.0e9f;
    bool const placed = UnitIn(w, 1) != nullptr;
    auto const ahead = [&](std::array<SR::Point, FP::WAY_MAX>& way)
    {
        std::size_t n = 0;
        way[n++] = {w.f.x, w.f.y};
        float left = w.f.speed * FP::WAY_SECONDS;
        for (std::size_t p = next; p < points.size() && n < way.size() && left > 0.0f; ++p)
        {
            SR::Point const to = SR::Sub(points[p], way[n - 1]);
            float const yards = SR::Length(to);
            if (yards < 1.0e-3f)
                continue;
            float const go = std::min(yards, left);
            way[n] = SR::Add(way[n - 1], SR::Scale(to, go / yards));
            ++n;
            left -= go;
        }
        return n;
    };
    for (int step = 0; step < TRIP_STEPS && !trip.arrived; ++step)
    {
        currentStep = step;
        w.areaCount = 0;
        for (std::size_t g = 0; g < count; ++g)
            if (step >= grounds[g].from && step < grounds[g].until)
                PutArea(w, grounds[g].x, grounds[g].y, grounds[g].radius, 50.0f);
        bool const seen = w.f.x >= sees;
        w.f.targetInSight = seen;
        w.f.wayCount = runs ? ahead(w.f.way) : 0;
        Fight const before = w;
        Step(w, s);
        if (s.r.why != FP::Why::Path)
        {
            runs = false;
            trip.waited += s.r.pathYields ? 1 : 0;
        }
        else if (runs)
        {
            float left = w.f.speed * SR::STEP_SECONDS;
            for (; next < points.size() && left > 0.0f;)
            {
                SR::Point const to = SR::Sub(points[next], SR::Point{w.f.x, w.f.y});
                float const yards = SR::Length(to);
                float const go = std::min(yards, left);
                if (yards > 0.0f)
                {
                    w.f.x += to.x / yards * go;
                    w.f.y += to.y / yards * go;
                }
                left -= go;
                if (go < yards)
                    break;
                ++next;
            }
        }
        else
        {
            // A new path goes to the next corner it has not passed
            while (next + 1 < points.size() && w.f.x >= points[next].x - 0.5f)
                ++next;
            std::array<SR::Point, FP::WAY_MAX> way{};
            std::size_t const n = ahead(way);
            runs = !FP::PathWaits(w.memory, w.areas.data(), w.areaCount, way.data(), n, UnitIn(w, 1), w.f.nowMs);
            trip.orders += runs ? 1 : 0;
        }
        bool const in = InArea(w);
        if (in && !wasIn && step > 0)
        {
            bool const fresh = !InArea(before) && w.areaCount;
            trip.enters += fresh ? 1 : 0;
            trip.caught += fresh ? 0 : 1;
        }
        trip.leaves += !in && wasIn ? 1 : 0;
        if (trip.leaves)
        {
            farthest = std::max(farthest, w.f.x);
            if (w.f.x < farthest - 1.0f)
            {
                ++trip.turns;
                farthest = w.f.x;
            }
        }
        wasIn = in;
        trip.arrived = seen && placed && s.r.inReach && !in;
    }
    currentStep = -1;
    return trip;
}

// I-FP11: the areas go before a path, for each reason a path has
void PathAreas()
{
    currentCase = "path-areas";
    using Change = void (*)(Fight&);
    constexpr std::array<Change, 5> reasons{[](Fight& w) { UnitOf(w, 1).x = 45.0f; },
                                            [](Fight& w) { w.f.targetInSight = false; },
                                            [](Fight& w) { w.f.heightOutOfReach = true; }, [](Fight& w)
                                            { w.f.straightHasNoFloor = true; }, [](Fight& w) { w.f.targetId = 9; }};
    StepOut s;
    for (Change const reason : reasons)
        for (FP::Role role : {FP::Role::Melee, FP::Role::Tank, FP::Role::Ranged, FP::Role::Healer})
        {
            Fight base = Base(role, role == FP::Role::Melee || role == FP::Role::Tank ? 5.0f : 30.0f, 3.0f, 0.0f);
            base.f.enemyId = 1;
            base.f.placeWanted = true;
            base.f.enemyCasts = true;
            reason(base);
            Put(base, Creature(5, 6.0f, 1.0f, 10.0f), true);
            Fight w = base;
            Step(w, s, false);
            Check(11, s.r.why == FP::Why::Path && s.r.count == 0, "with no area the approach is a path");
            w = base;
            PutArea(w, 3.0f, 9.0f, 4.0f, 50.0f);
            Step(w, s, false);
            Check(11, s.r.why == FP::Why::Path && s.r.count == 0, "with an area beside the bot too");
            w = base;
            PutArea(w, 4.0f, 0.0f, 4.0f, 50.0f);
            Step(w, s, false);
            Check(11,
                  s.r.why == FP::Why::Entries && s.r.pathYields && s.r.dangerRows == 1 &&
                      Find(s, Rank::FightDanger, SR::Kind::FartherThan) == 0 &&
                      Find(s, Rank::FightReach, SR::Kind::Within) < 0 &&
                      Find(s, Rank::FightPlace, SR::Kind::Within) < 0 &&
                      Find(s, Rank::FightBack, SR::Kind::FartherThan) < 0 && s.out.decision.move == SR::Move::Go,
                  "in an area, the danger row alone moves the bot");
            Check(11, FindUnit(s, 5, SR::Kind::DefaultDrop) >= 0, "... and the enemies in the fight stay dropped");
            w.f.casting = true;
            Step(w, s, false);
            Check(3, Find(s, Rank::FightHold, SR::Kind::Within) == 1 && s.out.decision.move == SR::Move::Go,
                  "a cast is held below the danger");
            w.f.allowDanger = false;
            Step(w, s, false);
            Check(11, s.r.why == FP::Why::Path && !w.memory.edge.on, "a vetoed danger row leaves the path");
            // It gets out, and the path is the answer again
            w = base;
            PutArea(w, 4.0f, 0.0f, 4.0f, 50.0f);
            int steps = 0;
            for (; steps < 20 && (steps == 0 || s.r.why == FP::Why::Entries); ++steps)
                Step(w, s);
            Check(11, s.r.why == FP::Why::Path && !InArea(w) && steps <= 8, "out of the area the path goes on");
        }
}

constexpr float NOWHERE = 1.0e6f;

// I-FP11 played: an area under the bot, on the way, both; short and lasting ones; the target seen at the way's end,
// or from the middle of the area on
void PathTrips()
{
    currentCase = "path-trips";
    int const bound = static_cast<int>(FP::EDGE_WAIT_MS / 200);
    long trips = 0, waits = 0, crossings = 0;
    for (FP::Role role : {FP::Role::Melee, FP::Role::Healer})
        for (float radius : {3.0f, 5.0f, 8.0f, 12.0f})
            for (float off : {-4.0f, -1.5f, 0.0f, 1.0f, 3.5f, 6.0f})
                for (float bend : {0.0f, 6.0f, -6.0f})
                    for (float speed : {7.0f, 4.5f})
                    {
                        float const reach = role == FP::Role::Melee ? 5.0f : 15.0f;
                        Fight base = Base(role, reach, 0.0f, 0.0f);
                        base.f.speed = speed;
                        UnitOf(base, 1).x = 60.0f;
                        UnitOf(base, 1).y = 0.0f;
                        std::array<SR::Point, 3> const way{SR::Point{0.0f, 0.0f}, SR::Point{30.0f, bend},
                                                           SR::Point{58.0f, 0.0f}};
                        float const mid = 25.0f;
                        SR::Point const at{mid, bend * mid / 30.0f + off};
                        float const keep = radius + FP::DANGER_MARGIN_YARDS;
                        auto const check = [&](Trip const& t, bool ends, bool under, float sees)
                        {
                            ++trips;
                            waits += t.waited > 0;
                            crossings += t.enters;
                            Check(11, t.arrived, "the bot gets to its target");
                            Check(11, t.enters <= (ends ? 0 : 1), "one crossing at most, none of an area that ends");
                            Check(11, t.leaves <= t.enters + t.caught + (under ? 1 : 0),
                                  "one exit for each time inside");
                            Check(11, t.orders <= 3, "the path is not begun again and again");
                            Check(11, t.turns <= 1 || sees < NOWHERE, "it does not go to and fro");
                            Check(11, t.waited <= bound + 1, "it waits no longer than the bound");
                            Check(11, t.enters == 0 || t.waited >= bound - 1, "it goes in only after the bound");
                        };
                        // Between the bot and the target, from the start or as the bot comes
                        for (int from : {0, 10})
                            for (float sees : {55.0f, mid})
                            {
                                Ground g{at.x, at.y, radius, from, LASTS};
                                check(Play(base, way, &g, 1, sees), false, false, sees);
                                g.until = 40;
                                check(Play(base, way, &g, 1, sees), true, false, sees);
                            }
                        // Under the bot, alone and with one on the way behind it
                        std::array<Ground, 2> two{Ground{off * 0.5f, 0.5f, radius, 0, LASTS},
                                                  Ground{at.x + keep * 1.5f, at.y, radius, 0, LASTS}};
                        Trip const alone = Play(base, way, two.data(), 1, 55.0f);
                        check(alone, false, true, 55.0f);
                        two[0].until = 30;
                        check(Play(base, way, two.data(), 1, 55.0f), true, true, 55.0f);
                        two[1].until = 45;
                        check(Play(base, way, two.data(), 2, 55.0f), true, true, 55.0f);
                    }
    Check(11, waits > trips / 4 && crossings > trips / 10, "the trips wait and cross");
    if (!tally.quiet)
        std::printf("path trips: %ld, %ld with a wait, %ld crossings\n", trips, waits, crossings);

    // A wait ends when its target went elsewhere, and when its area grows no more; a new path is asked anew
    currentCase = "path-wait";
    Fight w = Base(FP::Role::Melee, 5.0f, 0.0f, 0.0f);
    UnitOf(w, 1).x = 30.0f;
    w.f.targetInSight = false;
    PutArea(w, 8.0f, 0.0f, 5.0f, 50.0f);
    w.f.way = {SR::Point{0.0f, 0.0f}, SR::Point{3.5f, 0.0f}};
    w.f.wayCount = 2;
    StepOut s;
    Step(w, s, false);
    Check(11, s.r.pathYields && w.memory.edge.waits && s.out.decision.move == SR::Move::Stand,
          "a path into an area stands at its edge");
    w.f.wayCount = 0;
    Fight moved = w;
    UnitOf(moved, 1).y = FP::WAY_MOVED_YARDS + 1.0f;
    Step(moved, s, false);
    Check(11, s.r.why == FP::Why::Path, "a target that went elsewhere: the path is asked anew");
    Fight gone = w;
    gone.areas[0].x = 0.0f;
    gone.areas[0].y = 9.0f;
    Step(gone, s, false);
    Check(11, s.r.why == FP::Why::Path, "the way is free: the path goes on");
    // Another target each second (a healer's patients) starts no new wait: the bound is the bot's
    Fight other = w;
    int held = 0;
    for (; held < 60; ++held)
    {
        other.f.targetId = held / 5 % 2 ? 8 : 9;
        other.f.wayCount = 0;
        Step(other, s, false);
        std::array<SR::Point, 2> const way{SR::Point{0.0f, 0.0f}, SR::Point{3.5f, 0.0f}};
        if (s.r.why == FP::Why::Path && !FP::PathWaits(other.memory, other.areas.data(), other.areaCount, way.data(),
                                                       way.size(), nullptr, other.f.nowMs))
            break;
        other.f.nowMs += 200;
    }
    Check(11, held >= 35 && held <= 41, "targets that change by turns do not make the wait longer");
    // The bot that crosses and cannot get on leaves the area after the time a crossing takes
    Fight stuck = w;
    stuck.f.x = 6.0f;
    stuck.memory.edge = FP::Edge{};
    stuck.memory.edge.crosses = true;
    int steps = 0;
    for (; steps < 60; ++steps)
    {
        stuck.f.nowMs += 200;
        Step(stuck, s, false);
        if (s.r.why == FP::Why::Entries)
            break;
    }
    Check(11, steps > 5 && steps < 20, "a crossing that gets nowhere ends, and the bot leaves the area");
}

// AX16: who moves the bot for a row, for each why and for a way that is closed
void GrantServed()
{
    currentCase = "grant-served";
    FP::RowStep step;
    Check(0, FP::MoverOf(false, step) == FP::Mover::Layer, "the first grant waits for a step");
    step.ran = true;
    step.held = true;
    step.why = FP::Why::Entries;
    Check(0, FP::MoverOf(false, step) == FP::Mover::Layer, "a row the step holds is served");
    step.closed = true;
    Check(0, FP::MoverOf(false, step) == FP::Mover::Path, "a held row without progress asks for a path");
    Check(0, FP::MoverOf(true, step) == FP::Mover::Layer, "a reach whose way is closed gets no path through keep-outs");
    step.casting = true;
    Check(0, FP::MoverOf(false, step) == FP::Mover::Layer, "no path breaks a cast");
    step = FP::RowStep{};
    step.ran = true;
    for (FP::Why const why : {FP::Why::Entries, FP::Why::Ended, FP::Why::CannotOrder, FP::Why::Path,
                              FP::Why::ForeignMove, FP::Why::ForeignStop})
    {
        step.why = why;
        Check(0, FP::MoverOf(false, step) == FP::Mover::Nobody, "a row the step has no entry for is not served");
        bool const path = why == FP::Why::Path || why == FP::Why::CannotOrder;
        Check(0, (FP::MoverOf(true, step) == FP::Mover::Path) == path, "the reach action orders the approach's path");
    }

    // The path to a row's point runs: the step leaves the bot to it, and an area still goes first
    Fight w = Base(FP::Role::Ranged, 30.0f, 3.0f, 0.0f);
    w.f.enemyId = 1;
    w.f.enemyReach = 10.0f;
    w.f.enemyCasts = true;
    StepOut s;
    Step(w, s, false);
    Check(0, s.r.why == FP::Why::Entries && Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0, "the back row is on");
    w.f.rowPath = true;
    Step(w, s, false);
    Check(0, s.r.why == FP::Why::Path && s.r.count == 0, "a row's path has the bot while it runs");
    PutArea(w, 3.0f, 0.0f, 5.0f, 100.0f);
    Step(w, s, false);
    Check(0, s.r.pathYields && Find(s, Rank::FightDanger, SR::Kind::FartherThan) >= 0, "a harmful area goes first");
}

// AX16: the point round the enemy, with a wall on one side
void RingPicks()
{
    currentCase = "ring-picks";
    Fight w = Base(FP::Role::Ranged, 30.0f, 3.0f, 0.0f);
    w.wall = true;
    w.wallA = {5.0f, -20.0f};
    w.wallB = {5.0f, 2.5f};
    SR::Point const bot{w.f.x, w.f.y};
    int asked = 0;
    auto const walks = [&](SR::Point at)
    {
        ++asked;
        SR::Point const way = SR::Sub(at, bot);
        float const yards = SR::Length(way);
        return SR::Passes(GroundOf(w, std::atan2(way.y, way.x), yards), yards);
    };
    float const half = 12.0f * std::sqrt(0.5f);
    SR::Point at;
    Check(0,
          FP::RingPick(bot, {0.0f, 0.0f}, 10.0f, {0.0f, 0.0f}, 30.0f, walks, at) && std::fabs(at.x - half) < 0.01f &&
              std::fabs(at.y - half) < 0.01f && asked == 2,
          "the nearest point the wall leaves open");
    // Its target stands to the south, so the point to the north is out of its own reach
    Check(0,
          FP::RingPick(bot, {0.0f, 0.0f}, 10.0f, {0.0f, -10.0f}, 18.0f, walks, at) && std::fabs(at.x) < 0.01f &&
              std::fabs(at.y + 12.0f) < 0.01f,
          "the point lies within the bot's own reach");
    asked = 0;
    Check(0, !FP::RingPick(bot, {0.0f, 0.0f}, 10.0f, {0.0f, 0.0f}, 11.0f, walks, at) && !asked,
          "no point in its own reach: no path search, and none found");
    Check(0,
          !FP::RingPick(
              bot, {0.0f, 0.0f}, 10.0f, {0.0f, 0.0f}, 30.0f, [](SR::Point) { return false; }, at),
          "no reachable point: none found");
}

// AX16: the path to a row's point keeps out of a creature that is not in the fight
void RowWays()
{
    currentCase = "row-ways";
    Fight w = Base(FP::Role::Ranged, 30.0f, 3.0f, 0.0f);
    Put(w, Creature(2, 15.0f, 0.0f, 6.0f), false);
    w.f.units = w.units.data();
    w.f.unitCount = w.unitCount;
    w.f.fightsUs = w.fightsUs.data();
    std::array<SR::Point, 2> const into{SR::Point{3.0f, 0.0f}, SR::Point{12.0f, 0.0f}};
    std::array<SR::Point, 3> const past{SR::Point{3.0f, 0.0f}, SR::Point{15.0f, 1.0f}, SR::Point{27.0f, 0.0f}};
    std::array<SR::Point, 2> const off{SR::Point{3.0f, 0.0f}, SR::Point{-12.0f, 0.0f}};
    std::array<SR::Point, 2> const out{SR::Point{12.0f, 0.0f}, SR::Point{-12.0f, 0.0f}};
    Check(0, FP::WayWakes(w.f, into.data(), into.size()), "a path that ends in an idle creature's reach is refused");
    Check(0, FP::WayWakes(w.f, past.data(), past.size()), "... and one that leads through it");
    Check(0, !FP::WayWakes(w.f, off.data(), off.size()), "a path away from it, past the target, is taken");
    Check(0, !FP::WayWakes(w.f, out.data(), out.size()), "... and one that leads out of its reach");
    Fight fought = Base(FP::Role::Ranged, 30.0f, 3.0f, 0.0f);
    Put(fought, Creature(2, 15.0f, 0.0f, 6.0f), true);
    fought.f.units = fought.units.data();
    fought.f.unitCount = fought.unitCount;
    fought.f.fightsUs = fought.fightsUs.data();
    Check(0, !FP::WayWakes(fought.f, into.data(), into.size()), "a creature in the fight shuts no path");
}

// BE2a: who came into an idle creature's circle, and that it joined, once per creature and fight
void WakeRows()
{
    currentCase = "wake-rows";
    FP::WakeMemory memory;
    FP::WakeList list;
    // The circle round unit 2 at (30, 0): its reach 6 and the margin 3; the bot's target is unit 1
    auto const look = [&](float x, bool ours, std::uint64_t target = 1)
    {
        Fight w = Base(FP::Role::Ranged, 30.0f, x, 0.0f);
        Put(w, Creature(2, 30.0f, 0.0f, 6.0f), ours);
        w.f.targetId = target;
        w.f.units = w.units.data();
        w.f.unitCount = w.unitCount;
        w.f.fightsUs = w.fightsUs.data();
        return FP::TakeWakes(w.f, memory, list);
    };
    auto const said = [&](std::size_t count, std::initializer_list<FP::WakeWord> words)
    {
        return count == words.size() &&
               std::equal(words.begin(), words.end(), list.begin(),
                          [](FP::WakeWord word, FP::Wake const& one) { return word == one.word; });
    };
    Check(0, said(look(10.0f, false), {}), "a bot outside the circle tells nothing");
    Check(0, said(look(21.5f, false), {}), "... nor one on its edge, where the layer's steps end");
    Check(0, said(look(23.0f, false), {FP::WakeWord::Came}), "a bot that comes in is told");
    Check(0, said(look(24.0f, false), {}), "... once");
    Check(0, said(look(10.0f, false), {}) && said(look(23.0f, false), {}), "... also when it leaves and comes back");
    Check(0, said(look(23.0f, true), {FP::WakeWord::Joined}), "the creature's joining is told");
    Check(0, said(look(23.0f, true), {}) && said(look(23.0f, false), {}) && said(look(23.0f, true), {}), "... once");
    memory = {};
    Check(0, said(look(23.0f, false), {FP::WakeWord::Inside}), "a fight that begins in the circle says so");
    memory = {};
    look(20.0f, false);
    Check(0, said(look(22.0f, true), {FP::WakeWord::Came, FP::WakeWord::Joined}),
          "a creature that joins between two looks has both rows");
    memory = {};
    look(5.0f, false);
    Check(0, said(look(5.0f, true), {FP::WakeWord::Joined}), "one called from afar has no row of the bot's coming");
    memory = {};
    look(10.0f, false, 2);
    Check(0, said(look(23.0f, false, 2), {}) && said(look(23.0f, true, 2), {FP::WakeWord::Chosen}),
          "the bot's own choice is no waking");
    memory = {};
    Check(0, said(look(23.0f, true), {}) && said(look(24.0f, true), {}), "a creature never seen idle tells nothing");
}

void FlatReaches()
{
    currentCase = "flat-reach";
    Check(0, std::fabs(FP::FlatReach(28.5f, 19.0f, 0.0f, 0.45f) - 47.05f) < 0.001f, "a reach adds both bodies");
    Check(0, std::fabs(FP::FlatReach(4.0f, 1.0f, 3.0f, 0.5f) - 3.5f) < 0.001f, "a height shortens it");
    Check(0, FP::FlatReach(4.0f, 1.0f, 6.0f, 0.5f) == 0.5f, "a height it cannot bridge leaves the margin");
}

// WM12b: in water the yards to the target and to the enemy the bot backs from are those in space
void InSpace()
{
    currentCase = "in-space";
    StepOut s;
    auto const melee = [&](float z, bool inSpace)
    {
        Fight w = Base(FP::Role::Melee, 5.0f, 3.0f, 0.0f);
        w.f.reachMelee = true;
        w.f.inSpace = inSpace;
        UnitOf(w, 1).z = z;
        Step(w, s, false);
        return s.r;
    };
    Check(0, melee(-10.0f, false).inReach, "on land the reach is flat, its height is the caller's");
    FP::Result const deep = melee(-10.0f, true);
    Check(0, deep.why == FP::Why::Entries && !deep.inReach && deep.walkFirst,
          "over a target deep under it a melee bot is out of reach: the layer takes it down, before any cast");
    Check(0, melee(-3.9f, true).inReach && !melee(-4.1f, true).inReach, "the reach is a sphere");
    Check(0, melee(-41.0f, true).why == FP::Why::Path, "farther down than 40 yd the approach is a path");

    auto const backs = [&](float x, float z, float reach)
    {
        Fight w = Base(FP::Role::Ranged, reach, x, 0.0f);
        w.f.inSpace = true;
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        w.f.enemyMoves = false;
        SR::Unit& enemy = UnitOf(w, 1);
        enemy.targetsBot = true;
        enemy.allowedSpeed = 0.0f;
        enemy.z = z;
        Step(w, s, false);
        return s.r.memory.back.yards;
    };
    float const level = backs(4.0f, 0.0f, 30.0f);
    Check(0, level > 5.0f, "from a held enemy beside it a caster steps back");
    Check(0, backs(4.0f, -20.0f, 30.0f) == 0.0f, "not from one 20 yd under it");
    Check(0, std::fabs(backs(0.0f, -4.0f, 30.0f) - level) < 0.01f, "from one straight under it as from one beside it");
    float const shortReach = backs(0.0f, -4.0f, 8.0f);
    Check(0, shortReach > 5.0f && shortReach <= 8.0f, "and no farther than its own reach in space");
}

void HandMade()
{
    GrantServed();
    RingPicks();
    RowWays();
    WakeRows();
    FlatReaches();
    InSpace();
    ForeignMoves();
    KeepLow();
    CastHolds();
    Ends();
    InReachStands();
    Areas();
    AreaRules();
    PlaceTries();
    PlaceHealer();
    Hidden();
    PlaceYields();
    BackGains();
    BackSlows();
    BackCounts();
    BackBlind();
    PlaceBackFacts();
    BackPicks();
    Leaps();
    ChaseLate();
    HardFights();
    ReachKinds();
    WalkFirst();
    StepFirst();
    StepFirstPlayed();
    KiteExamples();
    KiteGlobal();
    KiteStates();
    KitePlayed();
    PathAreas();
    PathTrips();
    Full();
}

// The design's table: one wrong rule per invariant, each caught by its invariant in the hand cases or the fights
struct MutantRow
{
    FP::Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 69> MUTANTS{{
    {FP::Mutant::RefusesForeign, "refuses a movement that is not the layer's", 1},
    {FP::Mutant::KeepOutsAlone, "tests each keep-out alone", 2},
    {FP::Mutant::HoldBelowReach, "holds the cast below the reach", 3},
    {FP::Mutant::RowOutlivesTarget, "keeps a row past its target", 4},
    {FP::Mutant::ReachOutOnly, "knows the reach only while out of reach", 5},
    {FP::Mutant::FixedStep, "steps a fixed 5 yd out of an area", 6},
    {FP::Mutant::LatchOutlivesTarget, "keeps the place and back rows past their target", 4},
    {FP::Mutant::PlaceTouchesTarget, "lets the place reach the target's centre", 0},
    {FP::Mutant::PlaceOutlivesForeign, "keeps the place row past a point move of other code", 1},
    {FP::Mutant::AreasFirstOnly, "keeps only the first area a search found", 6},
    {FP::Mutant::GateIgnoresAreas, "runs Fight's rule without regard to the areas", 0},
    {FP::Mutant::SearchEndsWithHarm, "stops searching when the harm stops", 0},
    {FP::Mutant::UnknownDpsZero, "reads an unknown damage as none", 0},
    {FP::Mutant::ExtraReachOutlivesNode, "keeps an extra role's reach past its node", 4},
    {FP::Mutant::WalkFirstOff, "never walks first", 0},
    {FP::Mutant::WalkFirstAnyReach, "walks first to any reach", 0},
    {FP::Mutant::WalkFirstForever, "walks first without end", 0},
    {FP::Mutant::WalkClockUnderHold, "runs the walk's clock under a cast's hold", 0},
    {FP::Mutant::ReachTakesOtherKind, "lets a reach grant take another kind's reach and anchor", 7},
    {FP::Mutant::BackIgnoresCast, "does not back from an enemy that casts", 8},
    {FP::Mutant::BackIgnoresDistance, "does not back while a row needs distance", 8},
    {FP::Mutant::BackWithoutGain, "backs from an enemy it gains nothing on", 8},
    {FP::Mutant::RefusalAlwaysHolds, "holds the bot after every refused cast", 9},
    {FP::Mutant::StepFirstForever, "lets a step keep the casts back without end", 9},
    {FP::Mutant::StepFirstAnyRow, "lets a step for any row go before a cast", 9},
    {FP::Mutant::DangerStepStops, "lets a class action stop a step out of a danger", 9},
    {FP::Mutant::StepEndRestarts, "restarts the casts' clock at a step's end", 9},
    {FP::Mutant::BackTrustsRoot, "counts on a root to hold through the cast", 10},
    {FP::Mutant::BackWalksAlone, "reckons a step as if the enemy did not follow", 10},
    {FP::Mutant::BackIgnoresPays, "steps from a slowed enemy though it does not pay", 10},
    {FP::Mutant::BackIgnoresHard, "never steps for a hard fight's sake", 10},
    {FP::Mutant::BackHardSkipsLimits, "lets a hard fight skip the limits", 10},
    {FP::Mutant::BackLongFromCreatures, "takes the longest step from a creature too", 10},
    {FP::Mutant::BackEndsInReach, "takes the longest step though it ends in the enemy's reach", 10},
    {FP::Mutant::BackIgnoresStep, "does not bound the yards of a step", 10},
    {FP::Mutant::BackIgnoresReach, "steps out of its own reach", 10},
    {FP::Mutant::BackIgnoresWait, "walks longer than the casts wait", 10},
    {FP::Mutant::BackIgnoresSlowEnd, "does not ask when the slow ends", 10},
    {FP::Mutant::BackSlowNeverLands, "an in-flight slow never ends", 10},
    {FP::Mutant::BackShortensMoving, "shortens a step from an enemy that follows", 10},
    {FP::Mutant::BackOutlivesArrival, "leaves the row on once the step arrived", 10},
    {FP::Mutant::BackStandsInGlobal, "ends a step while the global cooldown lets no cast begin", 10},
    {FP::Mutant::BackGlobalForever, "goes on as long as instants keep the global cooldown running", 10},
    {FP::Mutant::BackGlobalSkipsLimits, "goes on out of its own reach", 10},
    {FP::Mutant::BackJudgesAgain, "judges a step under way anew", 10},
    {FP::Mutant::BackNoPause, "leaves no cast between two steps", 10},
    {FP::Mutant::BackTurnsWithPath, "takes turns with the path to its target's sight", 8},
    {FP::Mutant::PathBeforeDanger, "answers a path before it asks for harmful areas", 11},
    {FP::Mutant::PathNeverWaits, "lets a path go into an area without a wait", 11},
    {FP::Mutant::PathWaitsForever, "waits at an area's edge without end", 11},
    {FP::Mutant::CrossingTurnsBack, "turns back halfway through an area", 11},
    {FP::Mutant::BackTargetOnly, "keeps out of the target's reach only", 12},
    {FP::Mutant::BackFromAnybodys, "backs from an enemy that another unit holds", 12},
    {FP::Mutant::BackFromCasters, "backs from a caster as from a melee attacker", 12},
    {FP::Mutant::LeapsAnywhere, "leaps from the target out of the bot's own reach", 12},
    {FP::Mutant::HardOnlyJudged, "knows a hard fight only by its forecast", 13},
    {FP::Mutant::HardByUnseen, "counts a player the bot does not perceive", 13},
    {FP::Mutant::ReachWhileHidden, "walks a bot behind cover back into sight", 14},
    {FP::Mutant::HoldsWhileHidden, "stops a bot on its way behind cover", 14},
    {FP::Mutant::StepOutStaysStruck, "begins no step back on a step out", 14},
    {FP::Mutant::PlaceForgetsHealer, "goes behind the target out of its healer's sight", 0},
    {FP::Mutant::PlaceNeedsHealer, "leaves the place though the healer does not see it anyway", 0},
    {FP::Mutant::PlaceAsksEachStep, "asks for the healer's sight in each step", 0},
    {FP::Mutant::AlwaysServed, "counts every grant as served", 0},
    {FP::Mutant::RingIgnoresReach, "leaves the enemy's reach out of its own", 0},
    {FP::Mutant::RowWayWakes, "leads a row's path into an idle creature's reach", 0},
    {FP::Mutant::FlatInWater, "measures flat in water too", 0},
    {FP::Mutant::WakeToldAgain, "tells a circle at every look", 0},
    {FP::Mutant::WakeMissesJoin, "misses a bot that woke a creature between two looks", 0},
}};

void Mutants()
{
    for (MutantRow const& row : MUTANTS)
    {
        Tally const kept = tally;
        tally = Tally{};
        tally.quiet = true;
        FP::mutant = row.mutant;
        HandMade();
        long const hand = tally.failedBy[row.invariant];
        Search(MUTANT_FIGHTS, false);
        FP::mutant = FP::Mutant::None;
        Tally const found = tally;
        tally = kept;
        currentCase = "mutants";
        bool const caught = found.failedBy[row.invariant] > 0;
        std::printf(
            "mutant \"%s\": %s by I-FP%d (%ld failing checks: %ld hand-made, %ld generated; failing "
            "invariants:",
            row.rule, caught ? "caught" : "NOT caught", row.invariant, found.failedBy[row.invariant], hand,
            found.failedBy[row.invariant] - hand);
        for (int i = 0; i <= INVARIANTS; ++i)
            if (found.failedBy[i])
                std::printf(" %d", i);
        std::printf(")\n");
        Check(0, caught, "a wrong rule went uncaught");
    }
}

void Timing()
{
    currentCase = "timing";
    Fight w = FullPicture();
    w.unitCount = SR::UNITS_MAX - 6;
    for (std::size_t u = 1; u < w.unitCount; u += 2)
        w.fightsUs[u] = false;
    w.f.units = w.units.data();
    w.f.unitCount = w.unitCount;
    w.f.fightsUs = w.fightsUs.data();
    w.f.areas = w.areas.data();
    w.f.areaCount = w.areaCount;
    std::array<SR::Entry, SR::LIST_MAX> entries{};
    constexpr int calls = 100000;
    FP::Result last;
    std::size_t sink = 0;
    auto const start = std::chrono::steady_clock::now();
    for (int i = 0; i < calls; ++i)
    {
        w.f.nowMs = 1000 + static_cast<std::uint32_t>(i);
        last = FP::Entries(w.f, w.memory, entries.data(), entries.size());
        sink += last.count;
    }
    double const us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / calls;
    std::printf("time per call at the largest picture (%zu units, %zu areas, %zu entries, %u lifted): %.2f us%s\n",
                w.unitCount, w.areaCount, last.count, static_cast<unsigned>(last.lifted), us, sink ? "" : ".");
    // VP2: the same picture with the target out of sight: a path with no area near, and an area that goes before it
    w.f.casting = false;
    w.f.targetInSight = false;
    for (std::size_t areas : {std::size_t{0}, w.areaCount})
    {
        w.f.areaCount = areas;
        auto const begin = std::chrono::steady_clock::now();
        for (int i = 0; i < calls; ++i)
        {
            w.f.nowMs = 1000 + static_cast<std::uint32_t>(i % 1000);
            last = FP::Entries(w.f, w.memory, entries.data(), entries.size());
            sink += last.count + static_cast<std::size_t>(last.why);
        }
        double const each =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count() / calls;
        std::printf("time per call, target out of sight, %zu areas (%zu entries): %.2f us%s\n", areas, last.count, each,
                    sink ? "" : ".");
    }
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 2 && std::strcmp(argv[1], "trace") == 0)
    {
        tracing = true;
        Calm calm;
        RunFight(static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10)), calm);
        return 0;
    }
    Ranks();
    HandMade();
    Tally const hand = tally;
    std::printf(
        "kite: %ld whole steps, %ld shortened, %ld refused, %ld unsure; played: %ld steps, %ld arrived, %ld "
        "covering a cast\n",
        kites.whole, kites.shortened, kites.refused, kites.unsure, played.steps, played.arrived, played.covered);
    Check(0, kites.whole > 100 && kites.shortened > 100 && played.covered > 100, "the kite cases reach every branch");
    Search(FIGHTS, true);
    Mutants();
    for (int i = 1; i <= INVARIANTS; ++i)
    {
        std::printf("I-FP%d: %ld checks passed (%ld hand-made), %ld failed\n", i, tally.passedBy[i], hand.passedBy[i],
                    tally.failedBy[i]);
        currentCase = "invariants";
        Check(0, hand.passedBy[i] > 0, "an invariant has no passing case of its own");
    }
    Timing();
    std::printf("fight-place: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
