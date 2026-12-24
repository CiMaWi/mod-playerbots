/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The place search (src/Ai/Steering/FightCoverRules.h; positioning INTERFACE.md section 1.4, VP12) on drawn floors:
// walls, pillars, thin trunks, a ledge with a ramp, rooms with doors, and mixes of them. A drawn floor answers what the
// server's mesh and rays answer: the floor's points 0.53 yd off every wall and edge, a straight walk, a line of sight
// from eye to eye. Part a: hand cases. Part b: seeded pairs of a bot and an enemy on each kind, checked against a scan
// with one ray a cell. The invariants, by the design's numbers (section 1.15):
//   1   no answered place or way lies in shut ground, the start excepted
//   13  an answered place is out of the enemy's sight, a stand and the corners of its way see its anchor, its exit is
//       out of that sight
//   14  where the scan finds an exit, the search's is at most 2 yd longer in 9 of 10 (SHARES)
//   16  at most RAYS_STEP rays a step
//   19  the enemy's shut ground (EnemyGround)
//   20  the layer (SteeringRules::Decide, a close within of Aim's point) walks the bot to the end of a drawn way with
//       corners in 998 of 1000, and at an exit's end it stands out of the enemy's sight in 95 of 100
// 0 is a case's own expectation. Then one wrong rule per invariant, caught by it, and the rays and the time.

#define FIGHT_COVER_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "FightCoverRules.h"
#include "SteeringRanks.h"
#include "SteeringRules.h"

namespace
{
namespace FC = FightCoverRules;
namespace FP = FightPlaceRules;
namespace SR = SteeringRules;
using FC::Cell;
using SR::Point;

constexpr float CLEAR_YARDS = 0.53f;  // the mesh's edge stands this far off a wall (walkableRadius 2 cells)
constexpr float EYE_YARDS = 2.0f;
constexpr float CLIMB_YARDS = 0.4f;  // over 0.1 yd of way: more is an edge

constexpr int HEALER = 24;  // the own healer's sight (positioning VP16), beside the invariants' numbers
constexpr int FAR = 25;     // stands farther away than STAND_WALK_YARDS
constexpr int OFF = 28;     // stands that keep off enemies
constexpr int OUT = 29;     // the point a healer steps out to
constexpr int WIDE = 27;    // stands that also see where their anchor may go
constexpr int HIDDEN = 26;  // a place out of the sight of all: how far, from whom, whether it still serves

struct Tally
{
    long passed = 0;
    long failed = 0;
    std::map<int, long> failedBy;
    bool quiet = false;

    void Check(int invariant, bool good, char const* what)
    {
        (good ? passed : failed) += 1;
        if (good)
            return;
        if (++failedBy[invariant] <= 5 && !quiet)
            std::printf("  FAIL invariant %d: %s\n", invariant, what);
    }
};

// ---- The drawn floor ----

struct Block  // a wall from a to b, `half` thick to each side; a == b: a pillar
{
    Point a;
    Point b;
    float half = 0.5f;
    bool hides = true;  // false: a tree's crown or a lamp, which a cast's ray passes
};

struct World
{
    std::vector<Block> blocks;
    bool ledge = false;  // the ground east of x = 0 lies 5 yd higher; a ramp leads up between y = 4 and y = 9

    float Height(Point at) const
    {
        if (!ledge)
            return 0.0f;
        if (at.y > 4.0f && at.y < 9.0f)
            return std::clamp((at.x + 5.0f) * 0.5f, 0.0f, 5.0f);
        return at.x > 0.0f ? 5.0f : 0.0f;
    }

    bool Free(Point at) const
    {
        for (Block const& block : blocks)
            if (SR::SegmentMin(SR::Sub(block.a, at), SR::Sub(block.b, at)) < block.half + CLEAR_YARDS)
                return false;
        for (std::size_t k = 0; ledge && k < 8; ++k)
            if (std::fabs(Height(SR::Add(at, SR::Scale(SR::Direction(k * 3), CLEAR_YARDS))) - Height(at)) >
                CLIMB_YARDS + 0.05f)
                return false;
        return true;
    }

    // How far a straight walk goes
    float Reached(Point from, Point way, float yards) const
    {
        float z = Height(from);
        for (float s = 0.1f; s < yards + 0.1f; s += 0.1f)
        {
            Point const at = SR::Add(from, SR::Scale(way, std::min(s, yards)));
            float const next = Height(at);
            if (!Free(at) || std::fabs(next - z) > CLIMB_YARDS)
                return std::max(0.0f, s - 0.1f);
            z = next;
        }
        return yards;
    }

    bool Straight(Point from, Point to) const
    {
        Point const way = SR::Sub(to, from);
        float const yards = SR::Length(way);
        return yards < 0.01f || Reached(from, SR::Scale(way, 1.0f / yards), yards) >= yards - 0.05f;
    }

    static float Cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }

    // The nearest two pieces come to each other
    static float Between(Point a, Point b, Point c, Point d)
    {
        Point const ab = SR::Sub(b, a);
        Point const cd = SR::Sub(d, c);
        if (Cross(ab, SR::Sub(c, a)) * Cross(ab, SR::Sub(d, a)) < 0.0f &&
            Cross(cd, SR::Sub(a, c)) * Cross(cd, SR::Sub(b, c)) < 0.0f)
            return 0.0f;
        return std::min({SR::SegmentMin(SR::Sub(c, a), SR::Sub(d, a)), SR::SegmentMin(SR::Sub(c, b), SR::Sub(d, b)),
                         SR::SegmentMin(SR::Sub(a, c), SR::Sub(b, c)), SR::SegmentMin(SR::Sub(a, d), SR::Sub(b, d))});
    }

    bool Sees(Point from, Point to) const
    {
        for (Block const& block : blocks)
            if (block.hides && Between(from, to, block.a, block.b) < block.half)
                return false;
        float const a = Height(from) + EYE_YARDS;
        float const b = Height(to) + EYE_YARDS;
        for (int i = 1; ledge && i < 80; ++i)
        {
            float const t = static_cast<float>(i) / 80.0f;
            if (Height(SR::Add(from, SR::Scale(SR::Sub(to, from), t))) > a + (b - a) * t)
                return false;
        }
        return true;
    }

    Cell At(Point at) const { return {at.x, at.y, Height(at)}; }
};

void BuildFloor(World const& world, Point centre, FC::Floor& floor, float yards = FC::FLOOR_YARDS)
{
    std::vector<Cell> cells;
    for (int x = FC::Index(centre.x - yards); x <= FC::Index(centre.x + yards); ++x)
        for (int y = FC::Index(centre.y - yards); y <= FC::Index(centre.y + yards); ++y)
        {
            Point const at{static_cast<float>(x), static_cast<float>(y)};
            if (FC::Apart(at, centre) <= yards && world.Free(at) &&
                std::fabs(world.Height(at) - world.Height(centre)) <= FC::FLOOR_BAND_YARDS)
                cells.push_back(world.At(at));
        }
    FC::Build(floor, cells, centre, world.Height(centre), FC::CellsFor(yards));
}

enum class Kind : std::uint8_t
{
    Wall,
    Pillars,
    Trunks,
    Ledge,
    Rooms,
    Mix,
    Count
};
constexpr std::array<char const*, 6> KIND_WORDS{"wall", "pillars", "trunks", "ledge", "rooms", "mix"};

struct Random
{
    std::mt19937 engine;
    float In(float least, float most) { return std::uniform_real_distribution<float>(least, most)(engine); }
    int Whole(int least, int most) { return std::uniform_int_distribution<int>(least, most)(engine); }
};

void AddWall(World& world, Random& random)
{
    Point const at{random.In(-12.0f, 12.0f), random.In(-12.0f, 12.0f)};
    float const turn = random.In(0.0f, FP::PI);
    float const half = random.In(3.0f, 7.0f);
    Point const side{std::cos(turn) * half, std::sin(turn) * half};
    world.blocks.push_back({SR::Sub(at, side), SR::Add(at, side), random.In(0.05f, 0.7f)});
}

void AddDisc(World& world, Random& random, float least, float most)
{
    Point const at{random.In(-14.0f, 14.0f), random.In(-14.0f, 14.0f)};
    world.blocks.push_back({at, at, random.In(least, most)});
}

// A square room round (x, y) with one door
void AddRoom(World& world, Random& random, float x, float y, float half)
{
    int const door = random.Whole(0, 3);
    float const gap = random.In(-half + 2.5f, half - 2.5f);
    for (int side = 0; side < 4; ++side)
    {
        auto const at = [&](float along)
        {
            float const across = side < 2 ? -half : half;
            return side % 2 ? Point{x + across, y + along} : Point{x + along, y + across};
        };
        if (side != door)
            world.blocks.push_back({at(-half), at(half), 0.3f});
        else
        {
            world.blocks.push_back({at(-half), at(gap - 2.0f), 0.3f});
            world.blocks.push_back({at(gap + 2.0f), at(half), 0.3f});
        }
    }
}

World Draw(Kind kind, Random& random)
{
    World world;
    int const mixed = kind == Kind::Mix ? 1 : 0;
    if (kind == Kind::Wall || mixed)
        for (int i = random.Whole(1, 3); i > 0; --i)
            AddWall(world, random);
    if (kind == Kind::Pillars || mixed)
        for (int i = random.Whole(1, 4); i > 0; --i)
            AddDisc(world, random, 1.2f, 3.0f);
    if (kind == Kind::Trunks || mixed)
        for (int i = random.Whole(6, 14); i > 0; --i)
            AddDisc(world, random, 0.3f, 0.7f);
    if (kind == Kind::Rooms || (mixed && random.Whole(0, 1)))
    {
        AddRoom(world, random, 0.0f, 0.0f, random.In(5.0f, 8.0f));
        if (random.Whole(0, 1))
            AddRoom(world, random, 14.0f, random.In(-6.0f, 6.0f), 5.0f);
    }
    if (kind == Kind::Ledge)
    {
        world.ledge = true;
        for (int i = random.Whole(0, 2); i > 0; --i)
            AddDisc(world, random, 0.5f, 1.5f);
    }
    return world;
}

// ---- The asks ----

// As FightCover::Unseen: each side as far as the ground goes
std::size_t UnseenFrom(World const& world, Point at, Point anchor, long& rays)
{
    std::size_t unseen = 0;
    for (Point const side : FC::SidesOf(at, anchor))
    {
        float const yards = world.Reached(anchor, side, FC::SIDE_YARDS);
        if (yards < 1.0f)
            continue;
        ++rays;
        unseen += !world.Sees(at, SR::Add(anchor, SR::Scale(side, yards)));
    }
    return unseen;
}

struct Asks
{
    World const& world;
    FC::Floor const& floor;
    std::vector<Point> enemies;
    Point anchor;
    Point healer;
    mutable long rays = 0;
    mutable long ground = 0;

    Point Of(std::uint16_t cell) const { return FC::Flat(floor.cells[cell]); }
    bool Ray(std::uint16_t cell, Point to) const
    {
        ++rays;
        return world.Sees(Of(cell), to);
    }
    bool Hidden(std::uint16_t cell, std::size_t sweep) const { return !Ray(cell, enemies[sweep]); }
    bool SeesAnchor(std::uint16_t cell) const { return Ray(cell, anchor); }
    bool SeesHealer(std::uint16_t cell) const { return Ray(cell, healer); }
    std::size_t Unseen(std::uint16_t cell) const { return UnseenFrom(world, Of(cell), anchor, rays); }
    bool Straight(Cell from, Cell to) const
    {
        ++ground;
        return world.Straight(FC::Flat(from), FC::Flat(to));
    }
};

