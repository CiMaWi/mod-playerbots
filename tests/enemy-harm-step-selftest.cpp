/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of the step out of the harms around enemies (src/Ai/Steering/EnemyHarmStepRules.h, awareness-7 AZ9a2): named
// cases for each role, then random fights played forward with FightPlaceRules::Entries and SteeringRules::Decide on a
// flat floor. No ranged bot ends in a circle while a place in its range is free; no melee bot runs to and fro between
// two pulses or loses its target to them; every bot that a death makes leave is out when it strikes; no tank leaves for
// anything else. Each mutant must fail. Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /W4 /WX /O2 /I src/Ai/Steering tests/enemy-harm-step-selftest.cpp

#define ENEMY_HARM_STEP_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <random>
#include <string>

#include "EnemyHarmStepRules.h"

namespace
{
using namespace EnemyHarmRules;
namespace FP = FightPlaceRules;
namespace SR = SteeringRules;
using FP::AreaSource;
using FP::Role;

int failed = 0;
int passed = 0;
bool quiet = false;
bool tracing = false;  // `enemy-harm-step-selftest <seed>`: that seed's two fights, step by step
std::map<std::string, int> failures;

void Check(bool ok, char const* what, int fight = -1)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    if (!quiet && ++failures[what] <= 3)
        std::printf("FAILED: %s (fight %d)\n", what, fight);
}

// A fight on a flat floor: the bot, its target, and the harms around enemies (the target may be one)
struct Fight
{
    FP::Facts f;
    SR::Unit target;
    Harms harms;
    std::array<FP::Area, FP::AREAS_MAX> ground{};
    std::size_t groundCount = 0;
    std::array<FP::Area, FP::AREAS_MAX> areas{};
    StepMemory memory;
    FP::Memory place;
    SR::Memory steer;
    float facing = 0.0f;
    Weighed weighed;
};

Fight Base(Role role, float reach, float x, float y)
{
    Fight w;
    w.f.nowMs = 1000;
    w.f.inFight = true;
    w.f.x = x;
    w.f.y = y;
    w.f.speed = 7.0f;
    w.f.health = 5000.0f;
    w.f.role = role;
    w.f.targetId = 1;
    w.f.reach = reach;
    w.target.id = 1;
    w.target.aggroReach = 10.0f;
    w.target.state = SR::UnitState::FightsBot;
    return w;
}

void Put(Fight& w, std::uint64_t enemy, Kind kind, float x, float y, float radius, float amount, float life = 1000.0f)
{
    Harm harm;
    harm.enemyId = enemy;
    harm.kind = kind;
    harm.x = x;
    harm.y = y;
    harm.radius = radius;
    harm.damage = amount;
    harm.damagePerSecond = kind == Kind::Pulse ? amount : 0.0f;
    harm.lifeSeconds = life;
    harm.fought = true;
    w.harms.each[w.harms.count++] = harm;
}

float To(Fight const& w, Harm const& harm) { return std::hypot(w.f.x - harm.x, w.f.y - harm.y); }
float ToTarget(Fight const& w) { return std::hypot(w.f.x - w.target.x, w.f.y - w.target.y); }

void Weighs(Fight& w)
{
    Stepper me;
    me.nowMs = w.f.nowMs;
    me.at = {w.f.x, w.f.y};
    me.speed = w.f.speed;
    me.health = w.f.health;
    me.role = w.f.role;
    me.targetId = w.f.targetId;
    me.targetSeen = true;
    me.target = {w.target.x, w.target.y};
    me.reach = w.f.reach;
    w.weighed = Weigh(me, w.harms, w.ground.data(), w.groundCount, w.memory);
    w.f.areaCount = Join(me.at, w.ground.data(), w.groundCount, w.weighed, w.areas.data());
}

