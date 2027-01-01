/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The rule of movement in a fight (src/Ai/Awareness/FightShiftRules.h; awareness-4 INTERFACE.md §1, AU11), against the
// interface's thirteen invariants:
//  1 pure: the same facts, state and answers give the same rows and state; no engine include (this file compiles)
//  2 no cause near and no lead running: no row
//  3 no pull: no point, way or step of a lead enters a creature's keep-out that standing would not have entered, and no
//    enemy's place at the point brings a creature that would assist it within the call radius
//  4 a creature on a path is never a cause
//  5 every point is walkable, and clear, in view and in sight, or on the way the bot came, that only when no clear
//    point passed; no nearer clear point passed
//  6 every entry ends, every lead ends within its bound, at most SHIFTS_PER_FIGHT leads a fight
//  7 no lead goes back into the reach or the call of a creature an earlier lead of the fight left
//  8 every enemy's place at the point is within the leash less its margin of its home
//  9 no lead begins while the bot casts, and the bot stands through its own cast; one that casts without a pause steps
//    at its first cast's end; a melee bot's cast waits while a lead is due, LEAD_DUE_MS at most
// 10 a drop for every unit that fights the bot whenever there is a row; no lead without such a unit, nor while the
//    attacked unit fights somebody else
// 11 no lead begins while a unit that fights the bot attacks from range or casts
// 12 through SteeringRules::Decide the shift wins against the reach and loses against the default keep-out, a flight
//    and recovery
// 13 a cast waits for a step at most STEP_FIRST_MS and FP5's hold (the pure function: fight-place-selftest.cpp)
// Hand-made cases first, then generated fights: seeded worlds of wanderers, patrols, camps at the enemy, creatures of
// other factions, walls, hedges, holes, slopes and ledges, crowded pictures, bots with and without a way back, melee
// and ranged enemies, casts, fights in which nobody is on the bot, foreign moves, deaths and flights, played in 0.2 s
// steps with the fight source's own rule and Decide. The test measures the world by its own geometry. Then wrong
// rules, each caught by the invariant it breaks. `trace <seed>` prints one fight.

#define FIGHT_PLACE_RULES_MUTANTS
#define FIGHT_SHIFT_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "FightPlaceRules.h"
#include "FightShiftRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

namespace
{
namespace AR = AwarenessRules;
namespace FP = FightPlaceRules;
namespace FS = FightShiftRules;
namespace SR = SteeringRules;
using Steering::Rank;
using Steering::RankValue;

constexpr int INVARIANTS = 13;
constexpr int FIGHTS = 6000;
constexpr int MUTANT_FIGHTS = 1500;
constexpr int FIGHT_STEPS = 150;  // 30 s
constexpr std::uint32_t STEP_MS = 200;
constexpr std::uint32_t LAPSE_MS = 1000;  // the layer's RENEW_LAPSE_MS
constexpr float NEAR_YARDS = 50.0f;
constexpr float EPS = 0.02f;
// The measures' slack: positive while they convict a point the rule took, negative while they acquit one it refused
float slack = EPS;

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
bool tracing = false;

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
    std::printf("FAIL invariant %d: %s (case %s, seed %u, step %d)\n", invariant, what, currentCase, currentSeed,
                currentStep);
}

struct Generator
{
    explicit Generator(std::uint32_t seed) : state(seed * 2654435761u + 1u)
    {
        if (!state)
            state = 1u;
        for (int i = 0; i < 4; ++i)
            Next();
    }

    std::uint32_t state;

    std::uint32_t Next()
    {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return state;
    }

    float Range(float low, float high) { return low + (high - low) * static_cast<float>(Next() % 10001) / 10000.0f; }
    bool Chance(float share) { return Range(0.0f, 1.0f) < share; }
};

struct Wall
{
    SR::Point a;
    SR::Point b;
    bool ground = true;  // stops a walk
    bool sight = true;   // stops sight
};

struct Hole
{
    SR::Point at;
    float radius = 0.0f;
};

struct Sim
{
    SR::Unit unit;
    FS::UnitFacts more;
    int faction = 1;
    float pace = 2.5f;  // out of a fight
    bool wanders = false;
    bool closes = false;     // a caster that closes in between its casts
    bool sometimes = false;  // a melee enemy that casts now and then
    float heading = 0.0f;
    std::uint32_t turnMs = 0;
    std::uint32_t callMs = 0;
    std::uint32_t castEndMs = 0;
    std::uint32_t castNextMs = 0;
    bool joined = false;
};

struct World
{
    std::uint32_t now = 100000;
    std::vector<Sim> sims;
    std::vector<Wall> walls;
    std::vector<Hole> holes;
    float slope = 0.0f;
    bool groundHidden = false;  // the bot sees no ground
    // The bot
    float x = 0.0f;
    float y = 0.0f;
    float facing = 0.0f;
    float speed = 7.0f;
    float petYards = 0.0f;
    FP::Role role = FP::Role::Melee;
    float reach = 5.0f;
    std::uint64_t attackId = 1;
    std::uint64_t targetId = 1;
    std::uint32_t castEndMs = 0;
    std::uint32_t castNextMs = 0;
    std::uint32_t foreignEndMs = 0;
    float foreignAngle = 0.0f;
    bool inFight = true;
    bool flees = false;
    bool allowBack = false;
    std::uint32_t sinceMoveRefusedMs = FP::NEVER_MS;
    // The pictures
    std::size_t nearMax = SR::UNITS_MAX;
    bool showsDead = false;
    AR::Trail trail;
    AR::Picture picture;
    std::uint32_t pictureMs = 0;
    bool pictureBuilt = false;
    // Memories
    FP::Memory fightMemory;
    SR::Memory steer;
    FS::State state;
    SR::List list;
    // What the last step gave
    std::vector<SR::Unit> units;
    std::vector<FS::UnitFacts> more;
    FS::Facts facts;
    FS::Result shift;
    std::array<SR::Entry, FS::ROWS_MAX> rows{};
    FP::Result fight;
    SR::Decision decision;
};

float Height(World const& w, float x) { return w.slope * x; }
float Dist(float ax, float ay, float bx, float by) { return std::hypot(ax - bx, ay - by); }
float Dist(SR::Point a, SR::Point b) { return std::hypot(a.x - b.x, a.y - b.y); }

bool Crosses(SR::Point a, SR::Point b, SR::Point c, SR::Point d)
{
    auto const side = [](SR::Point p, SR::Point q, SR::Point r)
    { return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x); };
    return side(a, b, c) * side(a, b, d) <= 0.0f && side(c, d, a) * side(c, d, b) <= 0.0f && Dist(a, b) > 0.0f;
}

bool SimSight(World const& w, SR::Point a, SR::Point b)
{
    return std::none_of(w.walls.begin(), w.walls.end(),
                        [&](Wall const& wall) { return wall.sight && Crosses(a, b, wall.a, wall.b); });
}

bool Walkable(World const& w, SR::Point a, SR::Point b)
{
    for (Wall const& wall : w.walls)
        if (wall.ground && Crosses(a, b, wall.a, wall.b))
            return false;
    for (Hole const& hole : w.holes)
        if (AR::SegmentDistance(a.x, a.y, b.x, b.y, hole.at.x, hole.at.y) < hole.radius)
            return false;
    return true;
}

Sim const* SimOf(World const& w, std::uint64_t id)
{
    for (Sim const& sim : w.sims)
        if (sim.unit.id == id)
            return &sim;
    return nullptr;
}

bool Answers(World const& w, std::uint64_t enemy, std::uint64_t creature)
{
    Sim const* const a = SimOf(w, enemy);
    Sim const* const b = SimOf(w, creature);
    return a && b && a->more.creature && b->more.hostile && a->faction == b->faction;
}

struct WorldAsks
{
    World const& w;
    mutable int asked = 0;

    AR::WalkAnswer Ground(SR::Point to) const
    {
        ++asked;
        AR::WalkAnswer answer;
        answer.tested = true;
        answer.walk = Walkable(w, SR::Point{w.x, w.y}, to) ? AR::Walk::Yes : AR::Walk::No;
        answer.z = Height(w, to.x);
        return answer;
    }
    bool SeesGround(SR::Point to, float) const
    {
        ++asked;
        return !w.groundHidden && SimSight(w, SR::Point{w.x, w.y}, to);
    }
    bool Answers(std::uint64_t enemy, std::uint64_t creature) const { return ::Answers(w, enemy, creature); }
    bool Sees(SR::Point place, float, std::uint64_t creature) const
    {
        ++asked;
        Sim const* const sim = SimOf(w, creature);
        return sim && SimSight(w, place, SR::Point{sim->unit.x, sim->unit.y});
    }
    bool Died(std::uint64_t enemy) const
    {
        Sim const* const sim = SimOf(w, enemy);
        return !sim || sim->more.dead;
    }
    AR::Picture const* Look() const { return &w.picture; }
    bool SeesTarget() const
    {
        Sim const* const sim = SimOf(w, w.targetId);
        return sim && SimSight(w, SR::Point{w.x, w.y}, SR::Point{sim->unit.x, sim->unit.y});
    }
};

bool OnBot(Sim const& sim)
{
    return !sim.more.dead && sim.unit.side == SR::Side::Enemy &&
           (sim.unit.targetsBot || sim.unit.state == SR::UnitState::FightsBot);
}
bool Free(Sim const& sim)
{
    return !sim.more.dead && sim.unit.side == SR::Side::Enemy && sim.more.creature &&
           sim.unit.state == SR::UnitState::Free && !sim.unit.targetsBot;
}

float Radius(World const& w, Sim const& sim) { return sim.unit.aggroReach + SR::AGGRO_MARGIN_YARDS + w.petYards; }

// --- The world's picture for the rules --------------------------------------------------------------------------

void Senses(World& w)
{
    float const z = Height(w, w.x);
    for (Sim& sim : w.sims)
    {
        sim.unit.heightToBot = std::fabs(sim.unit.z - z);
        bool const sees = SimSight(w, SR::Point{sim.unit.x, sim.unit.y}, SR::Point{w.x, w.y});
        sim.unit.unseenSeconds = sees ? 0.0f : sim.unit.inSight ? 0.2f : sim.unit.unseenSeconds + 0.2f;
        sim.unit.inSight = sees;
    }
}

std::vector<Sim const*> Nearest(World const& w, float yards)
{
    std::vector<Sim const*> near;
    for (Sim const& sim : w.sims)
        if ((!sim.more.dead || w.showsDead) && Dist(sim.unit.x, sim.unit.y, w.x, w.y) <= yards)
            near.push_back(&sim);
    std::stable_sort(near.begin(), near.end(), [&w](Sim const* a, Sim const* b)
                     { return Dist(a->unit.x, a->unit.y, w.x, w.y) < Dist(b->unit.x, b->unit.y, w.x, w.y); });
    return near;
}