struct GroundOnly
{
    World const& world;
    bool Straight(Cell from, Cell to) const { return world.Straight(FC::Flat(from), FC::Flat(to)); }
};

// The scan: one ray a cell
void Scan(FC::Sweep& sweep, World const& world, FC::Floor const& floor, Point enemy)
{
    for (std::uint16_t const cell : sweep.order)
    {
        sweep.sight[cell] = world.Sees(FC::Flat(floor.cells[cell]), enemy) ? FC::Sight::Seen : FC::Sight::Hidden;
        sweep.asked[cell] = 1;
    }
    sweep.halved = sweep.done = true;
}

// Whether a way keeps out of the shut circles, one that holds its start excepted while the way leaves it
bool KeepsOut(FC::Place const& place, std::vector<FC::Circle> const& shut)
{
    for (FC::Circle const& circle : shut)
    {
        bool left = FC::Apart(place.from, circle.at) >= circle.radius;
        Point at = place.from;
        for (std::size_t i = 0; i < place.cornerCount; ++i)
        {
            Point const way = SR::Sub(place.corners[i], at);
            for (int s = 0; s <= 40; ++s)
            {
                float const apart =
                    FC::Apart(SR::Add(at, SR::Scale(way, static_cast<float>(s) / 40.0f)), circle.at) - circle.radius;
                if (left && apart < -0.01f)
                    return false;
                left = left || apart > 0.01f;
            }
            at = place.corners[i];
        }
        if (FC::Apart(place.at, circle.at) < circle.radius)
            return false;
    }
    return true;
}

// A bot walks a way by Aim and SteeringRules::Decide, to within `radius` of its end. `close` false: as the layer walks
// to every other point. Where it comes to rest
Point Walk(World const& world, FC::Place const& place, float radius, bool close)
{
    Point bot = place.from;
    SR::Memory memory;
    std::uint32_t now = 1000;
    int const steps = 20 + static_cast<int>(place.walk / 1.4f * 2.0f);
    for (int step = 0; step < steps; ++step, now += 200)
    {
        FC::Aimed const aimed = FC::Aim(place, world.At(bot), radius, GroundOnly{world});
        SR::Entry entry;
        entry.x = aimed.at.x;
        entry.y = aimed.at.y;
        entry.range = aimed.range;
        entry.rank = Steering::RankValue(Steering::Rank::FightPlace);
        entry.endsAtMs = now + 1000;
        entry.close = close;
        SR::Input in;
        in.bot.x = bot.x;
        in.bot.y = bot.y;
        in.bot.speed = FP::RUN_SPEED;
        in.entries = &entry;
        in.entryCount = 1;
        in.defaultRank = Steering::RankValue(Steering::Rank::DefaultKeepOut);
        in.memory = memory;
        in.nowMs = now;
        SR::Output const out = SR::Decide(in,
                                          [&](float angle, float yards)
                                          {
                                              SR::GroundAnswer answer;
                                              Point const way{std::cos(angle), std::sin(angle)};
                                              answer.status = SR::Ground::Floor;
                                              answer.reached = world.Reached(bot, way, yards);
                                              answer.endX = bot.x + way.x * answer.reached;
                                              answer.endY = bot.y + way.y * answer.reached;
                                              return answer;
                                          });
        memory = out.memory;
        if (out.decision.move == SR::Move::Go)
        {
            Point const way{std::cos(out.decision.angle), std::sin(out.decision.angle)};
            float const yards = std::min(out.decision.yards, FP::RUN_SPEED * SR::STEP_SECONDS);
            bot = SR::Add(bot, SR::Scale(way, world.Reached(bot, way, yards)));
        }
    }
    return bot;
}

// ---- Part b ----

struct Count
{
    long pairs = 0;
    long scanned = 0;  // pairs whose scan has an exit
    long found = 0;
    long near = 0;  // ... at most 2 yd longer
    long spurious = 0;
    long stands = 0;
    long sweepRays = 0;
    long sweepRaysMost = 0;
    long sweepSteps = 0;
    long solveRays = 0;
    long ground = 0;
    long groundMost = 0;
    long cells = 0;
    long cornered = 0;  // ways with a corner ...
    // By how the layer walks, as to every other point and close: ways it leaves before their end, exits at whose end
    // the bot stands in the enemy's sight, stands at whose end it does not see its anchor
    std::array<long, 2> stuck{};
    std::array<long, 2> seen{};
    std::array<long, 2> blind{};
    long exits = 0;
    double floorUs = 0.0;
    double sweepUs = 0.0;
    double exitUs = 0.0;
    double standUs = 0.0;
};

using Clock = std::chrono::steady_clock;
double Us(Clock::time_point from) { return std::chrono::duration<double, std::micro>(Clock::now() - from).count(); }

bool PointOf(World const& world, Random& random, Point round, float least, float most, Point& at)
{
    for (int i = 0; i < 100; ++i)
    {
        float const turn = random.In(0.0f, SR::TWO_PI);
        at = SR::Add(round, SR::Scale({std::cos(turn), std::sin(turn)}, random.In(least, most)));
        if (world.Free(at))
            return true;
    }
    return false;
}

void Play(Kind kind, std::uint32_t seed, Count& count, Tally& tally, bool clocks)
{
    Random random{std::mt19937(seed)};
    World const world = Draw(kind, random);
    Point bot;
    Point enemy;
    Point anchor;
    Point healer;
    if (!PointOf(world, random, {0.0f, 0.0f}, 0.0f, 10.0f, bot) || !PointOf(world, random, bot, 5.0f, 30.0f, enemy) ||
        !world.Sees(bot, enemy) || !PointOf(world, random, bot, 5.0f, 25.0f, anchor) ||
        !PointOf(world, random, bot, 5.0f, 25.0f, healer))
        return;
    std::vector<FC::Circle> shut;
    for (int i = random.Whole(-1, 2); i > 0; --i)
        shut.push_back({SR::Add(bot, {random.In(-9.0f, 9.0f), random.In(-9.0f, 9.0f)}), random.In(2.0f, 5.0f)});

    ++count.pairs;
    FC::Floor floor;
    FC::Walks walks;
    FC::Sweep sweep;
    BuildFloor(world, bot, floor);
    std::vector<Cell> const cells = floor.cells;
    Clock::time_point from = Clock::now();
    FC::Build(floor, cells, bot, world.Height(bot));
    count.floorUs += Us(from);
    count.cells += static_cast<long>(floor.cells.size());
    from = Clock::now();
    FC::WalkFrom(floor, world.At(bot), shut, walks);
    FC::Begin(sweep, floor, walks, 1, enemy, world.Height(enemy));
    double sweepUs = Us(from);
    FC::Sweep scan = sweep;
    FC::Floor scanFloor = floor;
    Scan(scan, world, scanFloor, enemy);

    // The sweep, in steps
    long rays = 0;
    for (int step = 0; !sweep.done && step < 200; ++step)
    {
        double rayUs = 0.0;
        from = Clock::now();
        std::size_t const asked =
            FC::Advance(sweep, floor, walks, FC::RAYS_STEP, 1000u + 200u * static_cast<std::uint32_t>(step),
                        [&](std::uint16_t cell)
                        {
                            Clock::time_point const ray = Clock::now();
                            bool const sees = world.Sees(FC::Flat(floor.cells[cell]), enemy);
                            rayUs += Us(ray);
                            return sees;
                        });
        sweepUs += Us(from) - rayUs;
        rays += static_cast<long>(asked);
        tally.Check(16, asked <= FC::RAYS_STEP, "a step of the sweep asked more than its rays");
    }
    count.sweepUs += sweepUs;
    count.sweepRays += rays;
    count.sweepRaysMost = std::max(count.sweepRaysMost, rays);
    tally.Check(16, sweep.done, "the sweep never ended");
    count.sweepSteps += (rays + static_cast<long>(FC::RAYS_STEP) - 1) / static_cast<long>(FC::RAYS_STEP);

    Asks asks{world, floor, {enemy}, anchor, healer};
    std::array<FC::Sweep*, 1> const sweeps{&sweep};
    from = Clock::now();
    FC::Place const exit = FC::Exit(floor, walks, sweeps, shut, asks);
    if (clocks)
        count.exitUs += Us(from);
    count.solveRays += asks.rays;
    count.ground += asks.ground;
    count.groundMost = std::max(count.groundMost, asks.ground);
    tally.Check(16, asks.rays <= static_cast<long>(FC::TRIES_MAX), "an exit asked too many rays");
    tally.Check(16, asks.ground <= static_cast<long>(FC::GROUND_MAX), "an exit asked too much ground");

    std::array<FC::Sweep*, 1> const scans{&scan};
    Asks const scanAsks{world, scanFloor, {enemy}, anchor, healer};
    FC::Place const best = FC::Exit(scanFloor, walks, scans, shut, scanAsks);
    if (exit.found)
    {
        tally.Check(13, !world.Sees(exit.at, enemy), "an exit in the enemy's sight");
        tally.Check(1, KeepsOut(exit, shut), "an exit or its way in shut ground");
        tally.Check(14, exit.edge <= exit.walk + 0.01f, "the edge lies behind the place");
    }
    count.spurious += exit.found && !best.found;
    if (best.found)
    {
        ++count.scanned;
        count.found += exit.found;
        count.near += exit.found && exit.walk <= best.walk + 2.0f;
    }

    // The stand, of a fresh solve
    FC::Wish wish;
    wish.anchor = anchor;
    wish.most = 30.0f;
    wish.least = random.Whole(0, 1) ? 0.0f : 6.0f;
    wish.budget = 6.0f;
    wish.hasHealer = random.Whole(0, 1) != 0;
    wish.healer = healer;
    wish.healerMost = 38.0f;
    wish.healerCost = 4.0f;
    asks.rays = asks.ground = 0;
    from = Clock::now();
    FC::Stand const stand = FC::Best(floor, walks, &sweep, shut, wish, asks);
    if (clocks)
        count.standUs += Us(from);
    tally.Check(16, asks.rays <= static_cast<long>(FC::RAYS_STEP), "a stand asked more than a step's rays");
    if (stand.place.found)
    {
        ++count.stands;
        tally.Check(13, world.Sees(stand.place.at, anchor), "a stand without its anchor in sight");
        tally.Check(13, FC::InReach(stand.place.at, wish), "a stand out of reach");
        tally.Check(13, !wish.hasHealer || stand.healerSees == world.Sees(stand.place.at, healer),
                    "a stand says wrong whether the healer sees it");
        tally.Check(1, KeepsOut(stand.place, shut), "a stand or its way in shut ground");
        if (stand.exitYards < FC::EXIT_FAR_YARDS)
        {
            // The walk said leads out of that sight: some covered cell of the scan lies within it and a little
            FC::Walks around;
            FC::WalkFrom(scanFloor, world.At(stand.place.at), {}, around);
            bool out = false;
            for (std::size_t c = 0; c < scanFloor.cells.size() && !out; ++c)
                out = around.yards[c] <= stand.exitYards + 2.5f && !world.Sees(FC::Flat(scanFloor.cells[c]), enemy);
            tally.Check(13, out, "a stand's exit is in the enemy's sight");
        }
    }

    constexpr float RADIUS = 1.0f;  // the stances' (VP13): 1.0 hidden, 0.5 near cover
    for (FC::Place const* place : {&exit, &stand.place})
    {
        if (!place->found)
            continue;
        bool const hides = place == &exit;
        count.exits += hides;
        count.cornered += place->cornerCount > 1;
        for (std::size_t close = 0; close < 2; ++close)
        {
            Point const rests = Walk(world, *place, hides ? RADIUS : 0.5f * RADIUS, close == 1);
            count.stuck[close] +=
                place->cornerCount > 1 && FC::Apart(rests, place->at) > (close ? RADIUS + 0.01f : 2.25f);
            count.seen[close] += hides && world.Sees(rests, enemy);
            count.blind[close] += !hides && !world.Sees(rests, anchor);
        }
        for (std::size_t i = 0; !hides && i + 1 < place->cornerCount; ++i)
            tally.Check(13, world.Sees(place->corners[i], anchor), "a stand's way leaves its anchor's sight");
    }
}

