/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_FIGHTCIRCLERULES_H
#define _PLAYERBOT_FIGHTCIRCLERULES_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "FightCoverRules.h"
#include "FightPlaceRules.h"
#include "SteeringRules.h"

// Circling (positioning INTERFACE.md section 1.18, VP21): round an obstacle, away from an enemy melee player that is as
// fast as the bot. Game-free, std only; two parts:
// - the obstacles of a map: the edges of its floor (Wall) are chained to closed lines (Trace), and a line round a hole
//   of the right size becomes a Ring, the line the bot walks on. FightCircles reads the edges from the live mesh once a
//   map;
// - one bot's walk: where the chaser is as far as the bot knows (Follow: the place last seen, moved on along the ring
//   while it is out of sight), which way is away from it, and how long a cast may last (Away).
// The stance itself, its begin and its ends are FightStandRules'. Proven by tests/fight-circle-selftest.cpp.
namespace FightCircleRules
{
using FightCoverRules::Cell;
using SteeringRules::Point;

// The obstacles (measurements/2026-12-23-circling.md)
constexpr float ROUND_LEAST = 15.0f;  // yards round it, on the mesh's edge: smaller ones hide nothing ...
constexpr float ROUND_MOST = 38.0f;   // ... and round larger ones the lines are too ragged, the bot is caught
constexpr float RING_YARDS = 0.5f;    // the ring lies this far off the mesh's edge, about 1 yd off the wall
constexpr float RING_STEP = 0.5f;     // its points lie this far apart
constexpr float LINE_STEP = 0.25f;    // the edge is cut in pieces this long for the ring's outward side
constexpr int LINE_SMOOTH = 3;        // ... which is the mean of so many pieces before and after
constexpr float JOIN_YARDS = 0.6f;    // at a tile's border the corners of two tiles lie a little apart
constexpr std::size_t WALLS_MAX = 8192;
constexpr std::size_t HIDE_PAIRS = 16;               // opposite points asked for their sight of each other ...
constexpr std::size_t HIDES_LEAST = HIDE_PAIRS / 2;  // ... and so many must not have it
// The walk
constexpr float AHEAD_YARDS = 8.0f;
constexpr float ENTRY_RADIUS = 0.3f;
constexpr float TURN_YARDS = 2.0f;          // the chaser comes from the front: so much nearer than from behind
constexpr float WALL_INSIDE_YARDS = 0.5f;   // the wall lies this far inside the mesh's edge
constexpr float NEAR_RING_YARDS = 3.0f;     // a chaser this near the ring shows by its way which side it goes
constexpr float MOVED_LEAST_YARDS = 0.3f;   // ... if it moved so far between two looks
constexpr std::uint32_t LOOK_GAP_MS = 600;  // ... that lie no farther apart than this
// A cast ends this long before the chaser can strike: with 300 the bot is caught soon after most of them
constexpr std::uint32_t CAST_SPARE_MS = 600;

#ifdef FIGHT_CIRCLE_RULES_MUTANTS
// The selftest's wrong rules; none of it exists outside its build
enum class Mutant : std::uint8_t
{
    None,
    TakesOuter,      // the floor's own border is an obstacle too
    TakesAnySize,    // ... and a hole of any size
    GoesToChaser,    // the walk leads to the chaser, not away from it
    NeverTurns,      // the direction is kept though the chaser comes from the front
    ReadsHidden,     // the chaser's place is read though it is out of sight
    GuessStands,     // a chaser out of sight is thought to stand where it was last seen
    CastsUnderBlade  // a cast may last longer than the chaser needs to the bot
};
inline Mutant mutant = Mutant::None;
inline bool Wrong(Mutant which) { return mutant == which; }
#define CIRCLE_WRONG(which) Wrong(Mutant::which)
#else
#define CIRCLE_WRONG(which) false
#endif

// ---- The obstacles ----

// An edge of the floor with no floor beyond it; the floor lies to the left of the way from a to b
struct Wall
{
    Cell a;
    Cell b;
};

struct Ring
{
    std::vector<Cell> at;      // anticlockwise or clockwise, as the floor's edge ran
    std::vector<float> along;  // yards from the first point
    float round = 0.0f;        // of this line
    float edge = 0.0f;         // of the mesh's edge
    Point middle;
    float sight = 0.0f;  // two that stand nearer to each other than this, along the ring, see each other