void BuildPicture(World& w)
{
    if (w.pictureBuilt && w.now - w.pictureMs < 1000)
        return;
    w.pictureBuilt = true;
    w.pictureMs = w.now;
    w.picture = AR::Picture{};
    w.picture.self.x = w.x;
    w.picture.self.y = w.y;
    w.picture.self.z = Height(w, w.x);
    for (Sim const* const sim : Nearest(w, AR::PICTURE_YARDS))
    {
        if (w.picture.count >= std::min(w.nearMax, AR::PICTURE_SIZE))
        {
            ++w.picture.leftOut[static_cast<std::size_t>(AR::Side::Enemy)];
            continue;
        }
        AR::Seen& seen = w.picture.units[w.picture.count++];
        seen.guid = sim->unit.id;
        seen.type = sim->more.creature ? AR::UnitType::Creature : AR::UnitType::Player;
        seen.side = sim->unit.side == SR::Side::Ally ? AR::Side::Ally
                    : sim->more.hostile              ? AR::Side::Enemy
                                                     : AR::Side::Neither;
        seen.x = sim->unit.x;
        seen.y = sim->unit.y;
        seen.z = sim->unit.z;
        seen.homeX = sim->unit.homeX;
        seen.homeY = sim->unit.homeY;
        seen.reachYards = sim->unit.aggroReach;
        seen.busy = sim->more.dead                               ? AR::Busy::Dead
                    : sim->unit.state == SR::UnitState::RunsHome ? AR::Busy::Evading
                    : sim->unit.state != SR::UnitState::Free     ? AR::Busy::Fighting
                    : sim->more.onPath                           ? AR::Busy::OnPath
                                                                 : AR::Busy::Idle;
        if (sim->more.onPath && sim->unit.moving)
        {
            seen.moveX = std::cos(sim->heading) * sim->pace;
            seen.moveY = std::sin(sim->heading) * sim->pace;
        }
    }
}

FS::Facts const& BuildFacts(World& w)
{
    Senses(w);
    BuildPicture(w);
    w.units.clear();
    w.more.clear();
    for (Sim const* const sim : Nearest(w, NEAR_YARDS))
    {
        if (w.units.size() >= w.nearMax)
            break;
        w.units.push_back(sim->unit);
        w.more.push_back(sim->more);
        w.more.back().casting = sim->castEndMs > w.now;
    }
    FS::Facts& f = w.facts;
    f = FS::Facts{};
    f.nowMs = w.now;
    f.inFight = w.inFight;
    f.flees = w.flees;
    f.foreignHas = w.foreignEndMs > w.now;
    f.casting = w.castEndMs > w.now;
    f.ranged = w.role == FP::Role::Ranged || w.role == FP::Role::Healer;
    f.x = w.x;
    f.y = w.y;
    f.z = Height(w, w.x);
    f.speed = w.speed;
    f.petYards = w.petYards;
    f.attackId = w.attackId;
    f.targetId = w.targetId;
    f.reach = w.reach;
    f.units = w.units.data();
    f.more = w.more.data();
    f.unitCount = w.units.size();
    f.trail = &w.trail;
    return f;
}

// The fight source's own rule on this world; true when it holds a row of its own (hold, reach, place, back)
bool FightRows(World& w)
{
    FP::Facts f;
    f.nowMs = w.now;
    f.inFight = w.inFight;
    f.flees = w.flees;
    f.x = w.x;
    f.y = w.y;
    f.speed = w.speed;
    f.petYards = w.petYards;
    f.health = 10000.0f;
    f.role = w.role;
    f.targetId = w.targetId;
    f.reach = w.reach;
    f.units = w.units.data();
    f.unitCount = w.units.size();
    std::array<bool, SR::UNITS_MAX> ours{};
    bool inReach = true;
    for (std::size_t u = 0; u < w.units.size(); ++u)
    {
        ours[u] = !w.more[u].dead && w.units[u].state != SR::UnitState::Free;
        if (w.units[u].id == w.targetId)
        {
            f.targetInSight = SimSight(w, SR::Point{w.x, w.y}, SR::Point{w.units[u].x, w.units[u].y});
            inReach = Dist(w.units[u].x, w.units[u].y, w.x, w.y) <= w.reach && f.targetInSight;
        }
        // AU60c: how the Back row's enemy moves; what holds one here has no end
        if (w.units[u].id == w.attackId)
        {
            f.enemyMoves = w.more[u].canMove && w.units[u].allowedSpeed > 0.0f;
            f.enemySpeed = f.enemyMoves ? w.units[u].allowedSpeed : FP::RUN_SPEED;
        }
    }
    f.fightsUs = ours.data();
    f.casting = w.facts.casting;
    f.sinceMoveRefusedMs = w.sinceMoveRefusedMs;
    f.enemyId = w.allowBack ? w.attackId : 0;
    f.enemyReach = 5.0f;
    f.allowBack = w.allowBack;
    f.allowReach = w.role == FP::Role::Melee || !inReach;  // a ranged bot's action asks for the reach out of it only
    f.foreignMoves = w.facts.foreignHas;
    std::array<SR::Entry, SR::LIST_MAX> out{};
    w.fight = FP::Entries(f, w.fightMemory, out.data(), out.size());
    w.fightMemory = w.fight.memory;
    if (w.fight.why == FP::Why::Entries && w.fight.count)
        SR::Replace(w.list, SourceValue(Steering::Source::Fight), out.data(), w.fight.count, w.now, LAPSE_MS);
    else
        SR::Clear(w.list, SourceValue(Steering::Source::Fight));
    for (std::size_t i = 0; w.fight.why == FP::Why::Entries && i < w.fight.count; ++i)
        if (out[i].kind != SR::Kind::DefaultRank && out[i].kind != SR::Kind::DefaultDrop)
            return true;
    return false;
}

void ShiftRows(World& w)
{
    WorldAsks const asks{w};
    w.shift = FS::Step(w.facts, w.state, asks, w.rows.data(), w.rows.size());
    w.state = w.shift.state;
    if (w.shift.count)
        SR::Replace(w.list, SourceValue(Steering::Source::Shift), w.rows.data(), w.shift.count, w.now, LAPSE_MS);
    else
        SR::Clear(w.list, SourceValue(Steering::Source::Shift));
}

SR::GroundAnswer GroundOf(World const& w, float angle, float yards)
{
    SR::GroundAnswer answer;
    answer.status = SR::Ground::Floor;
    SR::Point const from{w.x, w.y};
    while (answer.reached < yards)
    {
        float const next = std::min(yards, answer.reached + 0.25f);
        if (!Walkable(w, from, SR::Point{w.x + next * std::cos(angle), w.y + next * std::sin(angle)}))
            break;
        answer.reached = next;
    }
    answer.endX = w.x + answer.reached * std::cos(angle);
    answer.endY = w.y + answer.reached * std::sin(angle);
    return answer;
}

// The layer's decision; the bot moves along it, or by its foreign move
void MoveBot(World& w)
{
    w.decision = SR::Decision{};
    float angle = 0.0f;
    bool goes = false;
    if (w.facts.foreignHas)
    {
        angle = w.foreignAngle;
        goes = Walkable(w, SR::Point{w.x, w.y}, SR::Point{w.x + 2.0f * std::cos(angle), w.y + 2.0f * std::sin(angle)});
    }
    else if (SR::Active(w.list) && !w.flees)
    {
        SR::Input in;
        in.bot.x = w.x;
        in.bot.y = w.y;
        in.bot.facing = w.facing;
        in.bot.speed = w.speed;
        in.bot.petYards = w.petYards;
        in.units = w.units.data();
        in.unitCount = w.units.size();
        in.entries = w.list.entries.data();
        in.entryCount = w.list.count;
        in.defaultRank = RankValue(Rank::DefaultKeepOut);
        in.memory = w.steer;
        in.nowMs = w.now;
        SR::Output const out = SR::Decide(in, [&w](float a, float yards) { return GroundOf(w, a, yards); });
        w.steer = out.memory;
        w.decision = out.decision;
        goes = out.decision.move == SR::Move::Go;
        angle = out.decision.angle;
    }
    if (!goes)
        return;
    w.x += std::cos(angle) * w.speed * SR::STEP_SECONDS;
    w.y += std::sin(angle) * w.speed * SR::STEP_SECONDS;
    w.facing = angle;
    AR::KeepOnTrail(w.trail, 0, w.x, w.y, w.now);
}

void Join(Sim& sim)
{
    sim.unit.state = SR::UnitState::FightsBot;
    sim.unit.targetsBot = true;
    sim.unit.allowedSpeed = 7.0f;
    sim.unit.moving = false;
    sim.more.onPath = false;
    sim.joined = true;
}

void MoveCreatures(World& w, Generator& g)
{
    for (Sim& sim : w.sims)
    {
        SR::Unit& unit = sim.unit;
        unit.moving = false;
        if (sim.more.dead || unit.side == SR::Side::Ally)
            continue;
        float const dx = w.x - unit.x;
        float const dy = w.y - unit.y;
        float const yards = std::hypot(dx, dy);
        if (OnBot(sim))
        {
            if ((unit.attacksFromRange || sim.sometimes) && sim.castNextMs <= w.now)
            {
                sim.castEndMs = w.now + 2000;
                sim.castNextMs = w.now + 2000 + 1000 + g.Next() % 6000;
            }
            float const stop = unit.attacksFromRange && !sim.closes ? 25.0f : unit.closesTo;
            if (sim.castEndMs > w.now || yards <= stop || unit.allowedSpeed <= 0.0f)
                continue;
            float const go = std::min(yards - stop, unit.allowedSpeed * SR::STEP_SECONDS);
            unit.x += dx / yards * go;
            unit.y += dy / yards * go;
            unit.moving = true;
            unit.moveAngle = std::atan2(dy, dx);
            unit.z = Height(w, unit.x);
        }
        else if (Free(sim) && (sim.wanders || sim.more.onPath))
        {
            if (sim.turnMs <= w.now)
            {
                sim.turnMs = w.now + 1500 + g.Next() % 4000;
                if (sim.more.onPath)
                    sim.turnMs += 6000;
                sim.heading = sim.more.onPath ? sim.heading + SR::TWO_PI / 2.0f : g.Range(0.0f, SR::TWO_PI);
            }
            bool const pauses = sim.wanders && (sim.turnMs / 100) % 3 == 0;
            unit.allowedSpeed = sim.pace;
            if (pauses)
                continue;
            unit.x += std::cos(sim.heading) * sim.pace * SR::STEP_SECONDS;
            unit.y += std::sin(sim.heading) * sim.pace * SR::STEP_SECONDS;
            unit.moving = true;
            unit.moveAngle = sim.heading;
        }
    }
}

bool Reaches(World const& w, Sim const& sim, float x, float y)
{
    return Free(sim) && sim.unit.aggroReach > 0.0f && Dist(sim.unit.x, sim.unit.y, x, y) < sim.unit.aggroReach &&
           std::fabs(sim.unit.z - Height(w, x)) <= sim.unit.bandYards &&
           SimSight(w, SR::Point{x, y}, SR::Point{sim.unit.x, sim.unit.y});
}

// The engine's part: a creature the bot comes near starts on it, an enemy calls its kind every 3 s
void Aggro(World& w)
{
    for (Sim& sim : w.sims)
        if (Reaches(w, sim, w.x, w.y))
            Join(sim);
    for (std::size_t i = 0; i < w.sims.size(); ++i)
    {
        if (!OnBot(w.sims[i]) || w.now < w.sims[i].callMs)
            continue;
        w.sims[i].callMs = w.now + 3000;
        SR::Unit const caller = w.sims[i].unit;
        for (Sim& sim : w.sims)
            if (Free(sim) && Answers(w, caller.id, sim.unit.id) &&
                std::hypot(Dist(sim.unit.x, sim.unit.y, caller.x, caller.y), sim.unit.z - caller.z) <= 10.0f &&
                SimSight(w, SR::Point{caller.x, caller.y}, SR::Point{sim.unit.x, sim.unit.y}))
                Join(sim);
    }
}

// --- The test's own measures ------------------------------------------------------------------------------------