// The least share of 14 by kind. The design's 9 of 10 is for walls and pillars. On the ledge the ground itself hides,
// and a thin trunk's shadow is a cell or two wide: the sectors miss more of both
constexpr std::array<float, 6> SHARES{0.9f, 0.9f, 0.7f, 0.85f, 0.9f, 0.9f};

void Judge(std::array<Count, 6> const& counts, Tally& tally)
{
    Count all;
    for (std::size_t k = 0; k < counts.size(); ++k)
    {
        Count const& one = counts[k];
        if (!one.scanned)
            continue;
        float const share = static_cast<float>(one.near) / static_cast<float>(one.scanned);
        tally.Check(14, share >= SHARES[k], (std::string("exits within 2 yd of the scan's: ") + KIND_WORDS[k]).c_str());
        all.cornered += one.cornered;
        all.exits += one.exits;
        all.stuck[1] += one.stuck[1];
        all.seen[1] += one.seen[1];
    }
    tally.Check(20, all.stuck[1] * 500 <= all.cornered, "a way with corners is not walked to its end");
    tally.Check(20, all.seen[1] * 20 <= all.exits, "the bot rests in the enemy's sight at an exit's end");
}

// ---- Part a ----

FC::Place ExitOf(World const& world, Point bot, Point enemy, std::vector<FC::Circle> const& shut = {})
{
    FC::Floor floor;
    FC::Walks walks;
    FC::Sweep sweep;
    BuildFloor(world, bot, floor);
    FC::WalkFrom(floor, world.At(bot), shut, walks);
    FC::Begin(sweep, floor, walks, 1, enemy, world.Height(enemy));
    FC::Advance(sweep, floor, walks, 1000, 1000,
                [&](std::uint16_t cell) { return world.Sees(FC::Flat(floor.cells[cell]), enemy); });
    std::array<FC::Sweep*, 1> const sweeps{&sweep};
    Asks const asks{world, floor, {enemy}, {}, {}};
    return FC::Exit(floor, walks, sweeps, shut, asks);
}

void Hand(Tally& tally)
{
    Point const bot{0.0f, 0.0f};
    Point const enemy{20.0f, 0.0f};

    World wall;
    wall.blocks.push_back({{4.0f, 3.0f}, {4.0f, 12.0f}, 0.5f});
    FC::Place place = ExitOf(wall, bot, enemy);
    tally.Check(0, place.found && place.walk < 7.0f && place.at.y > 2.0f, "a wall beside the bot is an exit");
    tally.Check(0, place.edge > 0.5f && place.edge < place.walk, "the edge lies before the place");

    World tree = wall;
    tree.blocks[0].hides = false;
    tally.Check(0, !ExitOf(tree, bot, enemy).found, "what a cast's ray passes is no exit");
    tally.Check(0, !ExitOf({}, bot, enemy).found, "an open floor has no exit");

    // Through the door of a room, not through its wall
    World room;
    room.blocks = {{{2.0f, 3.0f}, {2.0f, 14.0f}, 0.1f}, {{2.0f, 3.0f}, {-14.0f, 3.0f}, 0.1f}};
    place = ExitOf(room, {-2.0f, 0.0f}, {8.0f, -12.0f});
    tally.Check(0, !place.found || place.walk > 6.0f, "the way leads round a wall, not through it");
    // The same on the diagonal, where the lattice could step through
    World slant;
    slant.blocks = {{{-9.0f, -9.0f}, {9.0f, 9.0f}, 0.05f}};
    FC::Floor floor;
    FC::Walks walks;
    BuildFloor(slant, {2.0f, -1.0f}, floor);
    FC::WalkFrom(floor, {2.0f, -1.0f, 0.0f}, {}, walks);
    std::uint16_t const behind = FC::CellNear(floor, {-2.0f, 2.0f, 0.0f});
    tally.Check(0, behind != FC::NO_CELL && walks.yards[behind] > 10.0f, "no walk through a thin slanted wall");

    // Shut ground on the short way: another way, or another place
    std::vector<FC::Circle> const fire{{{1.5f, 3.0f}, 2.0f}};
    place = ExitOf(wall, bot, enemy, fire);
    tally.Check(1, !place.found || KeepsOut(place, fire), "the way keeps out of the fire");
    // The bot stands in it: it leaves and finds one
    std::vector<FC::Circle> const under{{{-1.0f, 0.0f}, 2.0f}};
    place = ExitOf(wall, bot, enemy, under);
    tally.Check(1, place.found && KeepsOut(place, under), "a way may begin in shut ground");

    // Two floors over each other, and a floor with more points than it may keep
    std::vector<Cell> cells;
    for (int x = -20; x <= 20; ++x)
        for (int y = -20; y <= 20; ++y)
            for (float const z : {0.0f, 4.0f})
                cells.push_back({static_cast<float>(x), static_cast<float>(y), z});
    FC::Build(floor, cells, {0.0f, 0.0f}, 0.0f);
    FC::WalkFrom(floor, {0.0f, 0.0f, 0.1f}, {}, walks);
    tally.Check(0, floor.cells.size() == FC::CELLS_MAX, "a floor keeps at most CELLS_MAX");
    bool mixed = false;
    for (std::size_t c = 0; c < floor.cells.size(); ++c)
        mixed = mixed || (walks.yards[c] < FC::NO_WAY && floor.cells[c].z > 1.0f);
    tally.Check(0, !mixed, "a storey is walked alone");

    // From above a wall hides only the ground close behind it: what lies farther off is seen over its top
    {
        World low;
        low.blocks = {{{-3.0f, 3.0f}, {3.0f, 3.0f}, 0.5f}};
        Point const above{0.0f, -14.0f};
        constexpr float HIGH_YARDS = 8.0f;
        constexpr float TOP_YARDS = 3.5f;
        BuildFloor(low, bot, floor);
        FC::WalkFrom(floor, low.At(bot), {}, walks);
        auto const sees = [&](std::uint16_t c)
        {
            Point const at = FC::Flat(floor.cells[c]);
            float const share = (low.blocks[0].a.y - above.y) / std::max(1.0f, at.y - above.y);
            return low.Sees(at, above) || HIGH_YARDS + EYE_YARDS - HIGH_YARDS * share > TOP_YARDS;
        };
        FC::Sweep sweep;
        FC::Begin(sweep, floor, walks, 1, above, HIGH_YARDS);
        FC::Advance(sweep, floor, walks, 1000, 1, sees);
        long hidden = 0;
        long known = 0;
        for (std::uint16_t const c : sweep.order)
            if (!sees(c))
            {
                ++hidden;
                known += sweep.sight[c] == FC::Sight::Hidden;
            }
        tally.Check(14, hidden >= 10 && known * 2 >= hidden, "a shadow seen over from above is found");
        // Only such an enemy is asked in slices, and not in the short sweep of a cast
        auto const sectors = [&](float z, bool slices)
        {
            FC::Begin(sweep, floor, walks, 1, above, z, slices);
            return sweep.sectors.size();
        };
        float const at = low.At(bot).z;
        std::size_t const level = sectors(at, true);
        tally.Check(14, sectors(at + FC::ABOVE_YARDS - 0.1f, true) == level && sectors(at - 8.0f, true) == level,
                    "an enemy a little higher, or lower, is asked as one on the level");
        tally.Check(14, sectors(at + FC::ABOVE_YARDS + 0.1f, true) > level && sectors(at + 8.0f, false) == level,
                    "a higher one in slices, but not for a cast");
        // At a step's rays every 200 ms the sliced sweep outlasts a look, so it waits for its stands; the other does
        // not
        auto const outlasts = [&](float z)
        {
            FC::Begin(sweep, floor, walks, 1, above, z);
            std::uint32_t now = 1000;
            for (; !sweep.done && now < 60000; now += 200)
            {
                tally.Check(14, !FC::Outlasts(sweep, 1000), "a sweep under way outlasts nothing");
                FC::Advance(sweep, floor, walks, FC::RAYS_STEP, now, sees);
            }
            return FC::Outlasts(sweep, 1000);
        };
        FC::Sweep late;
        late.done = true;
        late.doneMs = 1000 + FC::SWEEP_MS - 200;
        tally.Check(14, FC::Outlasts(late, 1000), "nor is one dropped that ends a step before the next is due");
        tally.Check(14, outlasts(HIGH_YARDS) && !outlasts(at), "a sliced sweep waits for its stands");
    }

    // Several enemies: out of the sight of each
    World two;
    two.blocks = {{{-5.0f, 4.0f}, {5.0f, 4.0f}, 0.5f}};
    std::array<Point, 2> const foes{Point{12.0f, -14.0f}, Point{-12.0f, -14.0f}};
    BuildFloor(two, bot, floor);
    FC::WalkFrom(floor, two.At(bot), {}, walks);
    std::array<FC::Sweep, 2> both;
    for (std::size_t i = 0; i < 2; ++i)
    {
        FC::Begin(both[i], floor, walks, i + 1, foes[i], 0.0f);
        FC::Advance(both[i], floor, walks, 1000, 1,
                    [&](std::uint16_t c) { return two.Sees(FC::Flat(floor.cells[c]), foes[i]); });
    }
    std::array<FC::Sweep*, 2> const sweeps{&both[0], &both[1]};
    Asks const asks{two, floor, {foes[0], foes[1]}, {}, {}};
    place = FC::Exit(floor, walks, sweeps, {}, asks);
    tally.Check(13, place.found && !two.Sees(place.at, foes[0]) && !two.Sees(place.at, foes[1]),
                "a place out of two enemies' sight");
    // VP17's question: the same outside a disc where a hidden enemy is suspected, within a step's rays
    if (place.found)
    {
        Point const disc = place.at;
        auto const near = [disc](Cell const& cell) { return FC::Apart(FC::Flat(cell), disc) <= 3.0f; };
        for (FC::Sweep& sweep : both)
            FC::Spoil(sweep, floor, near);
        asks.rays = 0;
        place = FC::Exit(floor, walks, sweeps, {}, asks, FC::TriesFor(2));
        tally.Check(0, !place.found || FC::Apart(place.at, disc) > 3.0f, "a hidden place lies in no suspected disc");
        tally.Check(13, !place.found || (!two.Sees(place.at, foes[0]) && !two.Sees(place.at, foes[1])),
                    "... and still out of two enemies' sight");
        tally.Check(16, asks.rays <= static_cast<long>(FC::RAYS_STEP), "its last step asked too many rays");
    }
    for (std::size_t sweeps = 1; sweeps <= 5; ++sweeps)
        tally.Check(16, FC::TriesFor(sweeps) >= 1 && FC::TriesFor(sweeps) * sweeps <= FC::RAYS_STEP,
                    "the tries of a place hidden from all fit into a step's rays");

    // The chaser (19)
    FP::Facts pace;
    pace.enemyReach = 5.0f;
    pace.nextCastSeconds = 2.0f;
    pace.speed = 7.0f;
    pace.enemySpeed = 7.0f;
    tally.Check(19, !FC::EnemyGround(pace, enemy, true), "an enemy after the bot and as fast shuts nothing");
    tally.Check(19, FC::EnemyGround(pace, enemy, false)->radius == 6.0f, "one not after the bot shuts its reach");
    pace.enemySpeed = 3.5f;
    tally.Check(19, FC::EnemyGround(pace, enemy, true)->radius == 13.0f, "a slowed one its way in the next cast too");
    pace.enemyMoves = false;
    pace.enemyFreeSpeed = 7.0f;
    pace.enemyHoldEnds = true;
    tally.Check(19, FC::EnemyGround(pace, enemy, true)->radius == 20.0f, "a root that can break counts as over");
    pace.enemyHoldEnds = false;
    tally.Check(19, FC::EnemyGround(pace, enemy, true)->radius == 6.0f, "a hold that lasts shuts the reach");

    // Judge: where the bot stands
    BuildFloor(wall, bot, floor);
    FC::WalkFrom(floor, wall.At(bot), {}, walks);
    FC::Begin(both[0], floor, walks, 1, enemy, 0.0f);
    FC::Advance(both[0], floor, walks, 1000, 1,
                [&](std::uint16_t c) { return wall.Sees(FC::Flat(floor.cells[c]), enemy); });
    // The sweep of an enemy that casts stays while the bot walks; of one that moved, or of another, it does not
    tally.Check(14, FC::KeptInCast(both[0], 1, enemy), "a cast's sweep is made anew while the cast runs");
    tally.Check(14, !FC::KeptInCast(both[0], 1, {enemy.x + FC::SWEEP_MOVED_YARDS, enemy.y}),
                "the sweep of a place the caster left stays");
    tally.Check(14, !FC::KeptInCast(both[0], 2, enemy) && !FC::KeptInCast(both[0], 0, enemy),
                "another enemy's sweep stays for a cast");
    FC::Wish wish;
    wish.anchor = {-10.0f, 0.0f};
    wish.most = 30.0f;
    wish.budget = 6.0f;
    FC::Stand const here = FC::Judge(floor, &both[0], wall.At(bot), true, wish);
    tally.Check(0, here.place.found && here.exitYards > 2.0f && here.exitYards < 7.0f, "the bot's place has an exit");
    tally.Check(0, FC::Judge(floor, nullptr, wall.At(bot), true, wish).cost > here.cost, "without cover it costs more");
}