    std::size_t Nearest(Point p) const
    {
        std::size_t best = 0;
        float least = FightCoverRules::NO_WAY;
        for (std::size_t i = 0; i < at.size(); ++i)
        {
            float const x = at[i].x - p.x;
            float const y = at[i].y - p.y;
            if (float const square = x * x + y * y; square < least)
            {
                least = square;
                best = i;
            }
        }
        return best;
    }

    // A length along the ring, in [0, round)
    float Wrap(float yards) const
    {
        float const left = std::fmod(yards, round);
        return left < 0.0f ? left + round : left;
    }

    Cell On(float yards) const
    {
        std::size_t const i =
            static_cast<std::size_t>(std::lower_bound(along.begin(), along.end(), Wrap(yards)) - along.begin());
        return at[i % at.size()];
    }
};

inline float Yards(Point a, Point b) { return SteeringRules::Length(SteeringRules::Sub(a, b)); }

// The ring round the closed line `line`; empty: it is no hole in the floor, or not of the right size
inline Ring RingOf(std::vector<Cell> const& line)
{
    Ring ring;
    std::size_t const n = line.size();
    float area = 0.0f;
    for (std::size_t i = 0; i < n; ++i)
    {
        Cell const& a = line[i];
        Cell const& b = line[(i + 1) % n];
        area += (a.x - line[0].x) * (b.y - line[0].y) - (b.x - line[0].x) * (a.y - line[0].y);
        ring.edge += Yards(FightCoverRules::Flat(a), FightCoverRules::Flat(b));
        ring.middle.x += a.x / static_cast<float>(n);
        ring.middle.y += a.y / static_cast<float>(n);
    }
    bool const hole = area < 0.0f || CIRCLE_WRONG(TakesOuter);
    bool const fits = (ring.edge >= ROUND_LEAST && ring.edge <= ROUND_MOST) || CIRCLE_WRONG(TakesAnySize);
    if (n < 3 || !hole || !fits)
        return ring;
    std::vector<Cell> pieces;
    std::vector<Point> out;
    for (std::size_t i = 0; i < n; ++i)
    {
        Cell const& a = line[i];
        Cell const& b = line[(i + 1) % n];
        float const yards = std::max(0.001f, Yards(FightCoverRules::Flat(a), FightCoverRules::Flat(b)));
        int const parts = std::max(1, static_cast<int>(std::ceil(yards / LINE_STEP)));
        for (int k = 0; k < parts; ++k)
        {
            float const t = static_cast<float>(k) / static_cast<float>(parts);
            pieces.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t});
            out.push_back({(a.y - b.y) / yards, (b.x - a.x) / yards});
        }
    }
    int const count = static_cast<int>(pieces.size());
    for (int i = 0; i < count; ++i)
    {
        Point sum;
        for (int k = -LINE_SMOOTH; k <= LINE_SMOOTH; ++k)
            sum = SteeringRules::Add(sum, out[static_cast<std::size_t>((i + k + count) % count)]);
        float const length = std::max(0.001f, SteeringRules::Length(sum));
        Cell at = pieces[static_cast<std::size_t>(i)];
        at.x += sum.x / length * RING_YARDS;
        at.y += sum.y / length * RING_YARDS;
        if (ring.at.empty() || Yards(FightCoverRules::Flat(ring.at.back()), FightCoverRules::Flat(at)) >= RING_STEP)
            ring.at.push_back(at);
    }
    for (std::size_t i = 0; i < ring.at.size(); ++i)
    {
        ring.along.push_back(ring.round);
        ring.round +=
            Yards(FightCoverRules::Flat(ring.at[i]), FightCoverRules::Flat(ring.at[(i + 1) % ring.at.size()]));
    }
    float const wall = std::max(0.5f, ring.edge / SteeringRules::TWO_PI - WALL_INSIDE_YARDS);
    float const walk = ring.round / SteeringRules::TWO_PI;
    ring.sight = 2.0f * std::acos(std::min(1.0f, wall / walk)) * walk;
    return ring;
}