// One step of 0.2 s
void Step(Fight& w)
{
    Weighs(w);
    bool const ours = true;
    w.f.units = &w.target;
    w.f.unitCount = 1;
    w.f.fightsUs = &ours;
    w.f.areas = w.areas.data();
    std::array<SR::Entry, SR::LIST_MAX> entries{};
    FP::Result const r = FP::Entries(w.f, w.place, entries.data(), entries.size());
    w.place = r.memory;
    if (r.count)
    {
        SR::Input in;
        in.bot.x = w.f.x;
        in.bot.y = w.f.y;
        in.bot.facing = w.facing;
        in.bot.speed = w.f.speed;
        in.units = &w.target;
        in.unitCount = 1;
        in.entries = entries.data();
        in.entryCount = r.count;
        in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
        in.memory = w.steer;
        in.nowMs = w.f.nowMs;
        SR::Output const out = SR::Decide(in,
                                          [&w](float angle, float yards)
                                          {
                                              SR::GroundAnswer floor;
                                              floor.status = SR::Ground::Floor;
                                              floor.reached = yards;
                                              floor.endX = w.f.x + std::cos(angle) * yards;
                                              floor.endY = w.f.y + std::sin(angle) * yards;
                                              return floor;
                                          });
        w.steer = out.memory;
        if (out.decision.move == SR::Move::Go)
        {
            w.f.x += std::cos(out.decision.angle) * w.f.speed * SR::STEP_SECONDS;
            w.f.y += std::sin(out.decision.angle) * w.f.speed * SR::STEP_SECONDS;
            w.facing = out.decision.angle;
        }
    }
    w.f.nowMs += 200;
    if (!tracing)
        return;
    std::printf("%u bot %.1f %.1f target %.1f %.1f reach %.0f covered %d stays %d |", w.f.nowMs, w.f.x, w.f.y,
                w.target.x, w.target.y, w.f.reach, r.covered, r.stays);
    for (std::size_t i = 0; i < w.harms.count; ++i)
    {
        Harm const& harm = w.harms.each[i];
        std::printf(" %s%s%s %.1f %.1f r %.1f life %.1f in %.1f", harm.kind == Kind::Pulse ? "pulse" : "death",
                    w.memory.kept[i].out ? " out" : "", w.memory.kept[i].lost ? " lost" : "", harm.x, harm.y,
                    harm.radius, harm.lifeSeconds, harm.radius - To(w, harm));
    }
    std::printf("\n");
}

bool Leaves(Fight& w, std::size_t harm)
{
    Weighs(w);
    for (std::size_t i = 0; i < w.weighed.count; ++i)
        if (w.weighed.out[i].x == w.harms.each[harm].x && w.weighed.out[i].y == w.harms.each[harm].y)
            return true;
    return false;
}