// Something thin between the bot and its nearest cell: the way begins at another one
struct Screen
{
    World const& world;
    Point a;
    Point b;
    bool Straight(Cell from, Cell to) const
    {
        return World::Between(FC::Flat(from), FC::Flat(to), a, b) > 0.0f &&
               world.Straight(FC::Flat(from), FC::Flat(to));
    }
};

void BeginsElsewhere(Tally& tally)
{
    World const world;
    Screen const screen{world, {0.15f, -0.1f}, {0.15f, 0.1f}};
    Cell const bot{0.3f, 0.0f, 0.0f};
    FC::Floor floor;
    FC::Walks walks;
    BuildFloor(world, FC::Flat(bot), floor);
    std::uint16_t const nearest = FC::CellNear(floor, bot);
    std::uint16_t const end = FC::CellNear(floor, {-2.0f, 0.0f, 0.0f});
    tally.Check(0, !screen.Straight(bot, floor.cells[nearest]), "the screen stands before the nearest cell");
    FC::Place place;
    std::size_t ground = 0;
    FC::Drawn drawn = FC::Drawn::Closed;
    for (std::size_t tries = 0; tries < FC::TRIES_MAX && drawn == FC::Drawn::Closed; ++tries)
    {
        FC::WalkFrom(floor, bot, {}, walks);
        drawn = FC::Draw(floor, walks, end, {}, screen, ground, place);
    }
    tally.Check(0, drawn == FC::Drawn::Yes && place.cornerCount > 0, "a way whose first cell is blocked is given up");
    tally.Check(0, !place.cornerCount || screen.Straight(bot, {place.corners[0].x, place.corners[0].y, 0.0f}),
                "a way begins through something");
    // It is barred from there alone
    FC::WalkFrom(floor, {-0.3f, 0.0f, 0.0f}, {}, walks);
    tally.Check(0, walks.yards[nearest] < 0.5f, "a cell stays barred for a bot that has moved");
}

// VP16's `healer-reach`: the bot between two walls across the enemy's view, each an exit as good as the other; the
// healer sees one side only. `nearer`: how much nearer the side it does not see lies
void HealerReach(Tally& tally, float nearer)
{
    Point const bot{0.0f, 0.0f};
    Point const enemy{25.0f, 0.0f};
    Point const healer{-14.0f, 8.0f};
    World world;
    world.blocks = {{{3.0f, 7.0f}, {3.0f, 13.0f}, 0.5f},
                    {{3.0f, -13.0f + nearer}, {3.0f, -7.0f + nearer}, 0.5f},
                    {{-14.0f, -1.5f}, {-1.0f, -1.5f}, 0.3f}};
    FC::Floor floor;
    FC::Walks walks;
    FC::Sweep sweep;
    BuildFloor(world, bot, floor);
    FC::WalkFrom(floor, world.At(bot), {}, walks);
    FC::Begin(sweep, floor, walks, 1, enemy, 0.0f);
    FC::Advance(sweep, floor, walks, 1000, 1,
                [&](std::uint16_t c) { return world.Sees(FC::Flat(floor.cells[c]), enemy); });
    Point const anchor{22.0f, 0.0f};
    Asks const asks{world, floor, {enemy}, anchor, healer};
    FC::Wish wish;
    wish.anchor = anchor;
    wish.most = 30.0f;
    wish.budget = 2.0f;
    FC::Stand const without = FC::Best(floor, walks, &sweep, {}, wish, asks);
    wish.hasHealer = true;
    wish.healer = healer;
    wish.healerMost = 36.5f;
    wish.healerCost = 4.0f;
    asks.rays = 0;
    FC::Stand const with = FC::Best(floor, walks, &sweep, {}, wish, asks);
    if (nearer > 0.0f)
        tally.Check(HEALER, without.place.found && !world.Sees(without.place.at, healer),
                    "without the healer the nearer side is taken");
    tally.Check(HEALER, with.place.found && with.healerSees && world.Sees(with.place.at, healer),
                "of two places the one the healer sees is taken");
    tally.Check(16, asks.rays <= static_cast<long>(FC::RAYS_STEP), "a stand asked more than a step's rays");
    // It is a cost and no limit: with the healer's side gone the other one is taken all the same
    std::vector<FC::Circle> const shut{{{0.0f, 9.0f}, 8.0f}};
    FC::WalkFrom(floor, world.At(bot), shut, walks);
    FC::Stand const alone = FC::Best(floor, walks, &sweep, shut, wish, asks);
    tally.Check(HEALER, alone.place.found && !alone.healerSees, "a place out of the healer's sight is still a place");
}

// ---- A longer walk ----

struct FarCount
{
    long fights = 0;
    long scanned = 0;  // one ray a cell knows a place with an exit in the budget
    long found = 0;
    long steps = 0;  // of the sweep
    long stepsMost = 0;
};

constexpr std::array<float, 4> FAR_WALKS{8.0f, 14.0f, 20.0f, 28.0f};

// Few obstacles far apart, as on the large arena floors
void PlayFar(std::uint32_t seed, float walk, FarCount& count, Tally& tally)
{
    Random random{std::mt19937(seed)};
    World world;
    for (int i = 0; i < 4; ++i)
    {
        Point const at{(i % 2 ? 17.0f : -17.0f) + random.In(-3.0f, 3.0f),
                       (i / 2 ? 17.0f : -17.0f) + random.In(-3.0f, 3.0f)};
        world.blocks.push_back({at, at, random.In(2.0f, 4.0f)});
    }
    Point bot;
    Point enemy;
    Point anchor;
    if (!PointOf(world, random, {0.0f, 0.0f}, 0.0f, 20.0f, bot) ||
        !PointOf(world, random, {0.0f, 0.0f}, 0.0f, 14.0f, anchor) ||
        !PointOf(world, random, anchor, 2.0f, 20.0f, enemy) || !world.Sees(bot, anchor))
        return;
    std::vector<FC::Circle> shut;
    if (random.Whole(0, 1))
        shut.push_back({enemy, 6.0f});
    FC::Floor floor;
    FC::Walks walks;
    FC::Sweep sweep;
    BuildFloor(world, bot, floor, FC::FloorYards(walk));
    FC::WalkFrom(floor, world.At(bot), shut, walks, FC::SearchYards(walk));
    FC::Begin(sweep, floor, walks, 1, enemy, 0.0f);
    FC::Sweep scan = sweep;
    Scan(scan, world, floor, enemy);
    long steps = 0;
    for (; !sweep.done && steps < 200; ++steps)
        tally.Check(16,
                    FC::Advance(sweep, floor, walks, FC::RAYS_STEP, 1000, [&](std::uint16_t cell)
                                { return world.Sees(FC::Flat(floor.cells[cell]), enemy); }) <= FC::RAYS_STEP,
                    "a step of a wide sweep asked more than its rays");
    ++count.fights;
    count.steps += steps;
    count.stepsMost = std::max(count.stepsMost, steps);
    FC::Wish wish;
    wish.anchor = anchor;
    wish.most = random.Whole(0, 1) ? 38.0f : FC::Apart(bot, anchor) + 1.0f;
    wish.budget = 6.0f;
    wish.walk = walk;
    Asks const asks{world, floor, {enemy}, anchor, {}};
    bool exists = false;
    std::vector<float> exits(floor.cells.size());
    std::vector<std::uint16_t> from(floor.cells.size());
    for (std::size_t c = 0; c < exits.size(); ++c)
        exits[c] = FC::Covered(floor, scan, static_cast<std::uint16_t>(c)) &&
                           !FC::Shut(asks.Of(static_cast<std::uint16_t>(c)), shut)
                       ? 0.0f
                       : FC::NO_WAY;
    FC::Spread(floor, exits, from, wish.budget, [](std::uint16_t, std::uint16_t) { return true; });
    for (std::size_t c = 0; c < exits.size() && !exists; ++c)
        exists = walks.yards[c] <= walk && exits[c] <= wish.budget &&
                 FC::InReach(asks.Of(static_cast<std::uint16_t>(c)), wish) &&
                 world.Sees(asks.Of(static_cast<std::uint16_t>(c)), anchor);
    FC::Stand const stand = FC::Best(floor, walks, &sweep, shut, wish, asks);
    count.scanned += exists;
    count.found += exists && stand.place.found && stand.exitYards <= wish.budget + 1.0f;
    tally.Check(16, asks.rays <= static_cast<long>(FC::RAYS_STEP), "a far stand asked more than a step's rays");
    if (!stand.place.found)
        return;
    tally.Check(FAR, stand.place.walk <= walk + 0.01f, "a stand lies farther than the walk asked for");
    tally.Check(13, world.Sees(stand.place.at, anchor), "a far stand without its anchor in sight");
    tally.Check(1, KeepsOut(stand.place, shut), "a far stand or its way in shut ground");
    tally.Check(FAR, stand.exitKnown || stand.exitYards == FC::EXIT_FAR_YARDS, "a stand's exit is not known");
    tally.Check(13, !stand.exitKnown || !world.Sees(FC::Flat(stand.exit), enemy), "a stand's exit cell is in sight");
    for (std::size_t i = 0; FC::Far(walk) && i < stand.place.cornerCount; ++i)
        tally.Check(FAR, FC::Apart(stand.place.corners[i], anchor) <= wish.most,
                    "a long way leaves its anchor's reach");
}