// The chaining of a map's walls, in steps
struct Search
{
    std::vector<Wall> walls;
    std::vector<std::uint8_t> used;
    std::vector<Cell> line;
    std::size_t first = 0;
    std::size_t at = 0;
    bool tracing = false;
    std::vector<Ring> rings;
};

// `links` steps from one wall to the next, each a look at every wall; true: all lines are closed or given up
inline bool Trace(Search& search, std::size_t links)
{
    std::size_t const count = search.walls.size();
    search.used.resize(count, 0);
    for (; links; --links)
    {
        if (!search.tracing)
        {
            while (search.first < count && search.used[search.first])
                ++search.first;
            if (search.first == count)
                return true;
            search.tracing = true;
            search.at = search.first;
            search.line.clear();
        }
        search.used[search.at] = 1;
        search.line.push_back(search.walls[search.at].a);
        std::size_t next = count;
        float least = JOIN_YARDS;
        for (std::size_t i = 0; i < count; ++i)
        {
            if (search.used[i] && i != search.first)
                continue;
            if (float const gap = FightCoverRules::Apart(search.walls[search.at].b, search.walls[i].a); gap < least)
            {
                least = gap;
                next = i;
            }
        }
        if (next != count && next != search.first)
        {
            search.at = next;
            continue;
        }
        search.tracing = false;
        if (next == search.first)
            if (Ring ring = RingOf(search.line); !ring.at.empty())
                search.rings.push_back(std::move(ring));
    }
    return false;
}

// ---- One bot's walk ----

// The enemy melee player that is after the bot, as the bot perceives it; id 0: none
struct Chaser
{
    std::uint64_t id = 0;
    bool looked = true;  // a ray asked for it in this step; without one it may be in sight though inSight is false
    bool inSight = false;
    Point at;             // read only while inSight
    float yards = 0.0f;   // from the bot, the same
    float speed = 0.0f;   // yards a second, 0: it cannot move
    float reach = 0.0f;   // of its strike
    bool after = false;   // it has the bot selected
    bool slowed = false;  // slower than the bot
    bool faster = false;
    bool alone = true;  // no other enemy melee player near is after the bot
};

// Where the bot thinks the chaser is, measured on a ring
struct Guess
{
    std::uint64_t id = 0;
    std::uint32_t seenMs = 0;  // last in sight; 0: never
    std::uint32_t atMs = 0;    // of the last Follow
    Point at;                  // the place last seen
    float along = 0.0f;
    float off = 0.0f;  // yards beside the ring
    float way = 1.0f;  // it goes up the ring (1) or down (-1)
};

// The chaser's two ways to the bot: up the ring, or down it
struct Ways
{
    float up = 0.0f;
    float down = 0.0f;

    float Least() const { return std::min(up, down); }
};

inline Ways WaysOf(Ring const& ring, Guess const& guess, float bot)
{
    return {guess.off + ring.Wrap(bot - guess.along), guess.off + ring.Wrap(guess.along - bot)};
}