SR::Point EndOfChase(SR::Unit const& enemy, SR::Point to)
{
    float const dx = enemy.x - to.x;
    float const dy = enemy.y - to.y;
    float const yards = std::hypot(dx, dy);
    float const share = yards <= enemy.closesTo ? 1.0f : enemy.closesTo / yards;
    return {to.x + dx * share, to.y + dy * share};
}

// A creature that would assist the enemy standing at `at`, within `yards` of it
bool Called(World const& w, Sim const& enemy, Sim const& creature, SR::Point at, float z, float yards)
{
    return Free(creature) && Answers(w, enemy.unit.id, creature.unit.id) &&
           std::hypot(Dist(creature.unit.x, creature.unit.y, at.x, at.y), creature.unit.z - z) <= yards &&
           SimSight(w, at, SR::Point{creature.unit.x, creature.unit.y});
}

bool InPicture(World const& w, Sim const& sim)
{
    return std::any_of(w.units.begin(), w.units.end(), [&sim](SR::Unit const& u) { return u.id == sim.unit.id; });
}

// Where a lead to the point may end: the layer's last stretch leaves up to ArriveYards
SR::Point Stop(World const& w, SR::Point to)
{
    float const yards = Dist(to, SR::Point{w.x, w.y});
    float const t = std::max(0.0f, 1.0f - (0.25f * w.speed + 0.25f) / std::max(yards, 0.001f));
    return {w.x + t * (to.x - w.x), w.y + t * (to.y - w.y)};
}

// The straight way enters the keep-out of a creature, sampled finely, or the lead may end in it; `hidden` counts
// creatures no picture holds
bool WayEnters(World const& w, SR::Point to, bool hidden)
{
    SR::Point const from{w.x, w.y};
    int const samples = 1 + static_cast<int>(Dist(from, to) * 20.0f);
    for (Sim const& sim : w.sims)
    {
        if (!Free(sim) || sim.unit.aggroReach <= 0.0f || (!hidden && !InPicture(w, sim)))
            continue;
        SR::Point const at{sim.unit.x, sim.unit.y};
        float const radius = Radius(w, sim);
        float const start = Dist(from, at);
        auto const place = [&](int i)
        {
            float const t = static_cast<float>(i) / static_cast<float>(samples);
            return SR::Point{from.x + t * (to.x - from.x), from.y + t * (to.y - from.y)};
        };
        // The layer measures a creature's band at the bot's place and along the way within its radius (HeightToWay), so
        // a point the rule refused is acquitted only when the band holds nowhere there
        bool bandOnWay = false;
        for (int i = 0; slack < 0.0f && i <= samples && !bandOnWay; ++i)
            bandOnWay = (!i || Dist(place(i), at) <= radius + EPS) &&
                        std::fabs(sim.unit.z - Height(w, place(i).x)) <= sim.unit.bandYards + EPS;
        auto const band = [&](SR::Point p)
        { return bandOnWay || std::fabs(sim.unit.z - Height(w, p.x)) <= sim.unit.bandYards; };
        for (int i = 1; i <= samples; ++i)
            if (Dist(place(i), at) < std::min(radius, start) - slack && band(place(i)))
                return true;
        for (SR::Point const end : {to, Stop(w, to)})
            if (Dist(end, at) < radius - slack && band(end))
                return true;
    }
    return false;
}

bool SpoilsCall(World const& w, SR::Point to)
{
    for (Sim const& enemy : w.sims)
        if (OnBot(enemy) && InPicture(w, enemy))
            for (Sim const& creature : w.sims)
                if (InPicture(w, creature) &&
                    Called(w, enemy, creature, EndOfChase(enemy.unit, to), Height(w, to.x), 13.0f - slack))
                    return true;
    return false;
}

bool BeyondLeash(World const& w, SR::Point to)
{
    for (Sim const& enemy : w.sims)
        if (OnBot(enemy) && InPicture(w, enemy) &&
            Dist(EndOfChase(enemy.unit, to), SR::Point{enemy.unit.homeX, enemy.unit.homeY}) > 25.0f + slack)
            return true;
    return false;
}

bool BackToCause(World const& w, SR::Point to, std::vector<std::uint64_t> const& causes)
{
    for (std::uint64_t const id : causes)
    {
        Sim const* const sim = SimOf(w, id);
        if (!sim || !Free(*sim) || !InPicture(w, *sim))
            continue;
        SR::Point const at{sim->unit.x, sim->unit.y};
        if (Dist(at, to) < std::max(13.0f, sim->unit.aggroReach > 0.0f ? Radius(w, *sim) : 0.0f) - slack)
            return true;
        for (Sim const& enemy : w.sims)
            if (OnBot(enemy) && InPicture(w, enemy) && Dist(at, EndOfChase(enemy.unit, to)) < 13.0f - slack)
                return true;
    }
    return false;
}

AR::PointAnswer Judged(World const& w, SR::Point to)
{
    AR::UnitMask own{};
    for (std::size_t i = 0; i < w.picture.count; ++i)
    {
        Sim const* const sim = SimOf(w, w.picture.units[i].guid);
        own[i] = sim && OnBot(*sim);
    }
    return AR::JudgePoint(w.picture, to.x, to.y, &own);
}

// Out of every keep-out, call and earlier cause, at the point and where the lead may end
bool PlacePasses(World const& w, SR::Point to, bool hidden, std::vector<std::uint64_t> const& causes)
{
    SR::Point const stop = Stop(w, to);
    return !WayEnters(w, to, hidden) && !SpoilsCall(w, to) && !SpoilsCall(w, stop) && !BackToCause(w, to, causes) &&
           !BackToCause(w, stop, causes);
}

bool ClearPasses(World const& w, SR::Point to, std::vector<std::uint64_t> const& causes)
{
    AR::PointAnswer const judged = Judged(w, to);
    return judged.clear && judged.inView && !w.groundHidden && SimSight(w, SR::Point{w.x, w.y}, to) &&
           Walkable(w, SR::Point{w.x, w.y}, to) && !BeyondLeash(w, to) && !BeyondLeash(w, Stop(w, to)) &&
           PlacePasses(w, to, false, causes);
}

float FromTrail(World const& w, SR::Point to)
{
    SR::Point from{w.x, w.y};
    float best = 1.0e9f;
    for (std::uint8_t step = 0; step < w.trail.count; ++step)
    {
        AR::TrailPoint const& kept = AR::TrailBack(w.trail, step);
        best = std::min(best, AR::SegmentDistance(from.x, from.y, kept.x, kept.y, to.x, to.y));
        from = {kept.x, kept.y};
    }
    return best;
}

// Whether something could be a cause: a keep-out near the bot or its way to the target, or a creature in call
bool CauseNear(World const& w)
{
    SR::Point const bot{w.x, w.y};
    Sim const* const target = SimOf(w, w.targetId);
    SR::Point const end = target ? SR::Point{target->unit.x, target->unit.y} : bot;
    for (Sim const& sim : w.sims)
    {
        if (!Free(sim) || sim.more.onPath || !InPicture(w, sim))
            continue;
        bool const starts = sim.unit.aggroReach > 0.0f && sim.unit.heightToBot <= sim.unit.bandYards &&
                            sim.unit.unseenSeconds < SR::SIGHT_LAPSE_SECONDS;
        if (starts && (Dist(bot, SR::Point{sim.unit.x, sim.unit.y}) < Radius(w, sim) + FS::HOLD_NEAR_YARDS + EPS ||
                       AR::SegmentDistance(bot.x, bot.y, end.x, end.y, sim.unit.x, sim.unit.y) < Radius(w, sim) + EPS))
            return true;
        for (Sim const& enemy : w.sims)
            if (OnBot(enemy) && Called(w, enemy, sim, SR::Point{enemy.unit.x, enemy.unit.y}, enemy.unit.z, 13.0f + EPS))
                return true;
    }
    return false;
}

// --- The checks of one step -------------------------------------------------------------------------------------

struct Record
{
    std::vector<std::uint64_t> causes;
    int begun = 0;
    std::uint32_t boundMs = 0;
    bool runs = false;
    long clear = 0;
    long back = 0;
    long holds = 0;
    std::array<long, static_cast<std::size_t>(FS::End::Count)> ends{};
    long boundUncast = 0;  // leads the bound ended although no cast and no other move had the bot
    bool kept = false;
    long resumed = 0;
};

bool HasRow(World const& w, SR::Kind kind, std::uint64_t id)
{
    for (std::size_t i = 0; i < w.shift.count; ++i)
        if (w.rows[i].kind == kind && w.rows[i].anchor == SR::Anchor::Unit && w.rows[i].unitId == id)
            return true;
    return false;
}

void CheckPurity(World const& w, FS::State const& before)
{
    std::array<SR::Entry, FS::ROWS_MAX> again{};
    WorldAsks const asks{w};
    FS::Result const r = FS::Step(w.facts, before, asks, again.data(), again.size());
    bool same = r.count == w.shift.count && r.began == w.shift.began && r.ended == w.shift.ended &&
                r.state.shifts == w.shift.state.shifts && r.state.lead.runs == w.shift.state.lead.runs &&
                r.state.lead.at.x == w.shift.state.lead.at.x && r.state.search.refused == w.shift.state.search.refused;
    for (std::size_t i = 0; same && i < r.count; ++i)
        same = again[i].kind == w.rows[i].kind && again[i].unitId == w.rows[i].unitId && again[i].x == w.rows[i].x &&
               again[i].y == w.rows[i].y && again[i].rank == w.rows[i].rank && again[i].range == w.rows[i].range;
    Check(1, same, "the same facts, state and answers give the same rows and state");
}

void CheckBegin(World const& w, Record& rec)
{
    FS::Lead const& lead = w.shift.lead;
    SR::Point const at = lead.at;
    ++rec.begun;
    Check(6, rec.begun <= FS::SHIFTS_PER_FIGHT, "more leads than a fight allows");
    SR::Point const stop = Stop(w, at);
    bool const hidden = lead.pass == FS::Pass::Clear;
    Check(3, !WayEnters(w, at, hidden), "a lead's way or point enters a keep-out");
    Check(3, !SpoilsCall(w, at) && !SpoilsCall(w, stop), "an enemy at a lead's point calls a creature");
    Sim const* const cause = SimOf(w, lead.causeId);
    Check(4, cause && !cause->more.onPath, "a creature on a path is a lead's cause");
    Check(5, Walkable(w, SR::Point{w.x, w.y}, at), "a lead's point is not walkable");
    Check(5, Dist(at, SR::Point{w.x, w.y}) <= FS::SHIFT_MAX_YARDS + FS::SEARCH_MOVED_YARDS + EPS,
          "a lead is longer than a shift");
    if (lead.pass == FS::Pass::Clear)
    {
        ++rec.clear;
        AR::PointAnswer const judged = Judged(w, at);
        Check(5, judged.clear && judged.inView, "clear ground the picture does not vouch for");
        Check(5, !w.groundHidden && SimSight(w, SR::Point{w.x, w.y}, at), "clear ground the bot does not see");
    }
    else
    {
        ++rec.back;
        Check(5, FromTrail(w, at) <= FS::SEARCH_MOVED_YARDS + EPS, "a way back that is not on the way the bot came");
    }
    // A search over in one step saw the world as it is now: no clear candidate nearer than the point passes
    if (w.shift.firstStep)
    {
        float const yards = Dist(at, SR::Point{w.x, w.y});
        bool nearer = false;
        slack = -EPS;
        for (std::size_t i = 0; i < FS::RING_SPOTS && !nearer; ++i)
        {
            SR::Point const spot = FS::RingSpot(w.shift.state.search, i);
            nearer = (lead.pass == FS::Pass::Back || Dist(spot, SR::Point{w.x, w.y}) < yards - 0.05f) &&
                     ClearPasses(w, spot, rec.causes);
        }
        slack = EPS;
        Check(5, !nearer,
              lead.pass == FS::Pass::Back ? "the way back is taken although clear ground passes"
                                          : "nearer clear ground passes");
    }
    if (!rec.causes.empty())
        Check(7, !BackToCause(w, at, rec.causes) && !BackToCause(w, stop, rec.causes),
              "a lead goes back to an earlier lead's cause");
    Check(8, !BeyondLeash(w, at) && !BeyondLeash(w, stop), "a lead takes an enemy past its leash");
    Check(9, !w.facts.casting, "a lead begins while the bot casts");
    bool any = false;
    bool melee = true;
    bool attacked = !w.attackId;
    for (Sim const& sim : w.sims)
    {
        if (!OnBot(sim) || !InPicture(w, sim))
            continue;
        any = true;
        melee = melee && !sim.unit.attacksFromRange && sim.castEndMs <= w.now;
        attacked = attacked || sim.unit.id == w.attackId;
    }
    Check(10, any && attacked, "a lead begins with nobody on the bot, or its target on somebody else");
    Check(11, melee, "a lead begins with an enemy that attacks from range or casts");
    rec.causes.push_back(lead.causeId);
    rec.boundMs =
        w.now + static_cast<std::uint32_t>(1000.0f * Dist(at, SR::Point{w.x, w.y}) / w.speed) + 2000 + STEP_MS;
}