void FarWalks(Tally& tally, int seeds, bool prints)
{
    // The walks reach as far as they are asked to
    {
        FC::Floor floor;
        FC::Walks walks;
        BuildFloor({}, {0.0f, 0.0f}, floor, FC::FloorYards(20.0f));
        FC::WalkFrom(floor, {}, {}, walks, FC::SearchYards(20.0f));
        std::uint16_t const there = FC::CellNear(floor, {25.0f, 0.0f, 0.0f});
        tally.Check(FAR, there != FC::NO_CELL && walks.yards[there] < 26.0f, "a longer search ends too early");
    }
    // A fence that hides nothing, and the only way round it leaves the anchor's reach
    {
        Point const enemy{10.0f, -25.0f};
        Point const anchor{0.0f, -20.0f};
        World world;
        world.blocks = {{{4.0f, -18.0f}, {4.0f, 5.0f}, 0.2f, false}, {{8.0f, -8.0f}, {12.0f, -8.0f}, 0.5f}};
        FC::Floor floor;
        FC::Walks walks;
        FC::Sweep sweep;
        BuildFloor(world, {0.0f, 0.0f}, floor, FC::FloorYards(20.0f));
        FC::WalkFrom(floor, {}, {}, walks, FC::SearchYards(20.0f));
        FC::Begin(sweep, floor, walks, 1, enemy, 0.0f);
        FC::Advance(sweep, floor, walks, 1000, 1,
                    [&](std::uint16_t cell) { return world.Sees(FC::Flat(floor.cells[cell]), enemy); });
        FC::Wish wish;
        wish.anchor = anchor;
        wish.budget = 6.0f;
        wish.walk = 20.0f;
        wish.most = 21.0f;
        FC::Stand const stand = FC::Best(floor, walks, &sweep, {}, wish, Asks{world, floor, {enemy}, anchor, {}});
        tally.Check(FAR, !stand.place.found || stand.place.at.x < 4.0f,
                    "a way that leaves its anchor's reach is taken");
    }
    // The values without a longer walk are the constants, to the bit
    tally.Check(FAR,
                FC::SearchYards(FC::STAND_WALK_YARDS) == FC::SEARCH_WALK_YARDS &&
                    FC::FloorYards(FC::STAND_WALK_YARDS) == FC::FLOOR_YARDS &&
                    FC::CellsFor(FC::FLOOR_YARDS) == FC::CELLS_MAX && FC::PartsOf(FC::FLOOR_YARDS) == 1 &&
                    FC::PartOf(FC::FLOOR_YARDS, 0).least == 0.0f &&
                    FC::PartOf(FC::FLOOR_YARDS, 0).greatest == FC::FLOOR_YARDS,
                "the short walk's values are the constants");
    long const disc = [&]
    {
        long n = 0;
        for (int x = -18; x <= 18; ++x)
            for (int y = -18; y <= 18; ++y)
                n += x * x + y * y <= 18 * 18;
        return n;
    }();
    for (float const walk : FAR_WALKS)
    {
        float const yards = FC::FloorYards(walk);
        std::size_t const parts = FC::PartsOf(yards);
        long whole = 0;
        std::vector<long> in(parts, 0);
        // Centres off the lattice, distances rounded as the engine rounds them
        constexpr int CENTRES = 100;
        long lost = 0;
        for (int i = 0; i < CENTRES; ++i)
        {
            Point const centre{4055.0f + 0.1f * static_cast<float>(i % 10),
                               2919.0f + 0.1f * static_cast<float>(i / 10)};
            for (int x = FC::Index(centre.x - yards) - 1; x <= FC::Index(centre.x + yards) + 1; ++x)
                for (int y = FC::Index(centre.y - yards) - 1; y <= FC::Index(centre.y + yards) + 1; ++y)
                {
                    Point const at{static_cast<float>(x), static_cast<float>(y)};
                    double const apart = std::hypot(static_cast<double>(at.x) - static_cast<double>(centre.x),
                                                    static_cast<double>(at.y) - static_cast<double>(centre.y));
                    long times = 0;
                    for (std::size_t part = 0; part < parts; ++part)
                    {
                        FC::Ring const ring = FC::PartOf(yards, part);
                        bool const has = apart >= static_cast<double>(ring.least) &&
                                         apart <= static_cast<double>(ring.greatest) &&
                                         FC::InPart(at, centre, yards, part);
                        in[part] += has;
                        times += has;
                    }
                    bool const inside = apart <= static_cast<double>(yards);
                    whole += inside;
                    lost += times != (inside ? 1 : 0);
                }
        }
        tally.Check(FAR, !lost, "a floor point is in no part or in two");
        for (long const points : in)
            tally.Check(FAR, points * 100 <= disc * 103 * CENTRES, "a part of the floor is larger than a short walk's");
        tally.Check(FAR, static_cast<std::size_t>(whole / CENTRES) <= FC::CellsFor(yards),
                    "a floor keeps too few cells");
        FarCount count;
        for (int seed = 0; seed < seeds; ++seed)
            PlayFar(static_cast<std::uint32_t>(seed), walk, count, tally);
        if (prints)
            std::printf(
                "walk %2.0f: %ld fights, a place in %.0f %%, found %.0f %% of them; sweep %.1f steps, most %ld; "
                "floor in %zu parts\n",
                walk, count.fights,
                100.0 * static_cast<double>(count.scanned) / static_cast<double>(std::max(1L, count.fights)),
                100.0 * static_cast<double>(count.found) / static_cast<double>(std::max(1L, count.scanned)),
                static_cast<double>(count.steps) / static_cast<double>(std::max(1L, count.fights)), count.stepsMost,
                parts);
        tally.Check(FAR, !seeds || count.found * 100 >= count.scanned * 85,
                    "the search finds too few of the far places");
    }
}

// ---- A stand that sees where its anchor may go ----

// A solve as FightCover::Step makes it, a call a step
FC::Stand Over(FC::Floor& floor, FC::Walks const& walks, FC::Sweep& sweep, std::vector<FC::Circle> const& shut,
               FC::Wish const& wish, Asks const& asks, Tally& tally, long& steps)
{
    FC::Solve solve;
    FC::Stand stand;
    for (steps = 1;; ++steps)
    {
        long const before = asks.rays;
        long const ground = asks.ground;
        bool const done = FC::BestOver(floor, walks, &sweep, shut, wish, asks, solve, stand);
        tally.Check(16, asks.rays - before <= static_cast<long>(FC::RAYS_STEP),
                    "a step of a wide solve asked more than its rays");
        tally.Check(16, asks.ground - ground <= static_cast<long>(FC::GROUND_MAX),
                    "a step of a wide solve asked more than its ground questions");
        if (done)
            break;
        if (steps == 20)
        {
            tally.Check(16, false, "a wide solve has no end");
            break;
        }
    }
    tally.Check(16, steps <= static_cast<long>(FC::SOLVE_STEPS), "a wide solve takes more than its steps");
    return stand;
}

struct WideCount
{
    long places = 0;                // both solves found one ...
    std::array<long, 2> unseen{};   // ... sides those do not see: a solve without the cost, one with it
    std::array<double, 2> lasts{};  // ... and yards the anchor can walk until it is out of sight, in all directions
    std::array<double, 2> walks{};
    std::array<long, 2> found{};
    long steps = 0;
    long rays = 0;
    double us = 0.0;
};

void PlayWide(std::uint32_t seed, float walk, WideCount& count, Tally& tally)
{
    Random random{std::mt19937(seed)};
    World world;
    // A pillar more than on an arena floor in each direction: here many places see their anchor through a gap
    for (int i = 0; i < 9; ++i)
    {
        Point const at{static_cast<float>(i % 3 - 1) * 11.0f + random.In(-3.0f, 3.0f),
                       static_cast<float>(i / 3 - 1) * 11.0f + random.In(-3.0f, 3.0f)};
        world.blocks.push_back({at, at, random.In(1.0f, 3.5f)});
    }
    Point bot;
    Point enemy;
    Point anchor;
    if (!PointOf(world, random, {0.0f, 0.0f}, 0.0f, 20.0f, bot) ||
        !PointOf(world, random, {0.0f, 0.0f}, 0.0f, 14.0f, anchor) ||
        !PointOf(world, random, anchor, 2.0f, 20.0f, enemy) || !world.Sees(bot, anchor))
        return;
    std::vector<FC::Circle> const shut{{enemy, 6.0f}};
    FC::Floor floor;
    FC::Walks walks;
    FC::Sweep sweep;
    BuildFloor(world, bot, floor, FC::FloorYards(walk));
    FC::WalkFrom(floor, world.At(bot), shut, walks, FC::SearchYards(walk));
    FC::Begin(sweep, floor, walks, 1, enemy, 0.0f);
    FC::Advance(sweep, floor, walks, 1000, 1,
                [&](std::uint16_t cell) { return world.Sees(FC::Flat(floor.cells[cell]), enemy); });
    FC::Wish wish;
    wish.anchor = anchor;
    wish.most = 38.0f;
    wish.budget = 6.0f;
    wish.walk = walk;
    FC::Sweep plain = sweep;
    FC::Sweep old = sweep;
    std::array<FC::Stand, 2> stands;
    stands[0] = FC::Best(floor, walks, &plain, shut, wish, Asks{world, floor, {enemy}, anchor, {}});
    wish.sideCost = 4.0f;
    Asks const asks{world, floor, {enemy}, anchor, {}};
    long steps = 0;
    auto const start = Clock::now();
    stands[1] = Over(floor, walks, sweep, shut, wish, asks, tally, steps);
    count.us += Us(start);
    count.steps += steps;
    count.rays += asks.rays;
    FC::Stand const& stand = stands[1];
    for (std::size_t i = 0; i < 2; ++i)
        count.found[i] += stands[i].place.found;
    if (!stand.place.found)
        return;
    long none = 0;
    tally.Check(WIDE, stand.unseen == UnseenFrom(world, stand.place.at, anchor, none), "a stand's sides are not asked");
    tally.Check(13, world.Sees(stand.place.at, anchor), "a wide stand without its anchor in sight");
    tally.Check(13, !stand.exitKnown || !world.Sees(FC::Flat(stand.exit), enemy), "a wide stand's exit is in sight");
    tally.Check(1, KeepsOut(stand.place, shut), "a wide stand or its way in shut ground");
    // The sweep waits for its solve, and its enemy walks on meanwhile
    Point moved;
    if (PointOf(world, random, enemy, 3.0f, 10.0f, moved))
    {
        long more = 0;
        FC::Stand const late =
            Over(floor, walks, old, shut, wish, Asks{world, floor, {moved}, anchor, {}}, tally, more);
        tally.Check(WIDE, !late.exitKnown || !world.Sees(FC::Flat(late.exit), moved),
                    "a wide stand's exit is in the sight of an enemy that moved");
    }
    // The held place is judged as it was chosen, but for its walk: else the two would take turns
    FC::Stand const held = FC::Judge(floor, &sweep, world.At(stand.place.at), true, wish, shut, stand.unseen);
    tally.Check(WIDE, held.cost <= stand.cost - FC::WALK_WEIGHT * stand.place.walk + FC::EXIT_WEIGHT * 1.5f,
                "a place is worth less once the bot is there");
    if (!stands[0].place.found)
        return;
    ++count.places;
    for (std::size_t i = 0; i < 2; ++i)
    {
        Point const at = stands[i].place.at;
        count.unseen[i] += static_cast<long>(UnseenFrom(world, at, anchor, none));
        count.walks[i] += static_cast<double>(stands[i].place.walk);
        for (std::size_t k = 0; k < 8; ++k)
        {
            Point const way = SR::Direction(k * 3);
            float const most = world.Reached(anchor, way, 10.0f);
            float yards = 0.0f;
            while (yards < most && world.Sees(at, SR::Add(anchor, SR::Scale(way, yards))))
                yards += 0.5f;
            count.lasts[i] += yards >= most ? 10.0 : static_cast<double>(yards);
        }
    }
}

