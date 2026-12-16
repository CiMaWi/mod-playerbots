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
// broken the bot stands, I-FP6 a step out of an area ends outside it and in no other known one. Invariant 0 is a case's
// own expectation. Then the time per call at the largest picture.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "FightPlaceRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

namespace
{
namespace FP = FightPlaceRules;
namespace SR = SteeringRules;
using Steering::Rank;
using Steering::RankValue;

constexpr int INVARIANTS = 6;

struct Tally
{
    long passed = 0;
    long failed = 0;
    std::array<long, INVARIANTS + 1> passedBy{};
    std::array<long, INVARIANTS + 1> failedBy{};
};

Tally tally;
char const* currentCase = "";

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
    std::printf("FAIL %s%d: %s (case %s)\n", invariant ? "I-FP" : "invariant ", invariant, what, currentCase);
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
        float const bx = w.f.x;
        float const by = w.f.y;
        s.out = SR::Decide(in,
                           [bx, by](float angle, float yards)
                           {
                               SR::GroundAnswer answer;
                               answer.status = SR::Ground::Floor;
                               answer.reached = yards;
                               answer.endX = bx + std::cos(angle) * yards;
                               answer.endY = by + std::sin(angle) * yards;
                               return answer;
                           });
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
// the entries leave above FightReach (FightDanger's rows, and each layer default not dropped or ranked below it)
bool ReachOpen(Fight& w, StepOut const& s)
{
    SR::Unit const& target = UnitOf(w, w.f.targetId);
    float const reach = w.f.reach;
    for (float gx = -reach; gx <= reach; gx += 0.25f)
        for (float gy = -reach; gy <= reach; gy += 0.25f)
        {
            if (gx * gx + gy * gy > reach * reach)
                continue;
            SR::Point const at{target.x + gx, target.y + gy};
            bool open = true;
            for (std::size_t i = 0; open && i < s.r.count; ++i)
            {
                SR::Entry const& e = s.entries[i];
                if (e.kind == SR::Kind::FartherThan && e.rank < RankValue(Rank::FightReach) &&
                    e.anchor == SR::Anchor::Point)
                    open = std::hypot(at.x - e.x, at.y - e.y) >= e.range;
            }
            for (std::size_t u = 0; open && u < w.unitCount; ++u)
            {
                SR::Point centre;
                float radius = 0.0f;
                if (!SR::KeepOutOf(w.units[u], w.f.petYards, centre, radius))
                    continue;
                int const drop = FindUnit(s, w.units[u].id, SR::Kind::DefaultDrop);
                int const low = FindUnit(s, w.units[u].id, SR::Kind::DefaultRank);
                if (drop >= 0 || (low >= 0 && s.entries[low].rank > RankValue(Rank::FightReach)))
                    continue;
                open = std::hypot(at.x - centre.x, at.y - centre.y) >= radius;
            }
            if (open)
                return true;
        }
    return false;
}

// FP5: the rank table in the design's order, the wake between the hold and the default
void Ranks()
{
    currentCase = "ranks";
    constexpr std::array<Rank, 16> order{
        Rank::TestKeepOut,    Rank::TestHoldStill, Rank::FightDanger,  Rank::FightHold,
        Rank::DefaultKeepOut, Rank::FlightHome,    Rank::FlightReach,  Rank::FlightTrail,
        Rank::Recover,        Rank::FightReach,    Rank::FightKeepLow, Rank::FightPlace,
        Rank::FightBack,      Rank::TestBand,      Rank::TestPlace,    Rank::Walk};
    bool inOrder = true;
    for (std::size_t i = 0; i < order.size(); ++i)
        inOrder = inOrder && RankValue(order[i]) == i;
    Check(0, inOrder && RankValue(Rank::Count) == order.size(), "the ranks are FP5's, in its order");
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
}

// I-FP2: three creatures not in the fight whose keep-outs close the target's reach region together, none alone; a
// creature fighting the group with its home on the way. The nearest is lifted, the bot reaches the target and passes
// none of the others' keep-outs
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
    Check(0, FindUnit(s, 20, SR::Kind::DefaultDrop) >= 0, "a creature fighting the group has its default dropped");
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
    enemy.allowedSpeed = 3.5f;
    Put(w, enemy, true);
    w.f.enemyId = 2;
    w.f.enemyReach = 5.0f;
    bool inReach = true;
    bool backs = false;
    for (int step = 0; step < 30; ++step)
    {
        Step(w, s);
        backs = backs || (Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0 && s.out.decision.move == SR::Move::Go);
        inReach = inReach && ToUnit(w, 1) <= w.f.reach + 0.05f;
    }
    Check(5, backs && inReach, "a healer backs from a slow enemy only inside its reach of the patient");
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
    w.f.x = -2.5f;
    w.f.y = 0.0f;
    Step(w, s, false);
    Check(0, Find(s, Rank::FightPlace, SR::Kind::Within) >= 0 && !w.memory.trying && w.memory.failed == 0,
          "then it is on again, and a bot in its place ends the tries");
    w = Base(FP::Role::Tank, 5.0f, 3.0f, 0.0f);
    w.f.placeWanted = true;
    w.f.groupAngle = 0.0f;
    for (int step = 0; step < 30; ++step)
        Step(w, s);
    Check(0, w.f.x < -0.5f && ToUnit(w, 1) <= w.f.reach, "a tank goes to the side away from its group");
}

// FightBack gains only while the enemy is slower than the bot or after another unit
void BackGains()
{
    currentCase = "back-gains";
    StepOut s;
    for (int kind = 0; kind < 4; ++kind)
    {
        Fight w = Base(FP::Role::Ranged, 30.0f, 4.0f, 0.0f);
        w.f.enemyId = 1;
        w.f.enemyReach = 5.0f;
        SR::Unit& enemy = UnitOf(w, 1);
        enemy.targetsBot = kind != 3;
        enemy.allowedSpeed = kind == 0 ? 7.0f : kind == 1 ? 4.0f : kind == 2 ? 0.0f : 7.0f;
        Step(w, s, false);
        bool const on = Find(s, Rank::FightBack, SR::Kind::FartherThan) >= 0;
        Check(0, on == (kind != 0), "no back from an equal chaser; back from a slowed, held or busy enemy");
    }
}

// The largest picture: UNITS_MAX creatures fighting the group, three areas, a cast, the place. The rows come first;
// what finds no room is the farthest units' drops, counted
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
        SR::Unit unit = Creature(1 + i, std::cos(angle) * yards, std::sin(angle) * yards, 8.0f);
        unit.state = SR::UnitState::FightsOther;
        Put(w, unit, true);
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
}
}  // namespace

int main()
{
    Ranks();
    ForeignMoves();
    KeepLow();
    CastHolds();
    Ends();
    InReachStands();
    Areas();
    PlaceTries();
    BackGains();
    Full();
    for (int i = 1; i <= INVARIANTS; ++i)
    {
        std::printf("I-FP%d: %ld checks passed, %ld failed\n", i, tally.passedBy[i], tally.failedBy[i]);
        currentCase = "invariants";
        Check(0, tally.passedBy[i] > 0, "an invariant has no passing case of its own");
    }
    Timing();
    std::printf("fight-place: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