void CheckStep(World const& w, FS::State const& before, Record& rec)
{
    bool const ran = before.lead.runs;
    bool const runs = w.shift.state.lead.runs;
    if (w.shift.began)
        CheckBegin(w, rec);
    rec.kept = !w.shift.began && (rec.kept || w.facts.casting || w.facts.foreignHas);
    if (w.shift.ended == FS::End::Bound && !rec.kept)
    {
        ++rec.boundUncast;
        if (tracing)
            std::printf("bound: seed %u step %d, %.1f yd short\n", currentSeed, currentStep,
                        static_cast<double>(Dist(w.shift.lead.at, SR::Point{w.x, w.y})));
    }
    if (w.shift.ended != FS::End::None)
        ++rec.ends[static_cast<std::size_t>(w.shift.ended)];
    rec.holds += w.shift.holds ? 1 : 0;
    rec.runs = runs;
    if (ran && runs && before.lead.waits && !w.facts.foreignHas)
    {
        SR::Point const at = w.shift.lead.at;
        ++rec.resumed;
        Check(3, !WayEnters(w, at, w.shift.lead.pass == FS::Pass::Clear) && !SpoilsCall(w, at),
              "a lead goes on after another move although its way or point fails now");
        Check(5, Walkable(w, SR::Point{w.x, w.y}, at), "a lead goes on over ground that cannot be walked");
    }
    if (FS::Idle(w.facts, before))
        Check(2, !w.shift.count && !w.shift.began && w.shift.ended == FS::End::None, "an idle step does something");
    if (w.shift.holds)
        Check(5, WorldAsks{w}.SeesTarget(), "the hold stands without sight of the target");
    Check(6, !runs || w.now <= rec.boundMs, "a lead runs past its bound");
    Check(6, ran == (runs || w.shift.ended != FS::End::None) || w.shift.began, "a lead ends with a reason");
    if (!w.inFight || w.flees || w.facts.foreignHas)
        Check(6, w.shift.count == 0, "rows without a fight, in a flight or under another move");
    if (!runs && !CauseNear(w))
        Check(2, w.shift.count == 0, "a row with no cause near");
    Check(0, w.shift.lost == 0, "no row is lost");
    if (w.shift.count)
    {
        bool drops = true;
        bool any = false;
        for (Sim const& sim : w.sims)
            if (OnBot(sim) && InPicture(w, sim))
            {
                any = true;
                drops = drops && HasRow(w, SR::Kind::DefaultDrop, sim.unit.id);
            }
        Check(10, drops, "an enemy on the bot has no drop");
        Check(10, any || !runs, "a lead runs with nobody on the bot");
    }
}

// --- One step of a world ----------------------------------------------------------------------------------------

void Decided(World& w, bool shifts, Record* rec)
{
    BuildFacts(w);
    w.facts.hasFightRow = FightRows(w);
    FS::State const before = w.state;
    if (shifts)
        ShiftRows(w);
    if (rec)
    {
        if (currentStep % 5 == 0)
            CheckPurity(w, before);
        CheckStep(w, before, *rec);
    }
}

void Advance(World& w, Generator& g, bool shifts, Record* rec)
{
    Decided(w, shifts, rec);
    float const oldX = w.x;
    float const oldY = w.y;
    bool const outside = std::none_of(w.sims.begin(), w.sims.end(), [&w](Sim const& sim)
                                      { return Free(sim) && Dist(sim.unit.x, sim.unit.y, w.x, w.y) < Radius(w, sim); });
    std::vector<std::uint64_t> held;  // the creatures whose keep-out the layer had this step
    for (SR::Unit const& unit : w.units)
        if (unit.aggroReach > 0.0f && SR::InBandAndSight(unit))
            held.push_back(unit.id);
    MoveBot(w);
    if (rec && w.facts.casting && !w.facts.foreignHas)
        Check(9, w.decision.move != SR::Move::Go, "the bot moves during its own cast");
    if (tracing)
        std::printf("%6.1f bot %6.1f %6.1f %s%s rows %zu ended %d lead %s to %6.1f %6.1f cause %llu fight %d\n",
                    static_cast<double>(w.now - 100000) / 1000.0, static_cast<double>(w.x), static_cast<double>(w.y),
                    w.facts.casting ? "casts " : "", w.facts.foreignHas ? "foreign " : "", w.shift.count,
                    static_cast<int>(w.shift.ended), w.state.lead.runs ? "runs" : "-",
                    static_cast<double>(w.state.lead.at.x), static_cast<double>(w.state.lead.at.y),
                    static_cast<unsigned long long>(w.state.lead.causeId), w.facts.hasFightRow ? 1 : 0);
    MoveCreatures(w, g);
    if (rec && w.state.lead.runs && outside && w.decision.move == SR::Move::Go)
    {
        bool pulled = false;
        for (Sim const& sim : w.sims)
            pulled = pulled || (std::find(held.begin(), held.end(), sim.unit.id) != held.end() &&
                                Reaches(w, sim, w.x, w.y) && !Reaches(w, sim, oldX, oldY));
        Check(3, !pulled, "a lead's step enters the reach of a creature that standing would not have");
    }
    w.now += STEP_MS;
    Aggro(w);
}

// --- Hand-made worlds -------------------------------------------------------------------------------------------

Sim Creature(std::uint64_t id, float x, float y, float aggro, int faction = 1)
{
    Sim sim;
    sim.unit.id = id;
    sim.unit.x = x;
    sim.unit.y = y;
    sim.unit.homeX = x;
    sim.unit.homeY = y;
    sim.unit.aggroReach = aggro;
    sim.unit.allowedSpeed = 2.5f;
    sim.unit.closesTo = 2.0f;
    sim.unit.bandYards = 8.0f;
    sim.faction = faction;
    return sim;
}

// A melee bot at (-3, 0) in reach of its melee enemy, unit 1 at home at (0, 0); the bot came along y = 0 from the west
World Base()
{
    World w;
    w.x = -3.0f;
    w.sims.push_back(Creature(1, 0.0f, 0.0f, 10.0f));
    Join(w.sims.back());
    w.sims.back().joined = false;
    w.sims.back().callMs = w.now + 3000;
    for (float x = -38.0f; x < -7.0f; x += 10.0f)
        AR::KeepOnTrail(w.trail, 0, x, 0.0f, w.now - 5000);
    return w;
}

// ... at the rim of a camp: unit 2 would answer unit 1's call, out of its own reach of the bot
World Rim()
{
    World w = Base();
    w.sims.push_back(Creature(2, 8.5f, 0.0f, 3.0f));
    return w;
}

// Runs steps until the search is over: a lead begins or nothing is found
FS::Result Settle(World& w, bool stay = true)
{
    Generator g(1);
    for (int i = 0; i < 20; ++i)
    {
        Decided(w, true, nullptr);
        if (w.shift.began || w.state.search.spent || !stay)
            break;
        w.now += STEP_MS;
    }
    return w.shift;
}

bool IsAt(SR::Point p, float x, float y) { return Dist(p.x, p.y, x, y) < 0.1f; }

void Points()
{
    currentCase = "points";
    World w = Rim();
    FS::Result r = Settle(w);
    Check(5,
          r.began && r.lead.pass == FS::Pass::Clear && r.lead.cause == FS::Cause::Assist && r.lead.causeId == 2 &&
              IsAt(r.lead.at, -9.0f, 0.0f),
          "a camp's rim: the bot leads to the nearest clear ground, away from the creature");
    Check(6, r.state.shifts == 1, "a lead counts");
    w = Rim();
    w.groundHidden = true;
    r = Settle(w);
    Check(5, r.began && r.lead.pass == FS::Pass::Back && IsAt(r.lead.at, -10.5f, 0.0f),
          "with no clear ground in sight the nearest place of the way back is taken");
    w = Rim();
    Decided(w, false, nullptr);
    w.picture.leftOut[static_cast<std::size_t>(AR::Side::Enemy)] = 1;
    r = Settle(w, false);
    Check(5, !r.began || r.lead.pass == FS::Pass::Back, "clear ground out of the picture's view is not taken");
    // World PvP WP67a: a player the bot keeps away from outside a fight has its reach in the picture alone
    auto const beside = [](float x, float y)
    {
        World made = Rim();
        made.sims.push_back(Creature(5, x, y, 0.0f, 9));
        made.sims.back().more.creature = false;
        Decided(made, false, nullptr);
        for (AR::Seen& seen : made.picture.units)
            if (seen.guid == 5)
                seen.reachYards = 40.0f;
        // While that picture lasts
        for (int i = 0; i < 20 && !made.shift.began; ++i, made.now += 45)
            Decided(made, true, nullptr);
        return made.shift;
    };
    r = beside(-3.0f, 35.0f);
    Check(5, r.began && r.lead.pass == FS::Pass::Clear && IsAt(r.lead.at, -9.0f, 0.0f),
          "a player whose reach the fight stands in already spoils no clear ground");
    r = beside(-47.0f, 0.0f);
    Check(5, r.began && r.lead.pass == FS::Pass::Clear && Dist(r.lead.at, SR::Point{-47.0f, 0.0f}) > 40.0f,
          "... one whose reach begins beside the fight keeps the bot out of it");
    w = Rim();
    w.groundHidden = true;
    w.trail = AR::Trail{};
    r = Settle(w);
    Check(5, !r.began && r.count == 0 && r.state.search.spent, "neither clear ground nor a way back: no lead");
    w = Rim();
    w.trail = AR::Trail{};
    w.walls.push_back(Wall{{-6.5f, -30.0f}, {-6.5f, 30.0f}, true, false});
    w.walls.push_back(Wall{{-30.0f, 4.0f}, {30.0f, 4.0f}, true, false});
    w.walls.push_back(Wall{{-30.0f, -4.0f}, {30.0f, -4.0f}, true, false});
    r = Settle(w);
    Check(5, !r.began, "ground behind a wall is not taken");
    w = Rim();
    w.trail.mapId = 7;
    w.groundHidden = true;
    Check(5, !Settle(w).began, "the way back of another map is none");
    // Which creatures count
    currentCase = "causes";
    w = Rim();
    w.sims[1].faction = 9;
    r = Settle(w);
    Check(2, !r.began && r.count == 0, "a neighbour of another faction outside its own reach is no cause");
    w = Rim();
    w.sims.push_back(Creature(3, -9.0f, 9.0f, 1.0f, 9));
    r = Settle(w);
    Check(2, r.began && IsAt(r.lead.at, -9.0f, 0.0f), "... and spoils no point");
    w = Rim();
    w.sims[1].more.onPath = true;
    r = Settle(w);
    Check(4, !r.began && r.count == 0, "a creature on a path is no cause in call");
    w = Base();
    w.sims.push_back(Creature(2, -3.0f, 8.0f, 6.0f, 9));
    r = Settle(w);
    Check(3, r.began && r.lead.cause == FS::Cause::Reach && Dist(r.lead.at, SR::Point{-3.0f, 8.0f}) > 9.0f,
          "a creature whose keep-out covers the bot starts a lead out of it");
    w = Base();
    w.sims.push_back(Creature(2, -3.0f, 8.0f, 6.0f, 9));
    w.sims[1].more.onPath = true;
    Check(4, !Settle(w).began, "a creature on a path is no cause by its reach");
    w = Base();
    w.sims.push_back(Creature(2, -3.0f, 8.0f, 6.0f, 9));
    w.sims[1].unit.z = 12.0f;
    Check(2, Settle(w).count == 0, "a creature out of its height band is no cause");
    w = Rim();
    w.sims.push_back(Creature(6, -9.0f, 10.0f, 0.0f));
    w.walls.push_back(Wall{{-2.0f, 1.0f}, {-2.0f, 9.0f}, false, true});
    r = Settle(w);
    Check(3, r.began && !SpoilsCall(w, r.lead.at),
          "a creature the enemy does not see now, but would from the point, refuses it");
    w = Rim();
    w.x = -20.0f;
    w.role = FP::Role::Ranged;
    w.reach = 30.0f;
    Check(2, !Settle(w).began, "an enemy on its way to the bot leaves the call by itself: no lead");
    w = Rim();
    w.sims[0].unit.homeX = 25.0f;
    Check(8, !Settle(w).began, "no lead takes the enemy past its leash");
}