void Wide(Tally& tally, int seeds, bool prints)
{
    // Two covers beside the bot, the nearer one behind a wall's end that leaves its anchor alone in sight
    {
        Point const bot{0.0f, 0.0f};
        Point const enemy{25.0f, 0.0f};
        Point const anchor{22.0f, 0.0f};
        World world;
        world.blocks = {{{3.0f, 7.0f}, {3.0f, 13.0f}, 0.5f},
                        {{3.0f, -11.5f}, {3.0f, -5.5f}, 0.5f},
                        {{12.0f, -9.0f}, {12.0f, -3.4f}, 0.3f}};
        FC::Floor floor;
        FC::Walks walks;
        FC::Sweep sweep;
        auto const solve = [&](float sideCost, std::vector<FC::Circle> const& shut)
        {
            BuildFloor(world, bot, floor);
            FC::WalkFrom(floor, world.At(bot), shut, walks);
            FC::Begin(sweep, floor, walks, 1, enemy, 0.0f);
            FC::Advance(sweep, floor, walks, 1000, 1,
                        [&](std::uint16_t c) { return world.Sees(FC::Flat(floor.cells[c]), enemy); });
            FC::Wish wish;
            wish.anchor = anchor;
            wish.most = 30.0f;
            wish.budget = 3.5f;
            wish.sideCost = sideCost;
            long steps = 0;
            return Over(floor, walks, sweep, shut, wish, Asks{world, floor, {enemy}, anchor, {}}, tally, steps);
        };
        FC::Stand const without = solve(0.0f, {});
        FC::Stand const with = solve(4.0f, {});
        FC::Stand const alone = solve(4.0f, {{{0.0f, 9.0f}, 8.0f}});
        if (prints)
            for (FC::Stand const* stand : {&without, &with, &alone})
                std::printf("wide, two covers: %d at %.1f %.1f, %zu sides unseen, cost %.1f\n", stand->place.found,
                            static_cast<double>(stand->place.at.x), static_cast<double>(stand->place.at.y),
                            stand->unseen, static_cast<double>(stand->cost));
        tally.Check(WIDE, without.place.found && without.place.at.y < 0.0f && without.unseen,
                    "without the cost the nearer side is taken");
        tally.Check(WIDE, with.place.found && with.place.at.y > 0.0f && !with.unseen,
                    "of two places the one that sees beside its anchor is taken");
        tally.Check(WIDE, alone.place.found && alone.unseen, "a place that does not is still a place");
        tally.Check(WIDE,
                    FC::Judge(floor, nullptr, {}, true, {}).cost == FC::Judge(floor, nullptr, {}, true, {}, {}, 2).cost,
                    "without the cost the sides count for nothing");
    }
    // A place beyond the walk that allows now is told, not taken
    {
        World world;
        world.blocks = {{{-14.0f, -3.0f}, {-14.0f, 3.0f}, 0.5f}};
        Point const enemy{15.0f, 0.0f};
        Point const anchor{5.0f, 5.0f};
        FC::Floor floor;
        FC::Walks walks;
        FC::Sweep sweep;
        BuildFloor(world, {}, floor, FC::FloorYards(20.0f));
        FC::WalkFrom(floor, {}, {}, walks, FC::SearchYards(20.0f));
        FC::Begin(sweep, floor, walks, 1, enemy, 0.0f);
        FC::Advance(sweep, floor, walks, 1000, 1,
                    [&](std::uint16_t c) { return world.Sees(FC::Flat(floor.cells[c]), enemy); });
        FC::Wish wish;
        wish.anchor = anchor;
        wish.most = 38.0f;
        wish.budget = 3.0f;
        wish.walk = 8.0f;
        Asks const asks{world, floor, {enemy}, anchor, {}};
        tally.Check(WIDE, FC::Best(floor, walks, &sweep, {}, wish, asks).farther == FC::NO_WAY,
                    "a bot that never walks farther has no farther place");
        wish.longest = 20.0f;
        FC::Stand const stand = FC::Best(floor, walks, &sweep, {}, wish, asks);
        tally.Check(WIDE, stand.farther < 9.0f && (!stand.place.found || stand.place.walk <= 8.01f),
                    "a place beyond the walk that allows now is not told");
    }
    for (float const walk : FAR_WALKS)
    {
        WideCount count;
        for (int seed = 0; seed < seeds; ++seed)
            PlayWide(static_cast<std::uint32_t>(seed), walk, count, tally);
        double const places = static_cast<double>(std::max(1L, count.places));
        double const solves = static_cast<double>(std::max(1, seeds));
        if (prints)
            std::printf(
                "wide, walk %2.0f: found %ld without, %ld with; sides unseen %.2f, %.2f; the anchor goes %.1f, %.1f yd "
                "until out of sight; walk %.1f, %.1f yd; %.1f steps, %.1f rays, %.0f us a solve\n",
                static_cast<double>(walk), count.found[0], count.found[1],
                static_cast<double>(count.unseen[0]) / places, static_cast<double>(count.unseen[1]) / places,
                count.lasts[0] / places / 8.0, count.lasts[1] / places / 8.0, count.walks[0] / places,
                count.walks[1] / places, static_cast<double>(count.steps) / solves,
                static_cast<double>(count.rays) / solves, count.us / solves);
        tally.Check(WIDE, !seeds || count.found[1] * 100 >= count.found[0] * 95, "a wide solve finds too few places");
        tally.Check(WIDE, !seeds || count.unseen[1] * 10 <= count.unseen[0] * 8,
                    "a wide solve's places see no more than others");
    }
}

// ---- A place out of the sight of all (Steering::HiddenPlace) ----

// A search as FightCover::Ask makes it: a sweep an enemy, one after the other, then the place
FC::Place HiddenFrom(World const& world, Point bot, std::vector<Point> const& foes, float walk, FC::Floor& floor,
                     Tally& tally)
{
    float const standWalk = FC::HiddenStandWalk(walk);
    FC::Walks walks;
    BuildFloor(world, bot, floor, FC::FloorYards(standWalk));
    FC::WalkFrom(floor, world.At(bot), {}, walks, FC::SearchYards(standWalk));
    std::vector<FC::Sweep> sweeps(foes.size());
    std::vector<FC::Sweep*> all;
    for (std::size_t i = 0; i < foes.size(); ++i)
    {
        FC::Begin(sweeps[i], floor, walks, i + 1, foes[i], world.Height(foes[i]));
        while (!sweeps[i].done)
            tally.Check(16,
                        FC::Advance(sweeps[i], floor, walks, FC::RAYS_STEP, 1, [&](std::uint16_t cell)
                                    { return world.Sees(FC::Flat(floor.cells[cell]), foes[i]); }) <= FC::RAYS_STEP,
                        "a step of a hidden place's sweep asked more than its rays");
        all.push_back(&sweeps[i]);
    }
    FC::Place place;
    for (std::size_t round = 0; round < FC::TRIES_MAX && !place.found; ++round)
    {
        Asks const asks{world, floor, foes, {}, {}};
        place = FC::Exit(floor, walks, all, {}, asks, FC::TriesFor(foes.size()));
        tally.Check(16, asks.rays <= static_cast<long>(FC::RAYS_STEP), "a hidden place asked more than a step's rays");
    }
    return place;
}