// One step's look. In sight: its place. Else it goes on the way it went, at its speed, up to where the bot would see
// it. `bot`: the bot's own place along the ring
inline void Follow(Ring const& ring, Guess& guess, Chaser const& chaser, float bot, std::uint32_t nowMs)
{
    if (guess.id != chaser.id)
        guess = Guess{};
    std::uint32_t const since = guess.atMs ? nowMs - guess.atMs : 0;
    guess.id = chaser.id;
    guess.atMs = nowMs;
    if (chaser.inSight || CIRCLE_WRONG(ReadsHidden))
    {
        std::size_t const nearest = ring.Nearest(chaser.at);
        guess.along = ring.along[nearest];
        guess.off = Yards(chaser.at, FightCoverRules::Flat(ring.at[nearest]));
        Ways const ways = WaysOf(ring, guess, bot);
        guess.way = ways.up <= ways.down ? 1.0f : -1.0f;
        Point const went = SteeringRules::Sub(chaser.at, guess.at);
        float const length = SteeringRules::Length(went);
        if (guess.seenMs && nowMs - guess.seenMs <= LOOK_GAP_MS && guess.off <= NEAR_RING_YARDS &&
            length >= MOVED_LEAST_YARDS)
        {
            Cell const& next = ring.at[(nearest + 1) % ring.at.size()];
            Point const up = SteeringRules::Sub(FightCoverRules::Flat(next), FightCoverRules::Flat(ring.at[nearest]));
            float const share =
                (went.x * up.x + went.y * up.y) / (length * std::max(0.001f, SteeringRules::Length(up)));
            if (std::fabs(share) >= 0.5f)
                guess.way = share > 0.0f ? 1.0f : -1.0f;
        }
        guess.at = chaser.at;
        guess.seenMs = nowMs ? nowMs : 1;
        return;
    }
    if (!guess.seenMs || CIRCLE_WRONG(GuessStands))
        return;
    float travel = chaser.speed * static_cast<float>(since) / 1000.0f;
    float const beside = std::min(guess.off, travel);
    guess.off -= beside;
    travel -= beside;
    float const gap = guess.way > 0.0f ? ring.Wrap(bot - guess.along) : ring.Wrap(guess.along - bot);
    guess.along = ring.Wrap(guess.along + guess.way * std::clamp(gap - ring.sight, 0.0f, travel));
}

struct Walk
{
    Point to;                  // where the bot goes now
    float turn = 1.0f;         // up the ring or down
    float lead = 0.0f;         // the chaser's shorter way to the bot
    float yards = 0.0f;        // along the ring to `to`
    std::uint32_t castMs = 0;  // a cast no longer than this ends before the chaser can strike
};

// The walk away from the chaser, as far as the point opposite it. `turn`: the direction so far, 0: none yet
inline Walk Away(Ring const& ring, Guess const& guess, Chaser const& chaser, float bot, float turn)
{
    Walk walk;
    Ways const ways = WaysOf(ring, guess, bot);
    walk.lead = ways.Least();
    float const away = ways.up <= ways.down ? 1.0f : -1.0f;
    if (turn == 0.0f)
        turn = away;
    float behind = turn > 0.0f ? ways.up : ways.down;
    float front = turn > 0.0f ? ways.down : ways.up;
    if (front + TURN_YARDS < behind && !CIRCLE_WRONG(NeverTurns))
    {
        turn = -turn;
        std::swap(behind, front);
    }
    walk.turn = CIRCLE_WRONG(GoesToChaser) ? -turn : turn;
    walk.yards = std::clamp((front - behind) / 2.0f, 0.0f, AHEAD_YARDS);
    walk.to = FightCoverRules::Flat(ring.On(bot + walk.turn * walk.yards));
    float const free = (walk.lead - chaser.reach) / std::max(0.1f, chaser.speed) * 1000.0f;
    walk.castMs = static_cast<std::uint32_t>(std::max(0.0f, free - static_cast<float>(CAST_SPARE_MS)));
    if (CIRCLE_WRONG(CastsUnderBlade))
        walk.castMs = 10000;
    return walk;
}
}  // namespace FightCircleRules

#undef CIRCLE_WRONG

#endif