void Deaths()
{
    for (Role const role : {Role::Melee, Role::Tank, Role::Ranged, Role::Healer})
    {
        bool const far = role == Role::Ranged || role == Role::Healer;
        bool const tank = role == Role::Tank;
        Fight w = Base(role, far ? 30.0f : 5.0f, 3.0f, 0.0f);
        Put(w, 1, Kind::Death, 0.0f, 0.0f, 8.0f, 1000.0f, 30.0f);
        Check(Leaves(w, 0) == far, "a far death: only who fights from afar keeps out");
        w.harms.each[0].lifeSeconds = 2.5f;
        Check(Leaves(w, 0) == !tank, "a near death: all but a tank it does not kill leave");
        Check(tank == (w.weighed.stays == AreaSource::Death), "a tank in the circle of a near death is said to stay");
        w.harms.each[0].damage = 5000.0f;
        Check(Leaves(w, 0), "a near death that kills: everybody leaves");
    }
    Fight w = Base(Role::Tank, 5.0f, 3.0f, 0.0f);
    Put(w, 1, Kind::Death, 0.0f, 0.0f, 8.0f, 3000.0f, 2.5f);
    Put(w, 2, Kind::Death, 2.0f, 2.0f, 8.0f, 3000.0f, 2.5f);
    Check(Leaves(w, 0) && Leaves(w, 1), "a tank leaves two near deaths that kill it together");
    Fight apart = Base(Role::Tank, 5.0f, 3.0f, 0.0f);
    Put(apart, 1, Kind::Death, 0.0f, 0.0f, 8.0f, 3000.0f, 2.5f);
    Put(apart, 2, Kind::Death, 20.0f, 0.0f, 8.0f, 3000.0f, 2.5f);
    Check(!Leaves(apart, 0), "... but not one that kills it only with a death it stands outside of");

    Fight alone = Base(Role::Melee, 5.0f, 3.0f, 0.0f);
    Put(alone, 1, Kind::Death, 0.0f, 0.0f, 8.0f, 1000.0f, 2.0f);
    alone.harms.each[0].fought = false;
    Check(!Leaves(alone, 0), "nobody else fights it: the bot finishes it");

    Fight held = Base(Role::Melee, 5.0f, 3.0f, 0.0f);
    Put(held, 1, Kind::Death, 0.0f, 0.0f, 8.0f, 1000.0f, 2.9f);
    held.harms.each[0].health = 5000.0f;
    bool out = Leaves(held, 0);
    held.f.x = 9.6f;
    for (int i = 0; i < 40; ++i)
    {
        held.f.nowMs += 200;
        held.harms.each[0].lifeSeconds = 5.0f - 0.1f * static_cast<float>(i);
        held.harms.each[0].health = 5000.0f - 100.0f * static_cast<float>(i);
        out = out && Leaves(held, 0);
    }
    Check(out, "once out it waits while the health falls, whatever the forecast says of it");
    held.harms.each[0].lifeSeconds = 20.0f;
    Check(!Leaves(held, 0), "a creature healed to a long life: the bot goes back");
    held.harms.each[0].lifeSeconds = 1.0f;
    Check(Leaves(held, 0), "... and leaves again at the next near death");
    held.f.nowMs += DEATH_WAIT_MS;
    Check(!Leaves(held, 0), "a life that falls no more: the bot goes back");
    held.f.nowMs += 200;
    held.f.x = 3.0f;
    Check(!Leaves(held, 0), "... and stays to finish it");
}

