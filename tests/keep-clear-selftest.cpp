/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */
// awareness-9 BE3: out of the reach of a slow creature that nothing can hurt (KeepClearRules.h), its conditions, and
// the steps the layer's rule (SteeringRules::Decide) makes of them on flat ground with walls: at peace, in a fight
// whose target stands beside the creature, during a cast, in a corner
#define KEEP_CLEAR_MUTANTS
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

#include "KeepClearRules.h"
#include "SteeringSourceRules.h"

namespace
{
using namespace KeepClearRules;
using Steering::Rank;
using Steering::RankValue;
using Steering::Source;
using Steering::SourceValue;
using SteeringRules::Add;
using SteeringRules::Entry;
using SteeringRules::Kind;
using SteeringRules::Length;
using SteeringRules::Move;
using SteeringRules::Point;
using SteeringRules::Scale;
using SteeringRules::Sub;
using SteeringRules::Unit;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    ok ? ++passed : ++failed;
    if (!ok)
        std::printf("FAIL %s\n", what);
}

constexpr float RUN = 7.0f;
constexpr float SLOW = 2.0f;
constexpr float REACH = 5.0f;
constexpr float TICK = SteeringRules::STEP_SECONDS;
constexpr std::uint64_t FOE = 11;
constexpr std::uint64_t TARGET = 12;

Foe Slow(float yards)
{
    Foe foe;
    foe.id = FOE;
    foe.creature = true;
    foe.afterBot = true;
    foe.immuneSchools = ALL_SCHOOLS;
    foe.endlessSchools = ALL_SCHOOLS;
    foe.speed = SLOW;
    foe.yards = yards;
    foe.reach = REACH;
    return foe;
}

Self Runs() { return {RUN, false, 0.0f}; }

void TestConditions()
{
    Foe const near = Slow(REACH + 1.0f);
    Check(Keeps(near, Runs(), false), "immune and slow: kept away from");
    Foe foe = near;
    foe.speed = RUN * 8.0f / 7.0f;
    Check(!Keeps(foe, Runs(), false) && !Keeps(foe, Runs(), true), "immune and fast: not");
    foe.speed = RUN;
    Check(!Keeps(foe, Runs(), false), "immune and as fast as the bot: not");
    foe = near;
    foe.speed = 0.0f;
    Check(Keeps(foe, Runs(), false), "immune and held where it is: kept away from");
    foe = near;
    foe.endlessSchools = 0;
    Check(!Keeps(foe, Runs(), false), "a shield of 8 s: not");
    foe.endlessSchools = 0x01;
    Check(!Keeps(foe, Runs(), false), "immune to one school for good, to the others for 8 s: not");
    foe = near;
    foe.immuneSchools = foe.endlessSchools = 0x7E;
    Check(!Keeps(foe, Runs(), false), "a weapon hurts it: not");
    foe.immuneSchools = foe.endlessSchools = 0x01;
    Check(!Keeps(foe, Runs(), false), "spells hurt it: not");
    foe = near;
    foe.afterBot = false;
    Check(!Keeps(foe, Runs(), false), "not after the bot: not");
    foe = near;
    foe.creature = false;
    Check(!Keeps(foe, Runs(), false), "a player: not");
    Check(!Keeps(near, {0.0f, false, 0.0f}, false), "a bot that cannot move: no step");
}

void TestWhen()
{
    Check(!Keeps(Slow(REACH + NEAR_YARDS + 0.1f), Runs(), false), "farther than near: no step");
    Check(Keeps(Slow(REACH + NEAR_YARDS - 0.1f), Runs(), false), "near: a step");
    Check(Keeps(Slow(REACH + NEAR_YARDS + 3.0f), Runs(), true), "a step under way goes on past near");
    Check(!Keeps(Slow(REACH + OUT_YARDS - 0.25f), Runs(), true), "a step at its end is over");

    // 2 yd out of its reach: it is there in 1 s
    Check(!Keeps(Slow(REACH + 2.0f), {RUN, true, 0.9f}, false), "a cast that ends before it comes: ends first");
    Check(Keeps(Slow(REACH + 2.0f), {RUN, true, 1.1f}, false), "a cast that would end after: the step goes first");
    Check(Keeps(Slow(REACH - 1.0f), {RUN, true, 0.1f}, false), "in its reach no cast is waited for");

    Foe foe = Slow(REACH + 1.0f);
    foe.walkEndYards = REACH + OUT_YARDS + 5.0f;
    Check(!Keeps(foe, Runs(), false), "a walk that leads away from it goes on");
    foe.walkEndYards = REACH + 1.0f;
    Check(Keeps(foe, Runs(), false), "a walk that ends beside it does not");
    foe.walkEndYards = REACH + OUT_YARDS + 5.0f;
    Check(Keeps(foe, Runs(), true), "the step's own way is no such walk");
}