void Conditions()
{
    currentCase = "conditions";
    World w = Rim();
    w.castEndMs = w.now + 60000;
    Check(9, !Settle(w).began, "no lead begins while the bot casts");
    w = Rim();
    w.sims[0].unit.attacksFromRange = true;
    Check(11, !Settle(w).began, "a caster is not led");
    w = Rim();
    w.sims[0].castEndMs = w.now + 60000;
    Check(11, !Settle(w).began, "an enemy that casts is not led");
    w = Rim();
    w.sims[0].unit.allowedSpeed = 0.0f;
    Check(11, !Settle(w).began, "an enemy that cannot move is not led");
    // Nobody on the bot: no lead, but a ranged bot keeps clear between its casts
    w = Base();
    w.x = -20.0f;
    w.role = FP::Role::Ranged;
    w.reach = 30.0f;
    w.sims[0].unit.targetsBot = false;
    w.sims[0].unit.state = SR::UnitState::FightsOther;
    w.sims.push_back(Creature(2, -20.0f, 10.0f, 5.0f, 9));
    FS::Result r = Settle(w, false);
    Check(10, !r.began && r.holds && r.count == 1, "nobody on the bot: no lead, the hold stands");
    Check(0,
          w.rows[0].kind == SR::Kind::Within && w.rows[0].anchor == SR::Anchor::Point && w.rows[0].x == 0.0f &&
              w.rows[0].range == 30.0f && w.rows[0].rank == RankValue(Rank::FightShift),
          "the hold is the reach region, from where the target stands now");
    World held = w;
    held.castEndMs = held.now + 60000;
    Check(9, Settle(held, false).count == 0, "no hold during a cast");
    held = w;
    held.sims[1].unit.y = 40.0f;
    Check(2, Settle(held, false).count == 0, "no creature near: no hold");
    held = w;
    held.walls.push_back({{-10.0f, -5.0f}, {-10.0f, 5.0f}, false, true});
    Check(5, !Settle(held, false).holds, "no hold out of the target's sight");
    held = w;
    held.role = FP::Role::Melee;
    held.reach = 5.0f;
    held.x = -3.0f;
    held.sims[1].unit.x = -3.0f;
    Check(10, !Settle(held, false).holds, "a melee bot has no hold");
    held = w;
    held.sims[1].unit.x = 0.0f;
    held.sims[1].unit.y = 0.0f;
    held.sims[1].unit.aggroReach = 60.0f;
    Check(0, !Settle(held, false).holds, "a region with no free part is not held");
    // The target on somebody else while an add is on the bot
    w = Rim();
    w.sims[0].unit.targetsBot = false;
    w.sims[0].unit.state = SR::UnitState::FightsOther;
    w.sims.push_back(Creature(4, -4.0f, 1.0f, 5.0f));
    Join(w.sims.back());
    Check(10, !Settle(w).began, "the target on somebody else: no lead");
    w.attackId = 0;
    Check(10, Settle(w).began, "a healer's own attacker is led");
    // awareness-8 BA10 (shift-camp): a cast begun while the search rests held the lead back until the camp's call
    currentCase = "lead due";
    w = Rim();
    w.groundHidden = true;
    w.trail = AR::Trail{};
    Check(9, !Settle(w).began && w.state.search.spent && FS::LeadDue(w.state, w.now),
          "a cast waits while a lead is due");
    std::uint32_t dueMs = 0;
    for (std::uint32_t const from = w.now; w.now - from < 10000; w.now += STEP_MS)
    {
        Decided(w, true, nullptr);
        dueMs += FS::LeadDue(w.state, w.now) ? STEP_MS : 0;
    }
    Check(9, dueMs <= FS::LEAD_DUE_MS, "a lead that finds no place holds the casts back once");
    w = Rim();
    w.groundHidden = true;
    w.trail = AR::Trail{};
    Settle(w);
    w.groundHidden = false;
    FS::Result late;
    for (int i = 0; i < 20 && !late.began; ++i, w.now += STEP_MS)
    {
        Decided(w, true, nullptr);
        late = w.shift;
    }
    Check(0, late.began && late.lead.heldBy != FS::Held::None && late.lead.heldMs >= FS::SEARCH_REST_MS - STEP_MS,
          "the lead says what held it back");
    Check(9, !FS::LeadDue(w.state, w.now), "a lead that runs is not due");
    FS::Facts rooted;
    rooted.inFight = rooted.canOrder = true;
    Check(0, FS::Idle(rooted, {}) && FS::IdleHeld(rooted, {}) == FS::Held::Order, "a bot that cannot move: no rest");
    w = Base();
    Settle(w, false);
    Check(9, !FS::LeadDue(w.state, w.now), "no cause: no lead is due");
    // Six enemies and twelve creatures in call behind a wall: their rays come once a rest, not at every step
    currentCase = "hidden camp";
    w = Base();
    for (std::uint64_t id = 10; id < 15; ++id)
    {
        w.sims.push_back(Creature(id, 0.5f, 0.6f * static_cast<float>(id) - 7.2f, 5.0f));
        Join(w.sims.back());
    }
    for (std::uint64_t id = 20; id < 32; ++id)
        w.sims.push_back(Creature(id, 9.0f, 0.5f * static_cast<float>(id) - 13.0f, 1.0f));
    w.walls.push_back({{5.0f, -20.0f}, {5.0f, 20.0f}, false, true});
    std::uint32_t asked = 0;
    std::uint32_t most = 0;
    for (int i = 0; i < 50; ++i, w.now += STEP_MS)
    {
        Decided(w, true, nullptr);
        asked += w.shift.tests;
        most = std::max(most, w.shift.tests);
    }
    Check(0, most == 72 && asked == 10 * most, "a camp no enemy sees is asked once a second");
}