void Pulses()
{
    for (Role const role : {Role::Melee, Role::Tank, Role::Ranged, Role::Healer})
    {
        bool const far = role == Role::Ranged || role == Role::Healer;
        Fight w = Base(role, far ? 30.0f : 5.0f, 3.0f, 0.0f);
        Put(w, 2, Kind::Pulse, 5.0f, 0.0f, 5.0f, 100.0f);
        Check(Leaves(w, 0) == (role != Role::Tank),
              "a pulse that leaves a place beside the target: all but a tank leave");
        Fight at = Base(role, far ? 30.0f : 5.0f, 3.0f, 0.0f);
        Put(at, 1, Kind::Pulse, 0.0f, 0.0f, 8.0f, 100.0f);
        Check(Leaves(at, 0) == far, "a pulse over the whole melee reach: only who fights from afar leaves");
        Check(far == (at.weighed.stays == AreaSource::Ground), "who stays in a pulse is said to stay");
        at.harms.each[0].follows = true;
        Check(!Leaves(at, 0), "a pulse that runs after the bot is not run from");
    }
    Fight w = Base(Role::Melee, 5.0f, 0.0f, 3.0f);
    Put(w, 2, Kind::Pulse, 7.0f, 0.0f, 6.5f, 100.0f);
    Put(w, 3, Kind::Pulse, -7.0f, 0.0f, 6.5f, 200.0f);
    w.harms.each[0].radius = w.harms.each[1].radius = 9.0f;
    bool const second = Leaves(w, 1);
    w.f.x = 2.0f;
    Check(!Leaves(w, 0) && second == Leaves(w, 1), "two pulses without a place between: the same one is left anywhere");
    Fight g = Base(Role::Melee, 5.0f, 3.0f, 0.0f);
    Put(g, 2, Kind::Pulse, 5.0f, 0.0f, 5.0f, 100.0f);
    g.ground[g.groundCount++] = {-5.0f, 0.0f, 8.0f, 50.0f, 0.0f};
    Check(!Leaves(g, 0), "a pulse whose free place lies in a ground area is no place");
    Fight one = Base(Role::Ranged, 30.0f, 3.0f, 0.0f);
    Put(one, 1, Kind::Pulse, 0.0f, 0.0f, 10.0f, 1.0f);
    Check(Leaves(one, 0) && one.weighed.out[0].damagePerSecond >= FightAreaRules::UNKNOWN_DPS,
          "a pulse that states about 1 damage counts as unknown");
    Put(one, 1, Kind::Pulse, 0.0f, 0.0f, 12.0f, 50.0f);
    Check(Leaves(one, 0) && one.weighed.count == 1 && one.weighed.out[0].radius == 12.0f,
          "two pulses of one enemy are one area, the wider");

    Fight wide = Base(Role::Ranged, 30.0f, 3.0f, 0.0f);
    Put(wide, 1, Kind::Pulse, 0.0f, 0.0f, 25.0f, 100.0f);
    wide.ground[wide.groundCount++] = {5.0f, 0.0f, 3.0f, 50.0f, 0.0f};
    Weighs(wide);
    Check(wide.f.areaCount == 2 && wide.areas[0].source == AreaSource::Pulse && wide.areas[0].radius == 25.0f &&
              wide.areas[1].source == AreaSource::Ground,
          "a wide circle joins the areas on the ground, each with its source, the nearest edge first");

    // The place is free, but the target keeps away from the bot
    Fight lost = Base(Role::Melee, 5.0f, 12.0f, 0.0f);
    Put(lost, 2, Kind::Pulse, 5.0f, 0.0f, 5.0f, 100.0f);
    bool const first = Leaves(lost, 0);
    lost.f.nowMs += PULSE_WAIT_MS;
    Leaves(lost, 0);
    lost.f.nowMs += 200;
    Check(first && !Leaves(lost, 0), "a melee bot kept from its target goes into the pulse");
    lost.f.targetId = 9;
    lost.target.id = 9;
    Check(Leaves(lost, 0), "... until it has another target");
}

// Whether a place in the bot's reach lies outside every circle, by a fine grid
bool PlaceIn(Fight const& w)
{
    float const grid = w.f.reach / 20.0f;
    for (float x = -w.f.reach; x <= w.f.reach; x += grid)
        for (float y = -w.f.reach; y <= w.f.reach; y += grid)
        {
            if (x * x + y * y > w.f.reach * w.f.reach)
                continue;
            bool free = true;
            for (std::size_t i = 0; free && i < w.harms.count; ++i)
                free = std::hypot(w.target.x + x - w.harms.each[i].x, w.target.y + y - w.harms.each[i].y) >=
                       KeepOut(w.harms.each[i].radius);
            if (free)
                return true;
        }
    return false;
}

struct Run
{
    std::mt19937 rng;
    float In(float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); }
    int Of(int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng); }
};

int played[4] = {};
int free_[4] = {};
int struck = 0;