void Hidden(Tally& tally, int seeds, bool prints)
{
    // The default is the search as it was, to the bit; the longest walk has its floor and its search
    tally.Check(HIDDEN, FC::HiddenStandWalk(FC::SEARCH_WALK_YARDS) == FC::STAND_WALK_YARDS,
                "the default walk is not the one before");
    float const most = FC::HiddenStandWalk(FC::HIDDEN_WALK_MOST);
    tally.Check(HIDDEN,
                FC::SearchYards(most) == FC::HIDDEN_WALK_MOST &&
                    FC::FloorYards(most) == FC::HIDDEN_WALK_MOST + FC::FLOOR_MOVED_YARDS &&
                    FC::PartsOf(FC::FloorYards(most)) == 3 && FC::HiddenStandWalk(100.0f) == most,
                "the longest walk's search, floor or parts");

    // One wall, its far side some 20 yd of walk away
    World world;
    world.blocks = {{{16.0f, -4.0f}, {16.0f, 4.0f}, 0.5f}};
    Point const enemy{-15.0f, 0.0f};
    FC::Floor floor;
    tally.Check(HIDDEN, !HiddenFrom(world, {}, {enemy}, FC::SEARCH_WALK_YARDS, floor, tally).found,
                "a hidden place farther than the walk");
    FC::Place const place = HiddenFrom(world, {}, {enemy}, FC::HIDDEN_WALK_MOST, floor, tally);
    tally.Check(HIDDEN, place.found && place.at.x > 16.0f && place.walk <= FC::HIDDEN_WALK_MOST,
                "a hidden place within a long walk is missed");

    // Whom it is hidden from: the nearest, and a healer left out takes nobody's place
    std::vector<FC::Foe> foes{{30.0f, 3, false}, {10.0f, 1, true}, {20.0f, 2, false}};
    std::array<std::uint64_t, 2> ids{};
    tally.Check(HIDDEN, FC::HidesFrom(foes, true, ids) == 2 && ids[0] == 1 && ids[1] == 2, "the nearest two");
    tally.Check(HIDDEN, FC::HidesFrom(foes, false, ids) == 2 && ids[0] == 2 && ids[1] == 3,
                "... a healer left out counts for nobody");
    std::vector<FC::Foe> healer{{10.0f, 1, true}};
    tally.Check(HIDDEN, FC::HidesFrom(healer, false, ids) == 0, "a healer alone leaves nobody");
    tally.Check(HIDDEN,
                FC::ShownHealer(true, false, false, true) && FC::ShownHealer(true, false, true, false) &&
                    !FC::ShownHealer(true, false, false, false) && !FC::ShownHealer(true, true, false, true) &&
                    !FC::ShownHealer(false, false, false, true),
                "a healer is one that shows it");

    // Whether it still serves: shut ground and discs without a ray, then a ray an enemy up to the first that sees it
    std::vector<FC::Circle> const fire{{{0.0f, 0.0f}, 5.0f}};
    std::size_t rays = 0;
    auto const seenBy = [&rays](std::size_t which)
    {
        rays = 0;
        return [&rays, which](std::size_t i)
        {
            ++rays;
            return i != which;
        };
    };
    tally.Check(HIDDEN, FC::Holds({}, {}, false, 3, seenBy(9)) == FC::Held::Holds && rays == 3, "a place that holds");
    tally.Check(HIDDEN, FC::Holds({}, {}, false, 3, seenBy(1)) == FC::Held::Seen && rays == 2,
                "a place one of several sees");
    tally.Check(HIDDEN, FC::Holds({}, fire, false, 3, seenBy(9)) == FC::Held::Shut && !rays, "a place in the fire");
    tally.Check(HIDDEN, FC::Holds({}, {}, true, 3, seenBy(9)) == FC::Held::Suspected && !rays,
                "a place near a suspected enemy");
    tally.Check(HIDDEN, FC::Holds({}, {}, false, 0, seenBy(0)) == FC::Held::Holds, "nobody to hide from");

    // Drawn floors with one to three enemies
    long asked = 0;
    long exist = 0;
    long found = 0;
    for (int seed = 0; seed < seeds; ++seed)
    {
        Random random{std::mt19937(static_cast<std::uint32_t>(seed))};
        World drawn;
        for (int i = 0; i < 4; ++i)
        {
            Point const at{(i % 2 ? 17.0f : -17.0f) + random.In(-3.0f, 3.0f),
                           (i / 2 ? 17.0f : -17.0f) + random.In(-3.0f, 3.0f)};
            drawn.blocks.push_back({at, at, random.In(2.0f, 4.0f)});
        }
        Point bot;
        std::vector<Point> enemies(static_cast<std::size_t>(random.Whole(1, 3)));
        bool drawnAll = PointOf(drawn, random, {0.0f, 0.0f}, 0.0f, 20.0f, bot);
        for (Point& at : enemies)
            drawnAll = drawnAll && PointOf(drawn, random, bot, 5.0f, 30.0f, at);
        if (!drawnAll)
            continue;
        ++asked;
        FC::Place const answer = HiddenFrom(drawn, bot, enemies, FC::HIDDEN_WALK_MOST, floor, tally);
        // One ray a cell and enemy: is there a cell that is hidden with all round it?
        FC::Walks walks;
        FC::WalkFrom(floor, drawn.At(bot), {}, walks, FC::HIDDEN_WALK_MOST);
        std::vector<FC::Sweep> scans(enemies.size());
        for (std::size_t i = 0; i < enemies.size(); ++i)
        {
            FC::Begin(scans[i], floor, walks, i + 1, enemies[i], 0.0f);
            Scan(scans[i], drawn, floor, enemies[i]);
        }
        bool any = false;
        for (std::size_t c = 0; c < floor.cells.size() && !any; ++c)
            any = walks.yards[c] < FC::NO_WAY &&
                  std::all_of(scans.begin(), scans.end(), [&floor, c](FC::Sweep const& scan)
                              { return FC::Covered(floor, scan, static_cast<std::uint16_t>(c)); });
        exist += any;
        found += any && answer.found;
        if (!answer.found)
            continue;
        tally.Check(HIDDEN, answer.walk <= FC::HIDDEN_WALK_MOST + 0.01f,
                    "a hidden place farther than the longest walk");
        tally.Check(13,
                    FC::Holds(answer.at, {}, false, enemies.size(),
                              [&](std::size_t i) { return !drawn.Sees(answer.at, enemies[i]); }) == FC::Held::Holds,
                    "a hidden place does not hold as it is found");
    }
    tally.Check(HIDDEN, found * 100 >= exist * 85, "the search finds too few of the hidden places");
    if (prints)
        std::printf("hidden place, walk 24, 1 to 3 enemies: %ld asked, %ld have one, found %.0f %% of them\n", asked,
                    exist, 100.0 * static_cast<double>(found) / static_cast<double>(std::max(1L, exist)));
}

// What the enemies near a place cost, and that the search takes a place in the open for them
void KeepsOff(Tally& tally)
{
    auto const cost = [](float yards, bool melee)
    {
        std::array<FC::Threat, 1> const threat{{{{yards, 0.0f}, melee}}};
        return FC::KeepOffCost({}, threat);
    };
    tally.Check(OFF, cost(31.0f, false) == 0.0f && cost(60.0f, false) == 0.0f, "nothing is gained beyond the range");
    tally.Check(OFF, cost(30.0f, false) > 0.0f && cost(25.0f, false) > cost(28.0f, false), "nearer costs more");
    tally.Check(
        OFF,
        cost(20.9f, false) >= cost(21.1f, false) + FC::KEEP_OFF_NEAR_COST && cost(5.0f, false) == cost(20.0f, false),
        "a step where the short spells reach, and no more below it");
    tally.Check(OFF, cost(12.0f, true) == 0.0f && cost(3.0f, true) > 0.0f && cost(0.0f, true) < cost(20.0f, false),
                "a melee enemy costs less, and only near by");

    World const world;  // nothing stands on it
    Point const caster{12.0f, 0.0f};
    Point const anchor{-14.0f, 0.0f};
    std::array<FC::Threat, 1> const threats{{{caster, false}}};
    FC::Floor floor;
    FC::Walks walks;
    BuildFloor(world, {}, floor, FC::FloorYards(20.0f));
    FC::WalkFrom(floor, {}, {}, walks, FC::SearchYards(20.0f));
    FC::Wish wish;
    wish.anchor = anchor;
    wish.most = 33.0f;
    wish.budget = FC::EXIT_FAR_YARDS;
    wish.walk = wish.longest = 20.0f;
    Asks const asks{world, floor, {caster}, anchor, {}};
    FC::Stand const near = FC::Best(floor, walks, nullptr, {}, wish, asks);
    tally.Check(OFF, near.place.found && near.place.walk < 1.0f && near.cost < 0.5f,
                "without an enemy to keep off the bot has no reason to walk");
    wish.threats = threats;
    FC::Stand const here = FC::Judge(floor, nullptr, {}, true, wish);
    FC::Stand const best = FC::Best(floor, walks, nullptr, {}, wish, asks);
    tally.Check(OFF, here.off == 14.0f && here.cost == here.off,
                "where the bot stands costs what the enemy's range does");
    tally.Check(
        OFF,
        best.place.found && FC::Apart(best.place.at, caster) >= 30.0f && best.off < 1.01f && best.place.walk < 20.1f,
        "the search does not leave the enemy's range");
    FC::Solve solve;
    FC::Stand wide;
    bool const done = FC::BestOver(floor, walks, nullptr, {}, wish, asks, solve, wide);
    tally.Check(OFF, done && wide.place.found && std::fabs(wide.cost - best.cost) < 0.01f,
                "the solve over several steps finds another place");
    // A hide keeps a sweep beside it, here an old one that says hidden everywhere: exits that count for nothing take no
    // tries and no rays, and a long way is not given up for one that lies open
    FC::Sweep sweep;
    FC::Begin(sweep, floor, walks, 1, caster, 0.0f);
    FC::Advance(sweep, floor, walks, 1000, 1, [](std::uint16_t) { return false; });
    FC::Stand const beside = FC::Best(floor, walks, &sweep, {}, wish, asks);
    tally.Check(OFF, beside.place.found && !beside.exitKnown && std::fabs(beside.cost - best.cost) < 0.01f,
                "a sweep kept for a hide changes the place");
    tally.Check(OFF, !FC::Judge(floor, &sweep, {}, true, wish).exitKnown,
                "... or what is said of where the bot stands");
    wish.walk = 8.0f;
    tally.Check(OFF, FC::Best(floor, walks, nullptr, {}, wish, asks).farther < here.cost - 3.0f,
                "a place beyond the walk that allows now is not told");
    // The enemy went away since
    FC::Stand anew = here;
    std::array<FC::Threat, 1> const gone{{{{40.0f, 0.0f}, false}}};
    FC::KeepOffAnew(anew, gone);
    tally.Check(OFF, anew.off == 0.0f && anew.cost == 0.0f, "an old answer keeps the cost of an enemy that left");
}

