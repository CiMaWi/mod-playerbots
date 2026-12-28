/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// Selftest of what the flight from enemy players states to the steering layer (src/Ai/Base/Actions/FleeEntries.h,
// world PvP WP63): the entries' shape, order, ranks and bounds, the way straight out and the look round for the way
// that leads on, and the flight they make, walked with the layer's own rule (SteeringRules::Decide) on a flat world
// with walls: a pursuer on the bot's heels, one who changes sides between two checks of the AI, two, a shooter, an
// enemy player and a creature in the way, a wall, a bay, a pocket. Real ground, water and lifts are the live scenarios'
// (wp-flee, wp-leave).
// Build (Git Bash, module root):
//   clang-cl /std:c++20 /EHsc /O2 /W4 /WX /I src/Ai/Base/Actions /I src/Ai/Steering tests/flee-entries-selftest.cpp

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <vector>

#include "FleeEntries.h"
#include "SteeringSourceRules.h"

namespace
{
using namespace FleeRules;
using SteeringRules::Add;
using SteeringRules::Anchor;
using SteeringRules::Entry;
using SteeringRules::Kind;
using SteeringRules::Length;
using SteeringRules::Move;
using SteeringRules::Point;
using SteeringRules::Scale;
using SteeringRules::State;
using SteeringRules::Sub;
using SteeringRules::Unit;

int passed = 0;
int failed = 0;

void Check(bool ok, char const* what)
{
    if (ok)
    {
        ++passed;
        return;
    }
    ++failed;
    std::printf("FAILED: %s\n", what);
}

constexpr float PI = std::numbers::pi_v<float>;
constexpr float RUN = 7.0f;
constexpr float TICK = SteeringRules::STEP_SECONDS;
using Entries = std::array<Entry, FLEE_ENTRIES_MAX>;

float Apart(Point a, Point b) { return Length(Sub(a, b)); }
float TurnBetween(float a, float b) { return std::fabs(std::remainder(a - b, 2.0f * PI)); }

void TestShape()
{
    Point const bot{100.0f, 50.0f};
    std::array<Foe, 2> const foes{{{11, {90.0f, 50.0f}}, {12, {100.0f, 20.0f}}}};
    std::array<Threat, 1> const threats{{{21, 25.0f}}};
    Entries out{};
    std::size_t const count = EntriesOf(bot, PI / 2.0f, foes.data(), 2, threats.data(), 1, out);
    Check(count == 4, "shape: an entry per attacker and per other threat, and the trail");
    bool homes = true;
    for (std::size_t i = 0; i < 2; ++i)
    {
        Entry const& home = out[i];
        homes = homes && home.kind == Kind::AwayFrom && home.anchor == Anchor::Unit && home.unitId == foes[i].id &&
                home.x == foes[i].at.x && home.y == foes[i].at.y &&
                home.rank == Steering::RankValue(Steering::Rank::FlightHome);
    }
    Check(homes, "shape: away from each attacker, bound to him, with his place for when the bot sees him no more");
    Check(out[2].kind == Kind::FartherThan && out[2].anchor == Anchor::Unit && out[2].unitId == 21 &&
              out[2].range == 25.0f && out[2].rank == Steering::RankValue(Steering::Rank::FlightReach),
          "shape: farther than its reach from an enemy player who is not in the fight");
    Entry const& trail = out[3];
    Check(trail.kind == Kind::Within && trail.anchor == Anchor::Point &&
              trail.rank == Steering::RankValue(Steering::Rank::FlightTrail) && std::fabs(trail.x - 100.0f) < 0.1f &&
              std::fabs(trail.y - (50.0f + TRAIL_YARDS)) < 0.1f,
          "shape: the trail lies far along the way out");
    Check(std::all_of(out.begin(), out.begin() + count, [](Entry const& entry)
                      { return entry.source == Steering::SourceValue(Steering::Source::PvpFlight); }),
          "shape: every entry is the flight's own");
    Check(Steering::RankValue(Steering::Rank::DefaultKeepOut) < out[0].rank && out[0].rank < out[2].rank &&
              out[2].rank < trail.rank,
          "shape: no creature is woken for the flight, and the trail buys nothing above it");

    std::array<Foe, 20> pack{};
    std::array<Threat, 20> crowd{};
    for (std::size_t i = 0; i < pack.size(); ++i)
    {
        pack[i] = {100 + i, {static_cast<float>(i), 0.0f}};
        crowd[i] = {200 + i, 40.0f};
    }
    std::size_t const most = EntriesOf(bot, 0.0f, pack.data(), pack.size(), crowd.data(), crowd.size(), out);
    Check(most == FLEE_ENTRIES_MAX && out[FOES_MAX - 1].unitId == 107 && out[most - 1].kind == Kind::Within,
          "shape: a pack takes the first ones and leaves room for the trail");
    Check(EntriesOf(bot, 0.0f, nullptr, 0, threats.data(), 1, out) == 0,
          "shape: without an attacker there is no flight");
}

void TestAwayAngle()
{
    Foe const west{1, {-5.0f, 0.0f}};
    Check(TurnBetween(AwayAngle({}, 2.0f, &west, 1), 0.0f) < 1e-4f, "way out: straight away from the one attacker");
    std::array<Foe, 2> const two{{{1, {-3.0f, 0.0f}}, {2, {0.0f, -30.0f}}}};
    Check(TurnBetween(AwayAngle({}, 0.0f, two.data(), 2), PI / 4.0f) < 1e-4f,
          "way out: a far attacker weighs as much as a near one");
    std::array<Foe, 2> const round{{{1, {-3.0f, 0.0f}}, {2, {9.0f, 0.0f}}}};
    Check(TurnBetween(AwayAngle({}, 1.0f, round.data(), 2), 1.0f + PI) < 1e-4f,
          "way out: attackers on both sides leave the way behind the bot");
    Foe const here{1, {0.0f, 0.0f}};
    Check(TurnBetween(AwayAngle({}, 1.0f, &here, 1), 1.0f + PI) < 1e-4f, "way out: an attacker on the very spot too");
}

struct Wall
{
    Point a;
    Point b;
};

struct Pursuer
{
    std::uint64_t id = 0;
    Point at;
    float speed = RUN;
    float stopsAt = 2.0f;  // a shooter stands within it
};

struct World
{
    bool looks = true;  // false: the trail straight out, without the look round
    Point bot;
    float facing = 0.0f;
    float speed = RUN;
    bool canMove = true;
    std::vector<Pursuer> pursuers;
    std::vector<Unit> others;  // they stand
    std::vector<Wall> walls;
    std::vector<Threat> threats;
};

struct Walked
{
    std::vector<Point> track;
    std::vector<State> states;
    float nearestOther = std::numeric_limits<float>::max();
    float firstAngle = 0.0f;
    bool stood = false;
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

// The flight for `seconds`, its entries stated anew every `checkEvery` steps; `after` changes the world after a step
Walked Walk(World world, float seconds, int checkEvery = 5, std::function<void(int, World&)> const& after = {})
{
    Walked walked;
    walked.track.push_back(world.bot);
    SteeringRules::Memory memory;
    Entries entries{};
    std::size_t count = 0;
    std::optional<float> way;
    int const steps = static_cast<int>(std::lround(seconds / TICK));
    for (int step = 0; step < steps; ++step)
    {
        if (step % checkEvery == 0)
        {
            std::vector<Foe> foes;
            std::sort(world.pursuers.begin(), world.pursuers.end(), [&](Pursuer const& a, Pursuer const& b)
                      { return Apart(world.bot, a.at) < Apart(world.bot, b.at); });
            for (Pursuer const& one : world.pursuers)
                foes.push_back({one.id, one.at});
            float const away = AwayAngle(world.bot, world.facing, foes.data(), foes.size());
            way = !world.looks ? away
                               : LookOut({world.bot.x, world.bot.y, 0.0f}, away, way,
                                         [&](Place const& from, float angle, float yards)
                                         { return GroundOf(world, {from.x, from.y}, angle, yards); })
                                     .way;
            count = EntriesOf(world.bot, *way, foes.data(), foes.size(), world.threats.data(), world.threats.size(),
                              entries);
        }
        std::vector<Unit> units = world.others;
        for (Pursuer const& one : world.pursuers)
        {
            Unit unit;
            unit.id = one.id;
            unit.player = true;
            unit.x = one.at.x;
            unit.y = one.at.y;
            Point const way = Sub(world.bot, one.at);
            unit.moving = Length(way) > one.stopsAt;
            unit.moveAngle = std::atan2(way.y, way.x);
            unit.allowedSpeed = one.speed;
            unit.targetsBot = true;
            unit.state = SteeringRules::UnitState::FightsBot;
            unit.closesTo = 2.0f;
            units.push_back(unit);
        }
        SteeringRules::Input in;
        in.bot.x = world.bot.x;
        in.bot.y = world.bot.y;
        in.bot.facing = world.facing;
        in.bot.speed = world.speed;
        in.bot.canMove = world.canMove;
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = entries.data();
        in.entryCount = count;
        in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
        in.memory = memory;
        in.nowMs = 1000 + static_cast<std::uint32_t>(step) * 200;
        Point const from = world.bot;
        SteeringRules::Output const out =
            SteeringRules::Decide(in, [&](float angle, float yards) { return GroundOf(world, from, angle, yards); });
        memory = out.memory;
        walked.states.push_back(out.report.state);
        if (out.decision.move == Move::Go)
        {
            if (step == 0)
                walked.firstAngle = out.decision.angle;
            world.facing = out.decision.angle;
            world.bot = Add(world.bot, Scale(Point{std::cos(out.decision.angle), std::sin(out.decision.angle)},
                                             world.speed * TICK));
        }
        else
            walked.stood = true;
        for (Pursuer& one : world.pursuers)
        {
            Point const way = Sub(world.bot, one.at);
            float const yards = Length(way);
            float const stride = std::min(one.speed * TICK, std::max(0.0f, yards - one.stopsAt));
            if (yards > 0.0f)
                one.at = Add(one.at, Scale(way, stride / yards));
        }
        for (Unit const& other : world.others)
            walked.nearestOther = std::min(walked.nearestOther, Apart(world.bot, {other.x, other.y}));
        walked.track.push_back(world.bot);
        if (after)
            after(step, world);
    }
    return walked;
}

float Gained(Walked const& walked) { return Apart(walked.track.front(), walked.track.back()); }

void TestOnTheHeels()
{
    // The pursuer is as fast as the bot and on it, the bot faces him: no step gains a yard, and it still runs out at
    // once, straight, without a stop. Whatever the direction and the rate of the AI's checks
    bool straight = true;
    bool first = true;
    bool runs = true;
    for (int i = 0; i < 48; ++i)
    {
        float const angle = static_cast<float>(i) * 2.0f * PI / 48.0f;
        for (float const yards : {0.5f, 2.0f, 5.0f, 12.0f})
            for (int const every : {1, 5, 25})
            {
                World world;
                world.pursuers.push_back({1, {yards * std::cos(angle), yards * std::sin(angle)}});
                world.facing = angle;
                Walked const walked = Walk(world, 10.0f, every);
                straight = straight && Gained(walked) >= 0.97f * RUN * 10.0f;
                first = first && TurnBetween(walked.firstAngle, angle + PI) <= 7.6f * PI / 180.0f;
                runs = runs && !walked.stood;
            }
    }
    Check(first, "on the heels: the first step leads straight away");
    Check(straight, "on the heels: 10 s make at least 97 % of what a straight run makes");
    Check(runs, "on the heels: the bot never stands");
}

void TestBetweenChecks()
{
    // The pursuer jumps past the bot after a second; the AI looks again only after five: the entries are bound to him,
    // so the bot turns at the layer's next step
    World world;
    world.pursuers.push_back({1, {-3.0f, 0.0f}});
    Walked const walked = Walk(world, 4.0f, 25,
                               [](int step, World& now)
                               {
                                   if (step == 5)
                                       now.pursuers.front().at = Add(now.bot, Point{6.0f, 0.0f});
                               });
    Point const turned = walked.track[7];
    Point const before = walked.track[6];
    Check(turned.x <= before.x + 0.5f && Sub(walked.track[12], turned).x < -1.0f,
          "between checks: a pursuer who changes sides turns the bot at the layer's next step");
}

void TestTwo()
{
    // One on the heels, one at the side: the way out gains on both
    World world;
    world.pursuers.push_back({1, {-3.0f, 0.0f}});
    world.pursuers.push_back({2, {0.0f, -20.0f}});
    Walked walked = Walk(world, 3.0f);
    Check(walked.track.back().x > 5.0f && walked.track.back().y > 5.0f, "two: the way out leads away from both");

    // On both sides: the way out is across
    World both;
    both.pursuers.push_back({1, {-4.0f, 0.0f}});
    both.pursuers.push_back({2, {4.0f, 0.0f}});
    walked = Walk(both, 10.0f);
    Check(!walked.stood && Gained(walked) > 0.8f * RUN * 10.0f, "two: between them the bot breaks out across");

    // A shooter who stands is left behind as well as a runner
    World shooter;
    shooter.pursuers.push_back({1, {-25.0f, 0.0f}, 0.0f, 30.0f});
    walked = Walk(shooter, 5.0f);
    Check(walked.track.back().x > 0.95f * RUN * 5.0f, "shooter: the bot runs straight out of his range");
}

void TestOthers()
{
    // An enemy player who is not in the fight stands in the way: the bot passes him outside his reach
    for (float const reach : {25.0f, 40.0f})
    {
        World world;
        world.pursuers.push_back({1, {-3.0f, 0.0f}});
        Unit other;
        other.id = 9;
        other.player = true;
        other.x = reach + 30.0f;
        other.y = 2.0f;
        world.others.push_back(other);
        world.threats.push_back({9, reach});
        Walked const walked = Walk(world, 14.0f);
        Check(walked.nearestOther > reach - 3.0f, "others: the way out leads past another enemy player, not to him");
        Check(!walked.stood && Gained(walked) > 0.6f * RUN * 14.0f, "others: and it still is a way out");
        world.threats.clear();
        Check(Walk(world, 14.0f).nearestOther < 5.0f, "others: without his entry it would have led to him");
    }
    // A creature that would attack: the layer's own keep-out, with no word from the flight
    World world;
    world.pursuers.push_back({1, {-3.0f, 0.0f}});
    Unit creature;
    creature.id = 7;
    creature.x = 35.0f;
    creature.y = 1.0f;
    creature.aggroReach = 12.0f;
    creature.inSight = true;
    creature.bandYards = 10.0f;
    world.others.push_back(creature);
    Walked const walked = Walk(world, 10.0f);
    Check(walked.nearestOther >= 11.9f, "others: a fleeing bot runs round a creature's reach");
    Check(!walked.stood && Gained(walked) > 0.8f * RUN * 10.0f, "others: at little cost");
}

void TestLook()
{
    // The ground alone, without a pursuer
    World world;
    int asked = 0;
    auto const ground = [&](Place const& from, float angle, float yards)
    {
        ++asked;
        return GroundOf(world, {from.x, from.y}, angle, yards);
    };
    Look look = LookOut({}, 0.0f, std::nullopt, ground);
    Check(look.way == 0.0f && look.open && asked == 2 * LOOK_SIDES + 1,
          "look: over open ground straight out, one line in each direction");
    // Bays are the search's (FleeWay.h): a line that ends near, or leads far to the side, is no way out by itself
    world.walls = {{{5.0f, -60.0f}, {5.0f, 6.0f}}};
    look = LookOut({}, 0.0f, std::nullopt, ground);
    Check(look.way > 0.5f && look.way < 1.6f && !look.open, "look: past a wall on the side where it ends");
    world.walls = {{{5.0f, -3.0f}, {5.0f, 1.0f}}};
    look = LookOut({}, 0.0f, std::nullopt, ground);
    Check(std::fabs(look.way) <= LOOK_STEP + 1e-3f && look.open, "look: past a tree a little to the side");
    // Before a wall both sides are alike: the one taken stays taken, unless it turns out closed
    world.walls = {{{5.0f, -30.0f}, {5.0f, 30.0f}}};
    float const up = LookOut({}, 0.0f, 1.18f, ground).way;
    float const down = LookOut({}, 0.0f, -1.18f, ground).way;
    Check(up > 0.0f && std::fabs(up + down) < 1e-3f, "look: before a wall the side taken stays taken");
    world.walls.push_back({{-9.0f, 4.0f}, {5.0f, 4.0f}});
    Check(LookOut({}, 0.0f, 1.18f, ground).way < 0.0f, "look: a side that turns out closed is given up");
    look = LookOut({}, 0.7f, std::nullopt,
                   [](Place const&, float, float)
                   {
                       SteeringRules::GroundAnswer none;
                       none.status = SteeringRules::Ground::NoFloor;
                       return none;
                   });
    Check(look.way == 0.7f && !look.open, "look: without a floor straight away");

    // A bay in the way out, 14 yd deep: the bot does not run into it. Without the look it does and stays there
    World bay;
    bay.pursuers.push_back({1, {-4.0f, 0.0f}});
    bay.walls = {{{8.0f, -7.0f}, {22.0f, -7.0f}}, {{22.0f, -7.0f}, {22.0f, 7.0f}}, {{22.0f, 7.0f}, {8.0f, 7.0f}}};
    Walked const past = Walk(bay, 10.0f);
    Check(!past.stood && Gained(past) > 0.8f * RUN * 10.0f, "look: the bot runs past a bay");
    bay.looks = false;
    Check(Gained(Walk(bay, 10.0f)) < 0.5f * RUN * 10.0f, "look: the layer's own steps alone would lead into it");
}

void TestGround()
{
    // A wall across the way out: along it, at the first step
    World world;
    world.pursuers.push_back({1, {-6.0f, 1.0f}});
    world.walls.push_back({{4.0f, -20.0f}, {4.0f, 20.0f}});
    Walked walked = Walk(world, 10.0f);
    Check(!walked.stood && Gained(walked) > 0.7f * RUN * 10.0f, "wall: the bot runs along it and on past its end");

    // Walls all round: no way, said at the first step, the bot stands; when one falls it runs
    World pocket;
    pocket.pursuers.push_back({1, {-20.0f, 0.0f}, 0.0f, 30.0f});
    std::array<Point, 4> const corners{{{-1.5f, -1.5f}, {1.5f, -1.5f}, {1.5f, 1.5f}, {-1.5f, 1.5f}}};
    for (std::size_t i = 0; i < corners.size(); ++i)
        pocket.walls.push_back({corners[i], corners[(i + 1) % corners.size()]});
    walked = Walk(pocket, 4.0f, 5,
                  [](int step, World& now)
                  {
                      if (step == 9)
                          now.walls.erase(now.walls.begin() + 1);
                  });
    Check(std::all_of(walked.states.begin(), walked.states.begin() + 10,
                      [](State state) { return state == State::NoWay; }),
          "pocket: the layer says that there is no way");
    Check(walked.states[10] != State::NoWay && walked.track.back().x > 5.0f,
          "pocket: a way that opens is taken at once");

    // Rooted: no order, and no word of a missing way
    World rooted;
    rooted.canMove = false;
    rooted.pursuers.push_back({1, {-3.0f, 0.0f}});
    walked = Walk(rooted, 1.0f);
    Check(Gained(walked) == 0.0f && walked.states.front() == State::CannotMove, "rooted: the bot waits for its end");
}

void TestNowhereToGo()
{
    constexpr bool ends = FleeRules::NowhereToGo(State::NoWay) && FleeRules::NowhereToGo(State::NoGround);
    constexpr bool runs = !FleeRules::NowhereToGo(State::Pressed) && !FleeRules::NowhereToGo(State::Blocked) &&
                          !FleeRules::NowhereToGo(State::NoProgress) && !FleeRules::NowhereToGo(State::CannotMove);
    Check(ends && runs, "nowhere to go: walled in or on a deck, not while a step is ordered or the bot is held");
}

void TestSources()
{
    // The two flights are two owners: neither's entries go with the other's, and the fight gives way to both
    SteeringRules::List list;
    Entry entry;
    constexpr std::uint8_t creatures = Steering::SourceValue(Steering::Source::Flight);
    constexpr std::uint8_t players = Steering::SourceValue(Steering::Source::PvpFlight);
    Check(!Steering::HoldsFlight(list), "sources: an empty list is no flight");
    SteeringRules::Replace(list, players, &entry, 1, 0, 1000);
    Check(Steering::HoldsFlight(list) && !Steering::OnlyFightSources(list),
          "sources: the flight from players is a flight, and no move but the layer's goes beside it");
    SteeringRules::Replace(list, creatures, &entry, 1, 0, 1000);
    SteeringRules::Clear(list, creatures);
    Check(SteeringRules::Holds(list, players) && !SteeringRules::Holds(list, creatures),
          "sources: the end of the one flight leaves the other");
    SteeringRules::Replace(list, creatures, &entry, 1, 0, 1000);
    SteeringRules::Clear(list, players);
    Check(Steering::HoldsFlight(list), "sources: and the other way round");
    SteeringRules::Clear(list, creatures);
    Check(!Steering::HoldsFlight(list), "sources: both ended, none runs");
}

// The breath's wish beside a flight (water-movement WM11b)
void TestAir()
{
    constexpr std::uint8_t flight = Steering::SourceValue(Steering::Source::PvpFlight);
    constexpr std::uint8_t breath = Steering::SourceValue(Steering::Source::Breath);
    std::array<Entry, 2> flees{};
    flees[0].kind = SteeringRules::Kind::AwayFrom;
    flees[1].kind = SteeringRules::Kind::FartherThan;
    Entry level;
    level.span = SteeringRules::Span::Height;
    level.z = -1.5f;
    SteeringRules::List list;
    SteeringRules::Replace(list, breath, &level, 1, 0, 3000);
    SteeringRules::Replace(list, flight, flees.data(), flees.size(), 0, 1000);
    Check(!Steering::OnlyFightSources(list), "air: no move but the layer's goes beside the wish");

    level.z = -2.0f;
    Steering::StateAir(list, level, true);
    Check(list.count == 3 && list.entries[0].z == -2.0f && list.entries[0].source == breath &&
              list.entries[0].endsAtMs == 3000,
          "air: the wish is stated anew and ends when it would have");
    std::array<Entry, SteeringRules::LIST_MAX> onLand{};
    Check(Steering::WithoutLevels(list, onLand.data()) == 2 && onLand[0].source == flight && onLand[1].source == flight,
          "air: the land rule gets no level, and the flight's entries whole");

    Entry corner;
    corner.span = SteeringRules::Span::Space;
    corner.close = true;
    Steering::StateAir(list, corner, false);
    Check(list.count == 2 && list.entries[0].close && list.entries[1].kind == SteeringRules::Kind::FartherThan &&
              Steering::HoldsFlight(list),
          "air: a flight yields its homes to a corner, and nothing else");
    Check(Steering::WithoutLevels(list, onLand.data()) == 2, "air: a corner goes to the land rule as a point");
}
}  // namespace

int main()
{
    TestShape();
    TestAwayAngle();
    TestOnTheHeels();
    TestBetweenChecks();
    TestTwo();
    TestOthers();
    TestLook();
    TestGround();
    TestNowhereToGo();
    TestSources();
    TestAir();
    std::printf("flee-entries: %d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