// Harms that stand still; the target may drift or sway, and take its own along
void PulseFight(int seed)
{
    Run run{std::mt19937(static_cast<unsigned>(seed))};
    Role const role = static_cast<Role>(seed % 4);
    bool const far = role == Role::Ranged || role == Role::Healer;
    float const angle = run.In(0.0f, SR::TWO_PI);
    float const from = far ? run.In(5.0f, 28.0f) : run.In(1.0f, 4.0f);
    Fight w = Base(role, far ? 30.0f : 5.0f, from * std::cos(angle), from * std::sin(angle));
    w.f.health = run.In(2000.0f, 20000.0f);
    int const count = run.Of(1, 3);
    for (int i = 0; i < count; ++i)
    {
        bool const isTarget = i == 0 && run.Of(0, 1);
        float const side = run.In(0.0f, SR::TWO_PI);
        float const off = isTarget ? 0.0f : run.In(2.0f, 14.0f);
        Put(w, isTarget ? 1 : 2 + static_cast<std::uint64_t>(i), run.Of(0, 3) ? Kind::Pulse : Kind::Death,
            off * std::cos(side), off * std::sin(side), run.In(3.0f, 14.0f), run.In(1.0f, 1500.0f));
    }
    float const drift = run.Of(0, 2) ? 0.0f : run.In(0.2f, 1.0f);
    bool const sways = run.Of(0, 2) == 0;
    int changes = 0;  // of what the bot leaves, and with nothing moving but itself its ways over a circle's edge
    std::array<bool, HARMS_MAX> in{};
    std::array<bool, HARMS_MAX> leaves{};
    bool tankLeft = false;
    int far_ = 0;
    constexpr int STEPS = 150;
    for (int step = 0; step < STEPS; ++step)
    {
        if (step < 50 || sways)
        {
            if (step < 50)
                w.target.x += drift * SR::STEP_SECONDS;
            if (sways && step % 5 == 0)
                w.target.y = run.In(-0.4f, 0.4f);
            for (std::size_t i = 0; i < w.harms.count; ++i)
                if (w.harms.each[i].enemyId == 1)
                {
                    w.harms.each[i].x = w.target.x;
                    w.harms.each[i].y = w.target.y;
                }
        }
        Step(w);
        tankLeft = tankLeft || w.weighed.count > 0;
        for (std::size_t i = 0; i < w.harms.count; ++i)
        {
            bool const now = To(w, w.harms.each[i]) < w.harms.each[i].radius;
            changes += step > 0 && drift <= 0.0f && !sways && now != in[i];
            in[i] = now;
            changes += step > 0 && w.memory.kept[i].out != leaves[i];
            leaves[i] = w.memory.kept[i].out;
        }
        far_ += step >= STEPS - 25 && ToTarget(w) > w.f.reach + 0.1f;
    }
    ++played[seed % 4];
    if (role == Role::Tank)
    {
        Check(!tankLeft, "no tank leaves a pulse or a far death", seed);
        return;
    }
    if (!far)
    {
        Check(changes <= 2 * count + 2, "no melee bot runs to and fro", seed);
        Check(far_ == 0, "no melee bot loses its target to a pulse", seed);
        return;
    }
    if (!PlaceIn(w))
        return;
    ++free_[seed % 4];
    bool out = true;
    for (std::size_t i = 0; i < w.harms.count; ++i)
        out = out && To(w, w.harms.each[i]) >= w.harms.each[i].radius;
    Check(out, "no ranged bot ends in a circle while a place in its range is free", seed);
}

// Creatures that die under the group's damage, by a forecast that errs by a fifth
void DeathFight(int seed)
{
    Run run{std::mt19937(static_cast<unsigned>(seed))};
    Role const role = static_cast<Role>(seed % 4);
    bool const far = role == Role::Ranged || role == Role::Healer;
    Fight w = Base(role, far ? 30.0f : 5.0f, far ? 20.0f : 3.0f, 0.0f);
    int const count = run.Of(1, 3);
    std::array<float, HARMS_MAX> life{};
    float sum = 0.0f;
    for (int i = 0; i < count; ++i)
    {
        life[i] = run.In(4.0f, 12.0f);
        float const damage = run.In(500.0f, 9000.0f);
        sum += damage;
        Put(w, 1 + static_cast<std::uint64_t>(i), Kind::Death, i ? run.In(-4.0f, 4.0f) : 0.0f,
            i ? run.In(-4.0f, 4.0f) : 0.0f, run.In(5.0f, 12.0f), damage, life[i]);
    }
    for (int step = 0; step < 75 && w.harms.count; ++step)
    {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < w.harms.count; ++i)
        {
            life[i] -= SR::STEP_SECONDS;
            Harm harm = w.harms.each[i];
            if (life[i] <= 0.0f)
            {
                bool const hit = To(w, harm) < harm.radius;
                struck += !hit;
                bool const leaves = role != Role::Tank || harm.damage >= w.f.health;
                Check(!hit || !leaves, "who leaves a death is out when it strikes", seed);
                continue;
            }
            harm.lifeSeconds = life[i] * run.In(0.8f, 1.2f);
            harm.health = life[i] * 1000.0f;
            life[kept] = life[i];
            w.harms.each[kept++] = harm;
        }
        w.harms.count = kept;
        Step(w);
        if (role == Role::Tank && sum < w.f.health)
            Check(!w.weighed.count, "no tank leaves deaths it survives", seed);
    }
}