void TestEntry()
{
    Entry const entry = EntryOf(Slow(6.0f));
    Check(entry.kind == Kind::FartherThan && entry.anchor == SteeringRules::Anchor::Unit && entry.unitId == FOE &&
              entry.range == REACH + OUT_YARDS && entry.rank == RankValue(Rank::Untouchable),
          "the entry: farther from it than its reach and the step's yards");
    SteeringRules::List list;
    SteeringRules::Replace(list, SourceValue(Source::Untouchable), &entry, 1, 0, 1000);
    Check(!Steering::OnlyFightSources(list) && Steering::RefusesRaw(list, false, Steering::Raw::Move),
          "no move but the layer's goes beside it, in a fight too");
    Check(RankValue(Rank::Untouchable) > RankValue(Rank::FightDanger) &&
              RankValue(Rank::Untouchable) > RankValue(Rank::Breath) &&
              RankValue(Rank::Untouchable) < RankValue(Rank::FightHold) &&
              RankValue(Rank::Untouchable) < RankValue(Rank::Recover) &&
              RankValue(Rank::Untouchable) < RankValue(Rank::FightReach),
          "below harmful ground and air, above the cast's hold, the rest and the fight's goals");
}

struct Wall
{
    Point a;
    Point b;
};

struct World
{
    Point bot;
    Point foe{-9.0f, 0.0f};
    Foe facts = Slow(0.0f);
    std::vector<Wall> walls;
    std::vector<Entry> goals;  // what else the layer holds: a rest's place, a fight's reach
    std::vector<Unit> others;
};

struct Walked
{
    float nearest = std::numeric_limits<float>::max();  // the least yards to it after the first second
    int inReach = 0;                                    // steps in its reach after the first second
    int stood = 0;                                      // steps without a move
    int free = 0;                                       // steps without the entry: the bot's own moves go
    int steps = 0;
};

SteeringRules::GroundAnswer GroundOf(World const& world, Point from, float angle, float yards)
{
    Point const dir{std::cos(angle), std::sin(angle)};
    float reach = yards;
    for (Wall const& wall : world.walls)
    {
        Point const along = Sub(wall.b, wall.a);
        float const cross = dir.x * along.y - dir.y * along.x;
        if (std::fabs(cross) < 1e-6f)
            continue;
        Point const to = Sub(wall.a, from);
        float const t = (to.x * along.y - to.y * along.x) / cross;
        float const s = (to.x * dir.y - to.y * dir.x) / cross;
        if (t >= 0.0f && s >= 0.0f && s <= 1.0f)
            reach = std::min(reach, std::max(0.0f, t - 0.3f));
    }
    SteeringRules::GroundAnswer answer;
    answer.status = SteeringRules::Ground::Floor;
    answer.reached = reach;
    answer.endX = from.x + dir.x * reach;
    answer.endY = from.y + dir.y * reach;
    return answer;
}

// The layer's steps for `seconds`, the creature on the bot's heels until it is beside it
Walked Walk(World world, float seconds)
{
    Walked walked;
    SteeringRules::Memory memory;
    bool held = false;
    float facing = 0.0f;
    walked.steps = static_cast<int>(std::lround(seconds / TICK));
    for (int step = 0; step < walked.steps; ++step)
    {
        Point const way = Sub(world.bot, world.foe);
        world.facts.yards = Length(way);
        held = Keeps(world.facts, Runs(), held);
        std::vector<Entry> entries = world.goals;
        if (held)
            entries.push_back(EntryOf(world.facts));
        walked.free += !held;
        std::vector<Unit> units = world.others;
        Unit foe;
        foe.id = FOE;
        foe.x = world.foe.x;
        foe.y = world.foe.y;
        foe.moving = world.facts.yards > 2.0f && world.facts.speed > 0.0f;
        foe.moveAngle = std::atan2(way.y, way.x);
        foe.allowedSpeed = world.facts.speed;
        foe.targetsBot = true;
        foe.state = SteeringRules::UnitState::FightsBot;
        foe.closesTo = 2.0f;
        units.push_back(foe);
        SteeringRules::Input in;
        in.bot.x = world.bot.x;
        in.bot.y = world.bot.y;
        in.bot.facing = facing;
        in.bot.speed = RUN;
        in.bot.canMove = true;
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = entries.data();
        in.entryCount = entries.size();
        in.defaultRank = RankValue(Rank::DefaultKeepOut);
        in.dangerRank = RankValue(Rank::FightDanger);
        in.memory = memory;
        in.nowMs = 1000 + static_cast<std::uint32_t>(step) * 200;
        bool moved = false;
        if (!entries.empty())
        {
            Point const from = world.bot;
            SteeringRules::Output const out = SteeringRules::Decide(
                in, [&](float angle, float yards) { return GroundOf(world, from, angle, yards); });
            memory = out.memory;
            if (out.decision.move == Move::Go)
            {
                moved = true;
                facing = out.decision.angle;
                world.bot = Add(world.bot, Scale(Point{std::cos(facing), std::sin(facing)}, RUN * TICK));
            }
        }
        else
            memory = {};
        walked.stood += !moved;
        Point const after = Sub(world.bot, world.foe);
        float const yards = Length(after);
        if (yards > 2.0f)
            world.foe = Add(world.foe, Scale(after, std::min(world.facts.speed * TICK, yards - 2.0f) / yards));
        float const now = Length(Sub(world.bot, world.foe));
        if (step >= 5)
        {
            walked.nearest = std::min(walked.nearest, now);
            walked.inReach += now <= REACH;
        }
    }
    return walked;
}