// Leads through Decide, and every end
void Leads()
{
    currentCase = "leads";
    Generator g(3);
    auto const run = [&g](World& w, int steps)
    {
        FS::End end = FS::End::None;
        for (int i = 0; i < steps && end == FS::End::None; ++i)
        {
            Advance(w, g, true, nullptr);
            end = w.shift.ended;
        }
        return end;
    };
    World w = Rim();
    Check(6, run(w, 40) == FS::End::Arrived && Dist(w.x, w.y, -9.0f, 0.0f) < 2.3f,
          "the bot walks to the point and the lead ends there");
    for (int i = 0; i < 40; ++i)
        Advance(w, g, true, nullptr);
    Check(0, !w.sims[1].joined && w.state.shifts == 1 && w.shift.count == 0,
          "the enemy followed: the creature is not called, the second lead not needed");
    auto const led = []()
    {
        World made = Rim();
        Settle(made);
        made.now += STEP_MS;
        return made;
    };
    auto const next = [](World& made)
    {
        Decided(made, true, nullptr);
        return made.shift.ended;
    };
    w = led();
    w.sims[0].castEndMs = w.now + 60000;
    Check(11, next(w) == FS::End::None && w.state.lead.runs, "an enemy's cast after the begin ends no lead");
    w = led();
    w.sims[1].more.dead = true;
    Check(6, next(w) == FS::End::CauseGone && w.shift.count == 0, "the cause gone");
    // A pull's: to the point it was given, whatever stands there, until its enemy has come up
    auto const given = [&led](std::uint32_t comesMs)
    {
        World made = led();
        made.state = FS::State{};
        made.sims[0].unit.x = made.x + 15.0f;
        FS::GivePull(made.state, made.sims[0].unit.id, {made.x, made.y}, {made.x - 6.0f, made.y}, 7.0f, comesMs,
                     made.now);
        return made;
    };
    w = given(3000);
    Check(6, next(w) == FS::End::None && w.state.lead.runs && w.shift.count > 0 && w.state.shifts == 1,
          "the bot goes back with the pull's enemy");
    w.x -= 6.0f;
    w.now += STEP_MS;
    Check(6, next(w) == FS::End::None, "the bot waits at the point for its enemy");
    World far = w;
    far.now += 3000;
    Check(6, next(far) == FS::End::Arrived, "an enemy that does not come up is not waited for");
    // One it drew from afar or round a corner
    far = given(8000);
    next(far);
    far.x -= 6.0f;
    far.now += STEP_MS;
    next(far);
    far.now += 7800;
    Check(6, next(far) == FS::End::None, "an enemy that comes from afar is not waited for");
    far.now += STEP_MS;
    Check(6, next(far) == FS::End::Arrived, "an enemy from afar that does not come is waited for on and on");
    World shooter = given(0);
    next(shooter);
    shooter.x -= 6.0f;
    shooter.now += STEP_MS;
    Check(6, next(shooter) == FS::End::Arrived, "a bot that attacks from range fights from the point at once");
    w.sims[0].unit.x = w.x + 3.0f;
    w.now += STEP_MS;
    Check(6, next(w) == FS::End::Arrived, "its enemy is there");
    w = given(3000);
    Join(w.sims[1]);
    Check(6, next(w) == FS::End::CauseJoined, "a second enemy ends the way back");
    w = led();
    Join(w.sims[1]);
    Check(6, next(w) == FS::End::CauseJoined, "the cause joined");
    w = led();
    w.sims[0].unit.targetsBot = false;
    w.sims[0].unit.state = SR::UnitState::FightsOther;
    Check(6, next(w) == FS::End::EnemyLeft, "an enemy turns to somebody else");
    for (bool const shows : {false, true})
    {
        w = Rim();
        w.showsDead = shows;
        w.sims.push_back(Creature(4, -4.0f, 1.0f, 5.0f));
        Join(w.sims.back());
        Settle(w);
        Check(6, w.state.lead.enemyCount == 2, "both enemies are led");
        w.now += STEP_MS;
        w.sims[0].more.dead = true;
        Check(6, next(w) == FS::End::None && w.state.lead.enemyCount == 1, "a dead enemy drops out, the lead goes on");
        w.sims[2].more.dead = true;
        Check(6, next(w) == FS::End::EnemiesDead, "the last enemy dead");
    }
    w = led();
    w.inFight = false;
    Check(6, next(w) == FS::End::FightOver && w.state.shifts == 0, "the fight over: the state is new");
    w = led();
    w.flees = true;
    Check(6, next(w) == FS::End::Flight && w.shift.count == 0, "a flight");
    w = led();
    w.now += 60000;
    Check(6, next(w) == FS::End::Bound, "the bound");
    // Another move of the bot's
    w = led();
    w.foreignEndMs = w.now + STEP_MS;
    Check(6, next(w) == FS::End::None && w.shift.count == 0 && w.state.lead.runs, "the lead yields to another move");
    World resumed = w;
    resumed.now += STEP_MS;
    Check(6, next(resumed) == FS::End::None && resumed.shift.count > 0, "... and goes on after it");
    resumed = w;
    resumed.now += STEP_MS;
    resumed.walls.push_back({{-6.0f, -20.0f}, {-6.0f, 20.0f}, true, false});
    Check(5, next(resumed) == FS::End::Closed && !resumed.shift.count, "... not over ground that is closed now");
    w.now += STEP_MS;
    w.x = -13.0f;
    Check(6, next(w) == FS::End::Passed, "a point the bot has passed is not resumed");
    // The bot's own cast
    w = led();
    w.castEndMs = w.now + 60000;
    Decided(w, true, nullptr);
    MoveBot(w);
    Check(9, w.state.lead.runs && w.decision.move != SR::Move::Go, "a cast during a lead: the bot stands");
    // The second lead: its nearest ground lies by the first one's cause, which answers nobody now
    currentCase = "second lead";
    w = Base();
    w.x = -9.0f;
    w.sims[0].unit.x = -7.0f;
    w.trail = AR::Trail{};
    w.state.shifts = 1;
    w.state.causes[0] = 2;
    w.sims.push_back(Creature(2, 8.5f, 0.0f, 3.0f, 8));
    w.sims.push_back(Creature(3, -15.0f, 0.0f, 9.0f, 9));
    FS::Result r = Settle(w);
    Check(7, r.began && r.lead.causeId == 3 && !BackToCause(w, r.lead.at, {2}),
          "a second lead does not return to the first one's cause");
    Check(6, r.state.shifts == 2, "it is the second");
    w.state.lead = FS::Lead{};
    w.state.search = FS::Search{};
    Check(6, !Settle(w).began, "there is no third");
    // AV.60: from the creature already left, a second lead only when the enemy stands within the call itself
    currentCase = "left creature";
    auto const again = [](float yards, std::uint8_t shifts)
    {
        World made = Base();
        made.sims.push_back(Creature(2, yards, 0.0f, 3.0f));
        made.state.shifts = shifts;
        made.state.causes[0] = shifts ? 2 : 0;
        return Settle(made).began;
    };
    Check(7, again(11.5f, 0), "the margin decides the first lead");
    Check(7, !again(11.5f, 1), "a second lead from a left creature for the margin alone");
    Check(7, again(8.5f, 1), "a left creature the call reaches is not stepped away from");
    // The cause's keep-out holds while a lead runs, whatever the fight source lifted
    currentCase = "lifted cause";
    w = Base();
    w.x = 0.0f;
    w.sims[0].unit.x = -2.0f;
    w.sims.push_back(Creature(2, 5.0f, 3.0f, 2.0f, 9));
    w.state.shifts = 1;
    w.state.causes[0] = 2;
    w.state.lead.runs = true;
    w.state.lead.causeId = 2;
    w.state.lead.at = {10.0f, 0.0f};
    w.state.lead.endsMs = w.now + 20000;
    w.state.lead.enemies[0] = 1;
    w.state.lead.enemyCount = 1;
    float nearest = 100.0f;
    for (int i = 0; i < 25; ++i)
    {
        BuildFacts(w);
        SR::Entry lift = FS::UnitRow(SR::Kind::DefaultRank, 2);
        lift.rank = RankValue(Rank::FightKeepLow);
        SR::Replace(w.list, SourceValue(Steering::Source::Fight), &lift, 1, w.now, LAPSE_MS);
        ShiftRows(w);
        MoveBot(w);
        nearest = std::min(nearest, Dist(w.x, w.y, 5.0f, 3.0f));
        w.now += STEP_MS;
    }
    Check(3, nearest >= 5.0f - 0.3f, "a lead walks round its cause although the fight source lifted its keep-out");
}

// The bound through the layer's list, and the rank through Decide
void Layer()
{
    currentCase = "layer";
    World w = Rim();
    Settle(w);
    SR::Lapse(w.list, w.now + LAPSE_MS - 1);
    Check(6, SR::Holds(w.list, SourceValue(Steering::Source::Shift)), "a row stands until its lapse");
    SR::Lapse(w.list, w.now + LAPSE_MS);
    Check(6, !SR::Holds(w.list, SourceValue(Steering::Source::Shift)), "a row not renewed lapses");
    w = Rim();
    Settle(w);
    MoveBot(w);
    Check(12, SR::Holds(w.list, SourceValue(Steering::Source::Fight)) && w.x < -4.0f,
          "the shift wins against the fight's reach");
    Generator g(5);
    for (int i = 0; i < 20 && w.state.lead.runs; ++i)
        Advance(w, g, true, nullptr);
    Check(12, Dist(w.x, w.y, -9.0f, 0.0f) < 2.3f, "... to the end, the reach not buying a step back");
    w = Rim();
    Settle(w);
    w.sims[0].unit.allowedSpeed = 0.0f;  // held after the begin: the way out of its reach breaks the reach for good
    for (int i = 0; i < 10 && w.state.lead.runs; ++i)
        Advance(w, g, true, nullptr);
    Check(12, w.shift.ended == FS::End::Arrived, "... nor where the enemy does not follow");

    auto const decide = [](std::vector<SR::Entry> entries, std::vector<SR::Unit> units, int steps)
    {
        World at;
        at.units = std::move(units);
        SR::Replace(at.list, SourceValue(Steering::Source::Shift), entries.data(), entries.size(), at.now, 5000);
        for (int i = 0; i < steps; ++i)
            MoveBot(at);
        return SR::Point{at.x, at.y};
    };
    auto const to = [](float x, Rank rank)
    {
        SR::Entry entry;
        entry.x = x;
        entry.range = 1.0f;
        entry.rank = RankValue(rank);
        return entry;
    };
    SR::Entry const goal = to(-10.0f, Rank::FightShift);
    Check(12, decide({goal, to(10.0f, Rank::FightReach)}, {}, 3).x < -2.0f, "above the reach");
    for (Rank const rank : {Rank::Recover, Rank::FlightTrail, Rank::FlightReach, Rank::FlightHome, Rank::FightHold})
        Check(12, decide({goal, to(10.0f, rank)}, {}, 3).x > 2.0f, "below recovery, the flight and the hold");
    SR::Unit creature = Creature(2, -10.0f, 0.0f, 3.0f).unit;
    SR::Point const end = decide({goal}, {creature}, 60);
    Check(12, Dist(end.x, end.y, -10.0f, 0.0f) >= 6.0f - 0.3f, "a goal in a creature's keep-out is not walked into");
}

// AU12b's shift-back: the bot walked 14 yd from its start to beside a Bandit whose call reaches a creature 8 yd on,
// with a second one high above whose reach closes the clear ground. The way back is the point while the trail knows it
void WayBackKept()
{
    currentCase = "shift-back";
    auto const lead = [](SR::Point bot, float enemyY, std::vector<SR::Point> const& trail)
    {
        World w;
        w.x = bot.x;
        w.y = bot.y;
        w.reach = 3.3f;
        w.sims.push_back(Creature(1, 14.0f, enemyY, 20.0f));
        w.sims.back().unit.homeY = 10.0f;
        w.sims.back().unit.closesTo = 3.5f;
        Join(w.sims.back());
        w.sims.push_back(Creature(2, 22.0f, -1.0f, 5.0f));
        w.sims.push_back(Creature(3, 22.0f, 1.0f, 25.0f));
        w.sims.back().unit.z = 25.0f;
        w.sims.back().unit.bandYards = 7.0f;
        for (SR::Point const& point : trail)
            AR::KeepOnTrail(w.trail, 0, point.x, point.y, w.now - 5000);
        return Settle(w);
    };
    // The bot at the end of its walk, and beside the bandit it closed in on
    for (auto const& [botY, enemyY] : {std::pair{0.0f, 6.0f}, std::pair{1.4f, 5.6f}, std::pair{3.9f, 7.4f}})
    {
        SR::Point const bot{14.0f, botY};
        FS::Result const kept = lead(bot, enemyY, {{0.0f, 0.0f}, {10.4f, 0.0f}, {14.0f, 0.0f}});
        Check(5, kept.began && kept.lead.pass == FS::Pass::Back && kept.lead.at.x < 7.0f,
              "a trail with the start of the walk gives the way back");
        Check(5, !lead(bot, enemyY, {{14.0f, 0.0f}}).began, "a trail begun at the fight gives none");
    }
}

// A bot that starts each cast as the last one ends, in updates of 50 ms in PlayerbotAI::UpdateAI's order: the layer's
// step on its clock or at the cast's end, then the engine's pass, whose cast is refused while the bot moves
struct CasterRun
{
    std::int32_t firstMoveMs = -1;  // after the first cast's end
    std::int32_t servedMs = -1;     // ... and when `served` held first
    std::uint32_t longestWaitMs = 0;
    int casts = 0;
    int leads = 0;
};