void All(int fights)
{
    Deaths();
    Pulses();
    for (int seed = 0; seed < fights; ++seed)
    {
        PulseFight(seed);
        DeathFight(seed);
    }
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1)
    {
        tracing = true;
        PulseFight(std::atoi(argv[1]));
        tracing = std::printf("death fight\n") > 0;
        DeathFight(std::atoi(argv[1]));
        return 0;
    }
    All(10000);
    int const honestPassed = passed;
    int honestFailed = failed;
    for (auto const& [what, times] : failures)
        std::printf("%d times: %s\n", times, what.c_str());
    std::printf("pulse fights by role %d %d %d %d; with a free place %d %d; deaths struck nobody %d\n", played[0],
                played[1], played[2], played[3], free_[2], free_[3], struck);
    Check(free_[2] > 1000 && free_[3] > 1000 && struck > 5000, "the fights reach what they check");

    struct Named
    {
        StepMutant mutant;
        char const* name;
    };
    quiet = true;
    int caught = 0;
    int mutants = 0;
    for (Named const& each :
         {Named{StepMutant::TankLeaves, "TankLeaves"}, Named{StepMutant::MeleeAlwaysOut, "MeleeAlwaysOut"},
          Named{StepMutant::NearestFirst, "NearestFirst"}, Named{StepMutant::SameMargin, "SameMargin"},
          Named{StepMutant::PulseNeverLost, "PulseNeverLost"}, Named{StepMutant::DeathNeverLost, "DeathNeverLost"},
          Named{StepMutant::DeathForgotten, "DeathForgotten"}, Named{StepMutant::AloneToo, "AloneToo"},
          Named{StepMutant::FollowerToo, "FollowerToo"}, Named{StepMutant::OneDeathCounts, "OneDeathCounts"},
          Named{StepMutant::SmallIsHarmless, "SmallIsHarmless"}, Named{StepMutant::DeathByCircle, "DeathByCircle"}})
    {
        failed = 0;
        stepMutant = each.mutant;
        All(3000);
        ++mutants;
        caught += failed > 0;
        std::printf("mutant %s: %s (%d checks)\n", each.name, failed ? "caught" : "NOT CAUGHT", failed);
    }
    stepMutant = StepMutant::None;
    honestFailed += mutants - caught;

    for (int const harms : {0, 1, 8})
    {
        Fight w = Base(Role::Melee, 5.0f, 3.0f, 0.0f);
        for (int i = 0; i < harms; ++i)
            Put(w, 1 + static_cast<std::uint64_t>(i), i % 2 ? Kind::Death : Kind::Pulse, static_cast<float>(i), 9.0f,
                8.0f, 100.0f, 3.0f);
        constexpr int TIMES = 200000;
        std::size_t sum = 0;
        auto const from = std::chrono::steady_clock::now();
        for (int i = 0; i < TIMES; ++i)
        {
            w.f.x = 3.0f + 0.001f * static_cast<float>(i % 100);
            Weighs(w);
            sum += w.f.areaCount;
        }
        double const ns =
            std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - from).count() / TIMES;
        std::printf("one step with %d harms weighed: %.0f ns (%zu)\n", harms, ns, sum);
    }
    std::printf("enemy-harm-step: %d passed, %d failed, mutants %d of %d caught\n", honestPassed, honestFailed, caught,
                mutants);
    return honestFailed ? 1 : 0;
}