void TestPeace()
{
    World world;
    Walked walked = Walk(world, 120.0f);
    Check(walked.inReach == 0, "at peace: 2 min without a step in its reach");
    Check(walked.free * 2 > walked.steps, "at peace: more than half of the time is the bot's own");

    // It stands on the bot when it is seen first
    world.foe = {-1.0f, 0.0f};
    walked = Walk(world, 30.0f);
    Check(walked.inReach == 0, "at peace: out of its reach within a second");

    // A rest's place draws the bot back, lower than the creature
    world = {};
    Entry rest;
    rest.kind = Kind::Within;
    rest.range = 2.0f;
    rest.rank = RankValue(Rank::Recover);
    world.goals.push_back(rest);
    Check(Walk(world, 60.0f).nearest > REACH, "at peace: a rest's place does not hold it in reach");

    world = {};
    world.facts.endlessSchools = 0;
    Check(Walk(world, 20.0f).stood == 100, "at peace: a shield of a few seconds moves nobody");
}

void TestFight()
{
    // The target stands beside the creature's way: a healer's reach and a melee bot's
    for (float const reach : {30.0f, 3.0f})
    {
        World world;
        Unit target;
        target.id = TARGET;
        target.x = 4.0f;
        target.targetsBot = false;
        target.state = SteeringRules::UnitState::FightsOther;
        world.others.push_back(target);
        Entry goal;
        goal.anchor = SteeringRules::Anchor::Unit;
        goal.unitId = TARGET;
        goal.kind = Kind::Within;
        goal.range = reach;
        goal.rank = RankValue(Rank::FightReach);
        world.goals.push_back(goal);
        Check(Walk(world, 60.0f).inReach == 0, reach > 5.0f ? "in a fight: a healer is never in its reach"
                                                            : "in a fight: nor is a melee bot, whatever its target");
    }
    // A cast holds the bot, above the fight's goals
    World world;
    world.foe = {-6.0f, 0.0f};
    Entry hold;
    hold.kind = Kind::Within;
    hold.range = 0.3f;
    hold.rank = RankValue(Rank::FightHold);
    world.goals.push_back(hold);
    Check(Walk(world, 4.0f).inReach == 0, "in a fight: a cast's hold gives way to it");
}

void TestCorner()
{
    // A dead end 10 yd wide whose mouth the creature comes through
    World world;
    world.bot = {18.0f, 0.0f};
    world.foe = {0.0f, 0.0f};
    world.walls = {{{-10.0f, 9.0f}, {20.0f, 9.0f}}, {{20.0f, 9.0f}, {20.0f, -9.0f}}, {{20.0f, -9.0f}, {-10.0f, -9.0f}}};
    Walked const walked = Walk(world, 60.0f);
    std::printf("corner: nearest %.1f, in reach %d of %d steps\n", walked.nearest, walked.inReach, walked.steps);
    Check(walked.inReach * 10 < walked.steps, "a dead end: the bot gets past it, in its reach for a moment at most");
}

void Run()
{
    TestConditions();
    TestWhen();
    TestEntry();
    TestPeace();
    TestFight();
    TestCorner();
}
}  // namespace

int main()
{
    Run();
    int const clean = failed;
    int const checks = passed + failed;
    int survived = 0;
    for (auto const [which, name] :
         {std::pair{Mutant::SpeedNotAsked, "SpeedNotAsked"}, std::pair{Mutant::EndNotAsked, "EndNotAsked"},
          std::pair{Mutant::AfterNotAsked, "AfterNotAsked"}, std::pair{Mutant::SomeSchools, "SomeSchools"},
          std::pair{Mutant::CastNotAsked, "CastNotAsked"}, std::pair{Mutant::HoldsWalk, "HoldsWalk"}})
    {
        mutant = which;
        std::printf("mutant %s:\n", name);
        int const before = failed;
        Run();
        survived += failed == before;
    }
    std::printf("keep-clear: %d passed, %d failed, %d mutants survived\n", checks - clean, clean, survived);
    return clean || survived ? 1 : 0;
}