template <typename Served>
CasterRun PlayCaster(World w, std::uint32_t castMs, std::uint32_t phaseMs, Served const& served)
{
    constexpr std::uint32_t UPDATE_MS = 50;
    constexpr std::uint32_t REACT_MS = 100;
    CasterRun run;
    std::uint32_t const begin = w.now;
    std::uint32_t const firstEnd = begin + castMs;
    std::uint32_t next = begin + phaseMs;
    std::uint32_t check = begin;
    std::uint32_t castEnd = begin;
    std::uint32_t refusedMs = 0;
    FP::CastWait wait;
    bool sawCast = false;
    Generator g(5);
    w.decision = SR::Decision{};
    w.castEndMs = castEnd = check = firstEnd;  // its first cast runs
    for (; w.now - begin < 20000; w.now += UPDATE_MS)
    {
        bool const casting = w.castEndMs > w.now;
        bool const ended = FP::CastEnded(sawCast, casting);
        if (ended || w.now >= next)
        {
            next = w.now + STEP_MS;
            sawCast = casting;
            if (casting)
                wait = FP::CastWait{};
            BuildFacts(w);
            w.facts.castEnded = ended;
            w.sinceMoveRefusedMs = refusedMs ? w.now - refusedMs : FP::NEVER_MS;
            w.facts.hasFightRow = FightRows(w);
            ShiftRows(w);
            run.leads += w.shift.began ? 1 : 0;
            SR::Point const at{w.x, w.y};
            MoveBot(w);  // the decision; the bot moves by the update below
            w.x = at.x;
            w.y = at.y;
        }
        bool const moves = w.decision.move == SR::Move::Go;
        if (moves)
        {
            Check(9, !casting, "a caster moves during its own cast");
            if (run.firstMoveMs < 0)
                run.firstMoveMs = static_cast<std::int32_t>(w.now - firstEnd);
            w.x += std::cos(w.decision.angle) * w.speed * 0.05f;
            w.y += std::sin(w.decision.angle) * w.speed * 0.05f;
            AR::KeepOnTrail(w.trail, 0, w.x, w.y, w.now);
        }
        if (w.castEndMs <= w.now && w.now >= check)
        {
            if (moves)
            {
                if (!FP::StepGoesFirst(wait, w.decision.move, w.steer.broken, w.steer.worstRank, w.now))
                {
                    refusedMs = w.now;
                    next = w.now;
                }
                check = w.now + REACT_MS;
            }
            else
            {
                run.longestWaitMs = std::max(run.longestWaitMs, w.now - castEnd);
                castEnd = check = w.castEndMs = w.now + castMs;
                ++run.casts;
            }
        }
        if (w.now % STEP_MS == 0)
        {
            MoveCreatures(w, g);
            Aggro(w);
        }
        if (run.servedMs < 0 && w.now >= firstEnd && served(w))
            run.servedMs = static_cast<std::int32_t>(w.now - firstEnd);
    }
    return run;
}

void Casters()
{
    currentCase = "caster";
    // A rooted enemy in range, a creature's keep-out 1 yd over the bot: the hold
    World hold;
    hold.role = FP::Role::Ranged;
    hold.reach = 30.0f;
    hold.sims.push_back(Creature(1, 25.0f, 0.0f, 20.0f));
    Join(hold.sims.back());
    hold.sims.back().unit.allowedSpeed = 0.0f;
    hold.sims.back().more.canMove = false;
    World back = hold;
    hold.sims.push_back(Creature(2, 0.0f, 7.0f, 5.0f, 2));
    // A melee enemy on the bot, a creature in its call: the lead
    World lead = Rim();
    lead.role = FP::Role::Ranged;
    lead.reach = 30.0f;
    // The rooted enemy beside the bot: Back
    back.allowBack = true;
    back.sims[0].unit.x = 2.5f;
    // Everything lasts: a creature that comes after the bot at its own speed keeps the keep-out broken
    for (std::uint32_t const castMs : {2100u, 5000u})
        for (std::uint32_t phaseMs = 0; phaseMs < STEP_MS; phaseMs += 50)
        {
            currentStep = static_cast<int>(castMs + phaseMs);
            lead.sims[0].callMs = lead.now + castMs + 2000;  // the enemy calls after the first cast
            CasterRun const held = PlayCaster(hold, castMs, phaseMs, [](World const& w)
                                              { return Dist(w.x, w.y, 0.0f, 7.0f) >= Radius(w, w.sims[1]) - 0.05f; });
            CasterRun const led =
                PlayCaster(lead, castMs, phaseMs, [](World const& w) { return w.shift.ended == FS::End::Arrived; });
            CasterRun const backed =
                PlayCaster(back, castMs, phaseMs, [](World const& w) { return Dist(w.x, w.y, 2.5f, 0.0f) >= 5.5f; });
            if (!tally.quiet)
                std::printf(
                    "caster of %u ms casts, step phase %3u: hold %d/%d ms, lead %d/%d (%d), back %d/%d, longest "
                    "waits %u %u %u\n",
                    castMs, phaseMs, held.firstMoveMs, held.servedMs, led.firstMoveMs, led.servedMs, led.leads,
                    backed.firstMoveMs, backed.servedMs, held.longestWaitMs, led.longestWaitMs, backed.longestWaitMs);
            for (CasterRun const& run : {held, led, backed})
            {
                Check(9, run.firstMoveMs >= 0 && run.firstMoveMs <= 200, "a caster steps at its first cast's end");
                Check(9, run.servedMs >= 0 && run.servedMs <= 2500, "... and the step is made before the next cast");
                Check(13, run.longestWaitMs <= FP::STEP_FIRST_MS + FP::REFUSED_HOLD_MS + 200,
                      "a cast waits longer than the bound");
                Check(13, run.casts >= 3, "the bot still casts");
            }
        }
    currentStep = -1;
}

void HandMade()
{
    currentSeed = 0;
    currentStep = -1;
    Points();
    Conditions();
    Leads();
    WayBackKept();
    Layer();
}

// --- Generated fights -------------------------------------------------------------------------------------------

struct Sum
{
    long fights = 0;
    long leads = 0;
    long clear = 0;
    long back = 0;
    long holds = 0;
    long second = 0;
    long boundUncast = 0;
    long joinedWith = 0;
    long joinedWithout = 0;
    std::array<long, static_cast<std::size_t>(FS::End::Count)> ends{};
    long resumed = 0;
};

World Generate(Generator& g)
{
    World w;
    float const kind = g.Range(0.0f, 1.0f);
    w.role = kind < 0.6f ? FP::Role::Melee : kind < 0.85f ? FP::Role::Ranged : FP::Role::Healer;
    w.reach = w.role == FP::Role::Melee ? 5.0f : g.Range(20.0f, 32.0f);
    w.allowBack = w.role != FP::Role::Melee && g.Chance(0.3f);
    w.petYards = g.Chance(0.15f) ? 3.0f : 0.0f;
    w.slope = g.Chance(0.25f) ? g.Range(-0.6f, 0.6f) : 0.0f;
    w.showsDead = g.Chance(0.5f);
    bool const crowded = g.Chance(0.2f);
    bool const caster = g.Chance(0.2f);
    bool const elsewhere = g.Chance(0.12f);  // the target fights somebody else
    float const angle = g.Range(0.0f, SR::TWO_PI);
    float const apart = w.role == FP::Role::Melee ? g.Range(1.5f, 6.0f) : g.Range(2.0f, w.reach);
    w.x = std::cos(angle) * apart;
    w.y = std::sin(angle) * apart;
    w.facing = angle + SR::TWO_PI / 2.0f;
    std::uint64_t id = 1;
    Sim target = Creature(id++, 0.0f, 0.0f, g.Range(5.0f, 20.0f));
    if (elsewhere)
    {
        target.unit.state = SR::UnitState::FightsOther;
        target.unit.allowedSpeed = 7.0f;
    }
    else
        Join(target);
    target.joined = false;
    float const homeYards = g.Range(0.0f, 24.0f);
    float const homeAngle = g.Range(0.0f, SR::TWO_PI);
    target.unit.homeX = std::cos(homeAngle) * homeYards;
    target.unit.homeY = std::sin(homeAngle) * homeYards;
    target.unit.attacksFromRange = caster;
    target.closes = caster && g.Chance(0.5f);
    target.sometimes = g.Chance(0.2f);
    target.castNextMs = w.now + g.Next() % 8000;
    target.callMs = w.now + 3000;
    w.sims.push_back(target);
    if (g.Chance(0.25f))
    {
        Sim add = Creature(id++, w.x + g.Range(-3.0f, 3.0f), w.y + g.Range(-3.0f, 3.0f), 8.0f, g.Chance(0.5f) ? 1 : 2);
        Join(add);
        add.joined = false;
        add.unit.attacksFromRange = g.Chance(0.15f);
        add.castNextMs = w.now + 1000;
        add.callMs = w.now + 3000;
        w.sims.push_back(add);
    }
    if (w.role == FP::Role::Healer)
    {
        Sim patient = Creature(id++, g.Range(-10.0f, 10.0f), g.Range(-10.0f, 10.0f), 0.0f);
        patient.unit.side = SR::Side::Ally;
        w.targetId = patient.unit.id;
        w.attackId = 0;
        w.sims.push_back(patient);
    }
    // Walls and holes before the creatures: a creature that would start on the bot at once is drawn back
    for (std::uint32_t n = g.Next() % 4; n > 0; --n)
    {
        float const at = g.Range(0.0f, SR::TWO_PI);
        float const yards = g.Range(3.0f, 18.0f);
        float const turn = g.Range(0.0f, SR::TWO_PI);
        float const half = g.Range(2.0f, 15.0f);
        SR::Point const mid{w.x + yards * std::cos(at), w.y + yards * std::sin(at)};
        SR::Point const side{half * std::cos(turn), half * std::sin(turn)};
        Wall wall{SR::Sub(mid, side), SR::Add(mid, side), true, true};
        std::uint32_t const type = g.Next() % 3;
        wall.sight = type != 1;   // a fence
        wall.ground = type != 2;  // a hedge
        w.walls.push_back(wall);
    }
    if (g.Chance(0.3f))
    {
        float const at = g.Range(0.0f, SR::TWO_PI);
        Hole hole{{w.x + 12.0f * std::cos(at), w.y + 12.0f * std::sin(at)}, g.Range(2.0f, 8.0f)};
        w.holes.push_back(hole);
    }
    auto const put = [&](Sim sim)
    {
        sim.unit.z = Height(w, sim.unit.x);
        if (g.Chance(0.1f))
            sim.unit.z += g.Range(4.0f, 14.0f);  // a ledge
        float const yards = Dist(sim.unit.x, sim.unit.y, w.x, w.y);
        if (sim.unit.aggroReach >= yards - 0.2f)
            sim.unit.aggroReach = std::max(0.0f, yards - g.Range(0.2f, 5.0f));
        w.sims.push_back(sim);
    };
    if (g.Chance(0.5f))  // a camp at the enemy
        for (std::uint32_t n = 1 + g.Next() % 4, i = 0; i < n; ++i)
        {
            float const at = g.Range(0.0f, SR::TWO_PI);
            float const yards = g.Range(6.0f, 14.0f);
            Sim sim = Creature(id++, yards * std::cos(at), yards * std::sin(at), g.Range(0.0f, 9.0f));
            sim.wanders = g.Chance(0.3f);
            put(sim);
        }
    std::uint32_t const others = crowded ? 14 + g.Next() % 14 : g.Next() % 9;
    for (std::uint32_t i = 0; i < others; ++i)
    {
        float const at = g.Range(0.0f, SR::TWO_PI);
        float const yards = g.Range(12.0f, 48.0f);
        Sim sim = Creature(id++, yards * std::cos(at), yards * std::sin(at), g.Range(3.0f, 20.0f),
                           1 + static_cast<int>(g.Next() % 3));
        float const does = g.Range(0.0f, 1.0f);
        sim.wanders = does < 0.45f;
        sim.more.onPath = does > 0.8f;
        sim.heading = g.Range(0.0f, SR::TWO_PI);
        sim.turnMs = w.now + 3000;
        if (g.Chance(0.1f))
        {
            sim.more.hostile = false;
            sim.unit.aggroReach = 0.0f;
        }
        put(sim);
    }
    if (crowded)
        w.nearMax = 8 + g.Next() % 6;
    if (g.Chance(0.6f))  // the way the bot came
    {
        float heading = g.Range(0.0f, SR::TWO_PI);
        std::array<SR::Point, 5> way{};
        SR::Point at{w.x, w.y};
        float step = g.Range(1.0f, 9.0f);
        for (SR::Point& point : way)
        {
            at = {at.x + step * std::cos(heading), at.y + step * std::sin(heading)};
            point = at;
            heading += g.Range(-0.7f, 0.7f);
            step = 10.1f;
        }
        for (std::size_t i = way.size(); i-- > 0;)
            AR::KeepOnTrail(w.trail, 0, way[i].x, way[i].y, w.now - 1000);
    }
    return w;
}