// The nearest point that reaches and sees an enemy (section 1.20), against a ray to each cell. The looks go on where
// the last one stopped, 10 rays each
void Outward(Tally& tally, int seeds, bool prints)
{
    struct Rays
    {
        World const& world;
        FC::Floor const& floor;
        Point target;
        Point mate;
        long& rays;

        bool Sees(std::uint16_t cell, Point to) const
        {
            ++rays;
            return world.Sees(FC::Flat(floor.cells[cell]), to);
        }
        bool SeesTarget(std::uint16_t cell) const { return Sees(cell, target); }
        bool SeesMate(std::uint16_t cell) const { return Sees(cell, mate); }
    };
    constexpr std::size_t LOOK_RAYS = 10;
    long exist = 0;
    long found = 0;
    long looks = 0;
    long first = 0;
    long near = 0;
    long mateSeen = 0;
    long mateCould = 0;
    for (int seed = 0; seed < seeds; ++seed)
    {
        Random random{std::mt19937(static_cast<std::uint32_t>(seed) * 7919u + 11u)};
        World const world = Draw(static_cast<Kind>(seed % static_cast<int>(Kind::Count)), random);
        Point const bot{random.In(-3.0f, 3.0f), random.In(-3.0f, 3.0f)};
        float const turn = random.In(0.0f, SR::TWO_PI);
        float const yards = random.In(12.0f, 32.0f);
        FC::Toward wish;
        wish.target = SR::Add(bot, {yards * std::cos(turn), yards * std::sin(turn)});
        wish.most = seed % 2 ? 17.0f : 27.0f;
        wish.walk = 14.0f;
        wish.from = bot;
        wish.hasMate = true;
        wish.mate = SR::Add(bot, {random.In(-15.0f, 15.0f), random.In(-15.0f, 15.0f)});
        wish.mateMost = 18.0f;
        if (!world.Free(bot) || !world.Free(wish.target) || !world.Free(wish.mate))
            continue;
        FC::Floor floor;
        BuildFloor(world, bot, floor);
        FC::Walks walks;
        std::vector<FC::Circle> const shut{{SR::Add(bot, {6.0f, 6.0f}), 3.0f}};
        FC::WalkFrom(floor, world.At(bot), shut, walks, FC::SEARCH_WALK_YARDS + 4.0f);

        float best = FC::NO_WAY;
        bool both = false;
        for (std::size_t c = 0; c < floor.cells.size(); ++c)
        {
            Point const at = FC::Flat(floor.cells[c]);
            if (walks.yards[c] > wish.walk || FC::Apart(at, wish.target) > wish.most ||
                FC::Apart(at, wish.mate) > wish.mateMost || !world.Sees(at, wish.target))
                continue;
            best = std::min(best, walks.yards[c]);
            both = both || world.Sees(at, wish.mate);
        }
        exist += best < FC::NO_WAY;
        FC::Refused refused;
        std::uint16_t cell = FC::NO_CELL;
        for (int look = 0; look < 5 && cell == FC::NO_CELL; ++look)
        {
            long rays = 0;
            cell =
                FC::Nearest(floor, walks, wish, refused, LOOK_RAYS, Rays{world, floor, wish.target, wish.mate, rays});
            tally.Check(OUT, rays <= static_cast<long>(LOOK_RAYS), "a look asks more rays than it has");
            looks += best < FC::NO_WAY;
            first += best < FC::NO_WAY && !look && cell != FC::NO_CELL;
        }
        if (cell == FC::NO_CELL)
            continue;
        Point const at = FC::Flat(floor.cells[cell]);
        tally.Check(OUT, world.Sees(at, wish.target), "the point does not see its enemy");
        tally.Check(OUT, FC::Apart(at, wish.target) <= wish.most, "the point does not reach its enemy");
        tally.Check(OUT, walks.yards[cell] <= wish.walk, "the point lies farther than the walk");
        tally.Check(OUT, FC::Apart(at, wish.mate) <= wish.mateMost, "the point leaves the mate");
        tally.Check(OUT, !FC::Shut(at, shut), "the point lies in shut ground");
        ++found;
        near += walks.yards[cell] <= best + 3.0f;
        mateCould += both;
        mateSeen += both && world.Sees(at, wish.mate);
    }
    tally.Check(OUT, exist > 0 && found * 100 >= exist * 90, "the looks find too few of the points");
    tally.Check(OUT, near * 100 >= found * 75, "the points found are not the near ones");
    if (prints)
        std::printf(
            "toward an enemy: %ld have a point, found %.0f %%, in the first look %.0f %%, %.2f looks; within 3 yd of "
            "the nearest %.0f %%; the mate in sight %.0f %% of those where it can be\n",
            exist, 100.0 * static_cast<double>(found) / static_cast<double>(std::max(1L, exist)),
            100.0 * static_cast<double>(first) / static_cast<double>(std::max(1L, exist)),
            static_cast<double>(looks) / static_cast<double>(std::max(1L, exist)),
            100.0 * static_cast<double>(near) / static_cast<double>(std::max(1L, found)),
            100.0 * static_cast<double>(mateSeen) / static_cast<double>(std::max(1L, mateCould)));

    // A wall between them hides every point the first look asks: the next one goes on from there
    World wall;
    wall.blocks.push_back({{8.0f, -5.0f}, {8.0f, 5.0f}, 0.5f});
    FC::Toward wish;
    wish.target = {16.0f, 0.0f};
    wish.most = 27.0f;
    wish.walk = 14.0f;
    FC::Floor floor;
    BuildFloor(wall, {}, floor);
    FC::Walks walks;
    FC::WalkFrom(floor, {}, {}, walks);
    FC::Refused refused;
    long rays = 0;
    Rays const asks{wall, floor, wish.target, {}, rays};
    int count = 1;
    while (FC::Nearest(floor, walks, wish, refused, LOOK_RAYS, asks) == FC::NO_CELL && count < 8)
        ++count;
    tally.Check(OUT, count > 1 && count < 7, "the looks do not go on where the last one stopped");
}

bool Caught(FC::Mutant mutant, int invariant, char const* name, int seeds)
{
    FC::mutant = mutant;
    Tally tally;
    tally.quiet = true;
    std::array<Count, 6> counts;
    Hand(tally);
    if (mutant == FC::Mutant::GivesUpAtFirst)
        BeginsElsewhere(tally);
    HealerReach(tally, 0.0f);
    HealerReach(tally, 1.0f);
    for (std::size_t k = 0; k < counts.size(); ++k)
        for (int seed = 0; seed < seeds; ++seed)
            Play(static_cast<Kind>(k), static_cast<std::uint32_t>(seed), counts[k], tally, false);
    Judge(counts, tally);
    if (invariant == FAR)
        FarWalks(tally, 300, false);
    if (invariant == OFF)
        KeepsOff(tally);
    if (invariant == HIDDEN)
        Hidden(tally, 0, false);
    if (invariant == OUT)
        Outward(tally, 600, false);
    if (invariant == WIDE || mutant == FC::Mutant::SolvesAtOnce)
        Wide(tally, 300, false);
    FC::mutant = FC::Mutant::None;
    long const by = tally.failedBy[invariant];
    std::printf("  mutant %-16s invariant %2d: %s (%ld)\n", name, invariant, by ? "caught" : "NOT CAUGHT", by);
    return by > 0;
}
}  // namespace

int main(int argc, char** argv)
{
    int const seeds = argc > 1 ? std::atoi(argv[1]) : 1500;
    Tally tally;
    Hand(tally);
    BeginsElsewhere(tally);
    HealerReach(tally, 0.0f);
    HealerReach(tally, 1.0f);
    std::array<Count, 6> counts;
    for (std::size_t k = 0; k < counts.size(); ++k)
        for (int seed = 0; seed < seeds; ++seed)
            Play(static_cast<Kind>(k), static_cast<std::uint32_t>(seed), counts[k], tally, true);
    Judge(counts, tally);
    FarWalks(tally, seeds, true);
    Wide(tally, seeds, true);
    Hidden(tally, seeds, true);
    KeepsOff(tally);
    Outward(tally, 6000, true);

    std::printf("%-8s %6s %6s %6s %6s %6s %6s | %5s %4s %5s %6s %4s | %6s | %5s %6s %6s %6s\n", "floor", "pairs",
                "exits", "found", "near%", "extra", "stands", "rays", "most", "solve", "ground", "most", "corner",
                "build", "sweep", "exit", "stand");
    for (std::size_t k = 0; k < counts.size(); ++k)
    {
        Count const& c = counts[k];
        double const pairs = static_cast<double>(std::max(1L, c.pairs));
        std::printf(
            "%-8s %6ld %6ld %6ld %6.1f %6ld %6ld | %5.1f %4ld %5.2f %6.2f %4ld | %6ld | %5.1f %6.1f "
            "%6.1f %6.1f\n",
            KIND_WORDS[k], c.pairs, c.scanned, c.found,
            100.0 * static_cast<double>(c.near) / static_cast<double>(std::max(1L, c.scanned)), c.spurious, c.stands,
            static_cast<double>(c.sweepRays) / pairs, c.sweepRaysMost, static_cast<double>(c.solveRays) / pairs,
            static_cast<double>(c.ground) / pairs, c.groundMost, c.cornered, c.floorUs / pairs, c.sweepUs / pairs,
            c.exitUs / pairs, c.standUs / pairs);
    }
    for (std::size_t k = 0; k < counts.size(); ++k)
    {
        Count const& c = counts[k];
        auto const share = [](long part, long whole)
        { return 100.0 * static_cast<double>(part) / static_cast<double>(std::max(1L, whole)); };
        std::printf(
            "%-8s as to any point and close: ways with corners left %.2f, %.2f %%; exits whose end is in sight %.1f, "
            "%.1f %%; stands whose end is blind %.1f, %.1f %%\n",
            KIND_WORDS[k], share(c.stuck[0], c.cornered), share(c.stuck[1], c.cornered), share(c.seen[0], c.exits),
            share(c.seen[1], c.exits), share(c.blind[0], c.stands), share(c.blind[1], c.stands));
    }
    std::printf("times in microseconds a call; exit and stand include the drawn floor's own rays and ground\n");

    int missed = 0;
    int const few = std::max(100, seeds / 5);
    missed += !Caught(FC::Mutant::ThroughShut, 1, "ThroughShut", few);
    missed += !Caught(FC::Mutant::TrustsSweep, 13, "TrustsSweep", few);
    missed += !Caught(FC::Mutant::WayUnseen, 13, "WayUnseen", few);
    missed += !Caught(FC::Mutant::SweepsNearFirst, 14, "SweepsNearFirst", few);
    missed += !Caught(FC::Mutant::SweepsWhole, 14, "SweepsWhole", 0);
    missed += !Caught(FC::Mutant::SweepsInCast, 14, "SweepsInCast", 0);
    missed += !Caught(FC::Mutant::RaysUnbounded, 16, "RaysUnbounded", few);
    missed += !Caught(FC::Mutant::ShutByChaser, 19, "ShutByChaser", 0);
    missed += !Caught(FC::Mutant::ForgetsPace, 19, "ForgetsPace", 0);
    missed += !Caught(FC::Mutant::CornerRadiusWide, 20, "CornerRadiusWide", few);
    missed += !Caught(FC::Mutant::CutsCorners, 0, "CutsCorners", 0);
    missed += !Caught(FC::Mutant::ForgetsHealer, HEALER, "ForgetsHealer", 0);
    missed += !Caught(FC::Mutant::AsksBeside, HEALER, "AsksBeside", 0);
    missed += !Caught(FC::Mutant::ForgetsDiscs, 0, "ForgetsDiscs", 0);
    missed += !Caught(FC::Mutant::SearchesNear, FAR, "SearchesNear", 0);
    missed += !Caught(FC::Mutant::FloorAtOnce, FAR, "FloorAtOnce", 0);
    missed += !Caught(FC::Mutant::RingsOverlap, FAR, "RingsOverlap", 0);
    missed += !Caught(FC::Mutant::WayOutOfReach, FAR, "WayOutOfReach", 0);
    missed += !Caught(FC::Mutant::HidesNear, HIDDEN, "HidesNear", 0);
    missed += !Caught(FC::Mutant::AsksHealers, HIDDEN, "AsksHealers", 0);
    missed += !Caught(FC::Mutant::GuessesHealer, HIDDEN, "GuessesHealer", 0);
    missed += !Caught(FC::Mutant::HoldsInShut, HIDDEN, "HoldsInShut", 0);
    missed += !Caught(FC::Mutant::HoldsHalfSeen, HIDDEN, "HoldsHalfSeen", 0);
    missed += !Caught(FC::Mutant::ForgetsSides, WIDE, "ForgetsSides", 0);
    missed += !Caught(FC::Mutant::ForgetsAnswers, WIDE, "ForgetsAnswers", 0);
    missed += !Caught(FC::Mutant::SolvesAtOnce, 16, "SolvesAtOnce", 0);
    missed += !Caught(FC::Mutant::TrustsOldRays, WIDE, "TrustsOldRays", 0);
    missed += !Caught(FC::Mutant::ForgetsThreats, OFF, "ForgetsThreats", 0);
    missed += !Caught(FC::Mutant::FearsMelee, OFF, "FearsMelee", 0);
    missed += !Caught(FC::Mutant::ReadsSweep, OFF, "ReadsSweep", 0);
    missed += !Caught(FC::Mutant::GivesUpAtFirst, 0, "GivesUpAtFirst", 0);
    missed += !Caught(FC::Mutant::TowardBlind, OUT, "TowardBlind", 0);
    missed += !Caught(FC::Mutant::TowardFar, OUT, "TowardFar", 0);
    missed += !Caught(FC::Mutant::TowardLeavesMate, OUT, "TowardLeavesMate", 0);
    missed += !Caught(FC::Mutant::TowardForgets, OUT, "TowardForgets", 0);
    tally.Check(0, missed == 0, "every mutant is caught");
    std::printf("fight-cover: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