long Joined(World const& w)
{
    return static_cast<long>(std::count_if(w.sims.begin(), w.sims.end(), [](Sim const& sim) { return sim.joined; }));
}

long RunFight(std::uint32_t seed, bool shifts, Sum* sum)
{
    Generator g(seed);
    World w = Generate(g);
    Record rec;
    currentSeed = seed;
    std::uint32_t const killMs = w.now + 8000 + g.Next() % 25000;
    int const over = 60 + static_cast<int>(g.Next() % 90);
    bool const flight = g.Chance(0.2f);
    bool const turns = g.Chance(0.15f);
    bool killed = false;
    for (int step = 0; step < FIGHT_STEPS; ++step)
    {
        currentStep = step;
        if (w.role != FP::Role::Melee && w.castNextMs <= w.now)
        {
            w.castEndMs = w.now + 1000 + g.Next() % 2000;
            w.castNextMs = w.castEndMs + 200 + g.Next() % 2500;
        }
        if (g.Next() % 60 == 0)
        {
            w.foreignEndMs = w.now + 400 + g.Next() % 1600;
            w.foreignAngle = g.Range(0.0f, SR::TWO_PI);
        }
        if (!killed && w.now >= killMs)
        {
            killed = true;
            w.sims[0].more.dead = true;
            for (Sim const& sim : w.sims)
                if (OnBot(sim) && w.attackId)
                    w.attackId = w.targetId = sim.unit.id;
        }
        if (turns && step == 40 && !killed)
        {
            w.sims[0].unit.targetsBot = false;
            w.sims[0].unit.state = SR::UnitState::FightsOther;
        }
        w.flees = flight && step >= over - 10 && step < over;
        w.inFight = step < over || step > over + 1;
        if (step == over + 1)  // the next fight starts its own count
        {
            rec.begun = 0;
            rec.causes.clear();
        }
        Advance(w, g, shifts, sum ? &rec : nullptr);
    }
    if (sum)
    {
        ++sum->fights;
        sum->clear += rec.clear;
        sum->back += rec.back;
        sum->leads += rec.clear + rec.back;
        sum->holds += rec.holds;
        sum->boundUncast += rec.boundUncast;
        sum->resumed += rec.resumed;
        sum->second += rec.begun > 1 ? 1 : 0;
        for (std::size_t i = 0; i < rec.ends.size(); ++i)
            sum->ends[i] += rec.ends[i];
    }
    return Joined(w);
}

// Generated fights; the failing checks found
long Search(int fights, bool report)
{
    long const before = tally.failed;
    currentCase = "generated";
    Sum sum;
    for (int i = 0; i < fights; ++i)
    {
        std::uint32_t const seed = 1000u + static_cast<std::uint32_t>(i);
        sum.joinedWith += RunFight(seed, true, &sum);
        if (report)
            sum.joinedWithout += RunFight(seed, false, nullptr);
    }
    currentSeed = 0;
    currentStep = -1;
    long const found = tally.failed - before;
    if (report)
    {
        std::printf("generated fights: %d of %d steps; counterexamples: %ld\n", fights, FIGHT_STEPS, found);
        std::printf("leads: %ld (%ld to clear ground, %ld back), second leads %ld, steps with the hold %ld\n",
                    sum.leads, sum.clear, sum.back, sum.second, sum.holds);
        std::printf(
            "ends: arrived %ld, passed %ld, cause gone %ld, cause joined %ld, enemy left %ld, enemies dead "
            "%ld, fight over %ld, flight %ld, stopped %ld, bound %ld (%ld of them "
            "with no cast and no other move), closed %ld; %ld went on after another move\n",
            sum.ends[1], sum.ends[2], sum.ends[3], sum.ends[4], sum.ends[5], sum.ends[6], sum.ends[7], sum.ends[8],
            sum.ends[9], sum.ends[10], sum.boundUncast, sum.ends[11], sum.resumed);
        std::printf("joiners in this toy world: %ld with the rule, %ld without\n", sum.joinedWith, sum.joinedWithout);
        Check(0, sum.clear > 100 && sum.back > 100 && sum.second > 20 && sum.holds > 1000,
              "the search exercises both passes, second leads and the hold");
    }
    return found;
}

struct MutantRow
{
    FS::Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 30> MUTANTS{{
    {FS::Mutant::SightNotAsked, "does not ask whether the bot sees the ground", 5},
    {FS::Mutant::ViewNotAsked, "does not ask whether the picture vouches for the ground", 5},
    {FS::Mutant::BackPreferred, "prefers the way back", 5},
    {FS::Mutant::EarlierCauseForgotten, "forgets the earlier leads' causes", 7},
    {FS::Mutant::LeftKeepsMargin, "steps away from a left creature for the margin alone", 7},
    {FS::Mutant::LeadsNoEnemy, "leads with nobody on the bot", 10},
    {FS::Mutant::TargetElsewhere, "leads while its target fights somebody else", 10},
    {FS::Mutant::AnswerNotAsked, "does not ask whether a creature answers the enemy", 2},
    {FS::Mutant::SightFromEnemy, "asks sight from where the enemy stands now", 3},
    {FS::Mutant::PathIsCause, "takes a creature on a path for a cause", 4},
    {FS::Mutant::HoldsAlways, "holds the region with nothing near", 2},
    {FS::Mutant::NoBound, "never ends a lead by time", 6},
    {FS::Mutant::NoLeash, "does not measure the enemy's home", 8},
    {FS::Mutant::BeginsCasting, "begins during the bot's cast", 9},
    {FS::Mutant::NoDrops, "drops no keep-out of the bot's enemies", 10},
    {FS::Mutant::LeadsCaster, "leads a caster", 11},
    {FS::Mutant::LeadsCasting, "leads an enemy that casts", 11},
    {FS::Mutant::RankBelowReach, "ranks the shift below the reach", 12},
    {FS::Mutant::GroundNotAsked, "does not ask the ground", 5},
    {FS::Mutant::ShiftsUncounted, "does not count the leads", 6},
    {FS::Mutant::WayNotTested, "tests the point and not the way", 3},
    {FS::Mutant::CauseStaysLifted, "leaves the cause's keep-out lifted", 3},
    {FS::Mutant::ResumesPassed, "resumes a point the bot has passed", 6},
    {FS::Mutant::ResumesUntested, "resumes a point without its tests", 5},
    {FS::Mutant::HoldsUnseen, "holds the region without sight of the target", 5},
    {FS::Mutant::ShooterAwaits, "waits at a pull's point though it attacks from range", 6},
    {FS::Mutant::PullNotAwaited, "does not wait at a pull's point", 6},
    {FS::Mutant::PullJoinIgnored, "goes back with a pull's enemy though a second one fights the bot", 6},
    {FS::Mutant::CastsThoughDue, "lets a cast begin while a lead is due", 9},
    {FS::Mutant::DueForEver, "holds the casts back for as long as no place is found", 9},
}};

// The wrong rules between casts, on the casters
void CastMutants()
{
    struct Row
    {
        FP::Mutant fight;
        FS::Mutant shift;
        char const* rule;
    };
    for (Row const& row : {Row{FP::Mutant::CastEndNotDue, FS::Mutant::None, "does not step at the cast's end"},
                           Row{FP::Mutant::RefusalAlwaysHolds, FS::Mutant::None, "holds after every refused cast"},
                           Row{FP::Mutant::None, FS::Mutant::GapCutShort, "cuts the search short between two casts"}})
    {
        Tally const kept = tally;
        tally = Tally{};
        tally.quiet = true;
        FP::mutant = row.fight;
        FS::mutant = row.shift;
        Casters();
        FP::mutant = FP::Mutant::None;
        FS::mutant = FS::Mutant::None;
        long const found = tally.failedBy[9];
        tally = kept;
        currentCase = "mutants";
        std::printf("mutant \"%s\": %s by invariant 9 (%ld hand-made)\n", row.rule, found ? "caught" : "NOT caught",
                    found);
        Check(0, found > 0, "a wrong rule went uncaught");
    }
}

void Mutants()
{
    for (MutantRow const& row : MUTANTS)
    {
        Tally const kept = tally;
        tally = Tally{};
        tally.quiet = true;
        FS::mutant = row.mutant;
        HandMade();
        long const hand = tally.failedBy[row.invariant];
        Search(MUTANT_FIGHTS, false);
        FS::mutant = FS::Mutant::None;
        Tally const found = tally;
        tally = kept;
        currentCase = "mutants";
        bool const caught = found.failedBy[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by invariant %d (%ld hand-made, %ld generated; failing:", row.rule,
                    caught ? "caught" : "NOT caught", row.invariant, hand, found.failedBy[row.invariant] - hand);
        for (int i = 0; i <= INVARIANTS; ++i)
            if (found.failedBy[i])
                std::printf(" %d", i);
        std::printf(")\n");
        Check(0, caught, "a wrong rule went uncaught");
    }
}

// The dearest steady step: a full picture, a search that refuses everything
void Timing()
{
    currentCase = "timing";
    World w = Rim();
    for (std::uint64_t id = 10; w.sims.size() < SR::UNITS_MAX; ++id)
    {
        float const angle = static_cast<float>(id) * 0.7f;
        w.sims.push_back(Creature(id, 40.0f * std::cos(angle), 40.0f * std::sin(angle), 5.0f));
    }
    w.groundHidden = true;
    w.trail = AR::Trail{};
    BuildFacts(w);
    w.facts.hasFightRow = true;
    WorldAsks const asks{w};
    constexpr int calls = 20000;
    FS::State state;
    std::uint32_t most = 0;
    std::size_t sink = 0;
    auto const start = std::chrono::steady_clock::now();
    for (int i = 0; i < calls; ++i)
    {
        w.facts.nowMs += STEP_MS;
        FS::Result const r = FS::Step(w.facts, state, asks, w.rows.data(), w.rows.size());
        state = r.state;
        most = std::max(most, r.tests);
        sink += r.count;
    }
    double const us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / calls;
    std::printf(
        "time per call, %zu units, a search that finds nothing (the test's asks in it): %.2f us, at most %u "
        "asks%s\n",
        w.facts.unitCount, us, most, sink ? "." : "");
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 2 && std::strcmp(argv[1], "trace") == 0)
    {
        tracing = true;
        Sum sum;
        currentCase = "trace";
        RunFight(static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10)), true, &sum);
        return 0;
    }
    HandMade();
    Casters();
    Tally const hand = tally;
    Search(FIGHTS, true);
    Mutants();
    CastMutants();
    for (int i = 1; i <= INVARIANTS; ++i)
    {
        std::printf("invariant %d: %ld checks passed (%ld hand-made), %ld failed\n", i, tally.passedBy[i],
                    hand.passedBy[i], tally.failedBy[i]);
        currentCase = "invariants";
        Check(0, tally.passedBy[i] > 0, "an invariant has no passing check");
    }
    Timing();
    std::printf("fight-shift: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
