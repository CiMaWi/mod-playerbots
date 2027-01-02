/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The way round (src/Ai/Steering/WayRoundRules.h; awareness-supervised INTERFACE.md §1): the invariants W1 to W10 over
// made-up worlds of circles, walls, holes in the floor and creatures on paths, one wrong rule for each, and the time
// of one question; W11: a player's wide circle (§9). With a seed as its argument it checks the worlds of that seed
// alone, without the wrong rules.

#define WAY_ROUND_RULES_MUTANTS

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <queue>
#include <random>
#include <set>
#include <utility>
#include <vector>

#include "WayRoundRules.h"

namespace
{
std::size_t allocations = 0;
}

void* operator new(std::size_t size)
{
    ++allocations;
    if (void* memory = std::malloc(size ? size : 1))
        return memory;
    throw std::bad_alloc();
}

void operator delete(void* memory) noexcept { std::free(memory); }

void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

namespace
{
using namespace WayRoundRules;

std::uint32_t seed = 20261223;  // the first argument replaces it
constexpr int WORLDS = 400;
constexpr int INVARIANTS = 11;
constexpr float SPEED = 7.0f;
constexpr float SURE_YARDS = 45.0f;  // a circle this near at the start stays in sight on a short walk
constexpr float ASK_YARDS = SPEED * static_cast<float>(ASK_MS) / 1000.0f;

struct Tally
{
    std::array<long, INVARIANTS + 1> passed{};
    std::array<long, INVARIANTS + 1> failed{};
};

Tally tally;
bool quiet = false;
int world = 0;

void Check(int invariant, bool ok, char const* what, float a = 0.0f, float b = 0.0f)
{
    ++(ok ? tally.passed : tally.failed)[invariant];
    if (!ok && !quiet && tally.failed[invariant] <= 5)
        std::printf("FAILED W%d world %d: %s (%.2f, %.2f)\n", invariant, world, what, a, b);
}

struct Wall
{
    Spot a;
    Spot b;
};

float Cross(Spot const& a, Spot const& b, Spot const& c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

struct World
{
    std::vector<Circle> circles;
    std::vector<Wall> walls;
    std::vector<Circle> holes;  // discs without floor
    std::vector<Spot> route;
    Spot goal;
    bool final = true;
    float (*height)(Spot const& spot) = nullptr;  // the floor's, null: flat
    bool (*water)(Spot const& spot) = nullptr;    // where one swims, null: nowhere

    // How far the line from a to b goes before a wall or a hole
    float Reach(Spot const& a, Spot const& b) const
    {
        float const length = Yards(a, b);
        float reach = length;
        for (Wall const& wall : walls)
        {
            float const p = Cross(wall.a, wall.b, a);
            float const q = Cross(wall.a, wall.b, b);
            if ((p > 0.0f) != (q > 0.0f) && (Cross(a, b, wall.a) > 0.0f) != (Cross(a, b, wall.b) > 0.0f))
                reach = std::min(reach, length * p / (p - q));
        }
        for (Circle const& hole : holes)
            for (float s = 0.0f; s < reach; s += 0.25f)
                if (Yards(Between(a, b, length > 0.0f ? s / length : 0.0f), hole.at) < hole.radius)
                    reach = s;
        return reach;
    }

    bool Floored(Spot const& spot) const
    {
        return std::none_of(holes.begin(), holes.end(),
                            [&](Circle const& hole) { return Yards(spot, hole.at) < hole.radius; });
    }
};

struct Piece
{
    Spot from;
    Spot to;
};

// A bot in a world: what the caller keeps
struct Walker
{
    World const& w;
    Spot bot;
    float speed = SPEED;
    bool dry = false;           // the walk keeps out of the water
    std::uint32_t players = 0;  // bit i: circle i is a player's
    std::vector<Spot> route;
    std::unique_ptr<Floor> floor = std::make_unique<Floor>();
    std::unique_ptr<Scratch> scratch = std::make_unique<Scratch>();
    Walk walk;
    std::vector<Piece> passed;  // since the walk began: the floor keeps the answers when it is read anew
    std::vector<Piece> fell;    // asked and short, since the walk began
    long asked = 0;
    double us = 0.0;
    std::size_t allocated = 0;
    bool floored = false;
    std::set<std::uint64_t> known;  // the circles in sight at a question so far
    bool learned = false;           // the last question met a circle or ground it did not know before

    explicit Walker(World const& made) : w(made), bot(made.route.front()), route(made.route)
    {
        passed.reserve(4096);
        fell.reserve(1024);
    }

    void Ground()
    {
        if (floored && Yards(floor->middle, bot) <= FLOOR_MOVE_YARDS)
            return;
        floored = learned = true;
        std::vector<FloorPoint> points;
        int const i = Floor::Index(bot.x);
        int const j = Floor::Index(bot.y);
        for (int a = -FLOOR_HALF; a <= FLOOR_HALF; ++a)
            for (int b = -FLOOR_HALF; b <= FLOOR_HALF; ++b)
            {
                Spot at{static_cast<float>(i + a) * FLOOR_STEP_YARDS, static_cast<float>(j + b) * FLOOR_STEP_YARDS,
                        0.0f};
                at.z = w.height ? w.height(at) : 0.0f;
                if (Yards(at, bot) <= FLOOR_RADIUS_YARDS && w.Floored(at))
                    points.push_back({at, 1});
            }
        floor->Build(bot, points.data(), points.size());
    }

    Input In() const
    {
        Input in;
        in.bot = bot;
        in.speed = speed;
        in.goal = w.goal;
        in.route = route.data();
        in.routeCount = route.size();
        in.final = w.final;
        in.circles = w.circles.data();
        in.circleCount = w.circles.size();
        in.players = players;
        return in;
    }

    Answer Ask()
    {
        learned = false;
        Ground();
        asked = 0;
        auto const ground = [this](Spot const& a, Spot const& b)
        {
            ++asked;
            float reach = w.Reach(a, b);
            if (w.water)
            {
                float const length = Yards(a, b);
                Spot const end = Between(a, b, length > 0.0f ? reach / length : 0.0f);
                reach = DryReach(a, end, reach, dry, w.water);
            }
            if (reach + REACH_SLACK_YARDS >= Yards(a, b))
                passed.push_back({a, b});
            else
            {
                learned = true;
                if (fell.size() < fell.capacity())
                    fell.push_back({a, b});
            }
            return reach;
        };
        Input const in = In();
        for (Circle const& circle : w.circles)
            if (InSight(in, circle))
                learned = known.insert(circle.id).second || learned;
        // Room before the count of the rule's own allocations starts
        if (passed.capacity() - passed.size() < QUESTIONS_MAX)
            passed.reserve(2 * passed.capacity());
        std::size_t const before = allocations;
        keptShort = false;
        auto const start = std::chrono::steady_clock::now();
        Answer const answer = WayRoundRules::Ask(in, *floor, walk, *scratch, ground);
        us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        allocated = allocations - before;
        learned = learned || keptShort;
        return answer;
    }

    // Walks `yards` along the way; the route's rest starts at the bot again. Returns what it walked
    float Go(Way const& way, float yards)
    {
        float walked = 0.0f;
        for (std::size_t i = 0; i + 1 < way.count && walked < yards; ++i)
        {
            float const length = Yards(way.points[i], way.points[i + 1]);
            float const step = std::min(length, yards - walked);
            bot = length > 0.0f ? Between(way.points[i], way.points[i + 1], step / length) : way.points[i + 1];
            walked += step;
        }
        float best = NO_WAY;
        std::size_t next = 1;
        Spot nearest = w.route.back();
        for (std::size_t i = 0; i + 1 < w.route.size(); ++i)
        {
            Spot const at = Between(w.route[i], w.route[i + 1], ShareNearest(w.route[i], w.route[i + 1], bot));
            if (float const off = Yards(at, bot); off < best)
            {
                best = off;
                nearest = at;
                next = i + 1;
            }
        }
        route.assign(1, bot);
        if (best > 0.1f)
            route.push_back(nearest);
        route.insert(route.end(), w.route.begin() + static_cast<std::ptrdiff_t>(next), w.route.end());
        return walked;
    }
};

struct Dice
{
    std::mt19937 engine;

    float In(float low, float high) { return low + (high - low) * static_cast<float>(engine() % 100001) / 100000.0f; }
    int Of(int n) { return static_cast<int>(engine() % static_cast<unsigned>(n)); }
};

struct Kind
{
    float nearest = 35.0f;  // the walk's end
    float farthest = 55.0f;
    int circles = 7;
    int walls = 0;
    int holes = 0;
    bool moving = false;
    bool fights = false;
    bool inside = false;  // the bot starts in a circle
};

World Make(Dice& dice, Kind const& kind)
{
    World w;
    Spot const bot{dice.In(-200.0f, 200.0f), dice.In(-200.0f, 200.0f), 0.0f};
    float const angle = dice.In(0.0f, 6.283f);
    float const length = dice.In(kind.nearest, kind.farthest);
    auto const at = [&](float ahead, float aside)
    {
        return Spot{bot.x + std::cos(angle) * ahead - std::sin(angle) * aside,
                    bot.y + std::sin(angle) * ahead + std::cos(angle) * aside, 0.0f};
    };
    w.goal = at(length, 0.0f);
    w.route = {bot, at(length * 0.35f, dice.In(-6.0f, 6.0f)), at(length * 0.7f, dice.In(-6.0f, 6.0f)), w.goal};
    int const circles = 1 + dice.Of(kind.circles);
    for (int tries = 0; static_cast<int>(w.circles.size()) < circles && tries < 200; ++tries)
    {
        Circle circle;
        circle.id = w.circles.size() + 1;
        circle.at = at(dice.In(-15.0f, length + 15.0f), dice.In(-35.0f, 35.0f));
        circle.radius = dice.In(6.0f, 18.0f);
        bool const first = kind.inside && w.circles.empty();
        if (first)
            circle.at = at(dice.In(-8.0f, 8.0f), dice.In(-8.0f, 8.0f));
        if (first ? Yards(circle.at, bot) > circle.radius - 1.0f : Yards(circle.at, bot) < circle.radius + 2.0f)
            continue;
        if (Yards(circle.at, w.goal) < circle.radius + 4.0f)
            continue;
        if (kind.fights && dice.Of(3) == 0)
        {
            circle.entry = Entry::Fight;
            circle.fightSeconds = dice.In(4.0f, 15.0f);
        }
        if (kind.moving && dice.Of(2) == 0)
        {
            Spot from = circle.at;
            float seconds = 0.0f;
            circle.aheadCount = AHEAD_MAX;
            for (std::size_t i = 0; i < AHEAD_MAX; ++i)
            {
                float const turn = dice.In(0.0f, 6.283f);
                float const yards = dice.In(5.0f, 12.0f);
                circle.ahead[i] = {from.x + std::cos(turn) * yards, from.y + std::sin(turn) * yards, 0.0f};
                seconds += yards / 2.5f;
                circle.aheadSeconds[i] = seconds;
                from = circle.ahead[i];
            }
        }
        w.circles.push_back(circle);
    }
    // The route is a way over the mesh: no wall and no hole on it
    int const walls = kind.walls ? 1 + dice.Of(kind.walls) : 0;
    for (int tries = 0; static_cast<int>(w.walls.size()) < walls && tries < 200; ++tries)
    {
        Spot const a = at(dice.In(-5.0f, length), dice.In(-30.0f, 30.0f));
        float const turn = dice.In(0.0f, 6.283f);
        float const yards = dice.In(5.0f, 30.0f);
        World one;
        one.walls.push_back({a, {a.x + std::cos(turn) * yards, a.y + std::sin(turn) * yards, 0.0f}});
        bool clear = true;
        for (std::size_t i = 0; i + 1 < w.route.size(); ++i)
            clear = clear && one.Reach(w.route[i], w.route[i + 1]) >= Yards(w.route[i], w.route[i + 1]);
        if (clear)
            w.walls.push_back(one.walls[0]);
    }
    int const holes = kind.holes ? dice.Of(kind.holes + 1) : 0;
    for (int tries = 0; static_cast<int>(w.holes.size()) < holes && tries < 200; ++tries)
    {
        World one;
        one.holes.push_back({});
        one.holes[0].at = at(dice.In(0.0f, length), dice.In(-35.0f, 35.0f));
        one.holes[0].radius = dice.In(4.0f, 12.0f);
        bool clear = true;
        for (std::size_t i = 0; i + 1 < w.route.size(); ++i)
            clear = clear && one.Reach(w.route[i], w.route[i + 1]) >= Yards(w.route[i], w.route[i + 1]);
        if (clear)
            w.holes.push_back(one.holes[0]);
    }
    return w;
}

// The test's own reading of a path, not PlaceAt, so that a mutant of the rule cannot pass it
Spot CreatureAt(Circle const& circle, float seconds)
{
    Spot at = circle.at;
    float since = 0.0f;
    for (std::size_t i = 0; i < circle.aheadCount; ++i)
    {
        if (seconds <= circle.aheadSeconds[i])
            return Between(at, circle.ahead[i], (seconds - since) / (circle.aheadSeconds[i] - since));
        at = circle.ahead[i];
        since = circle.aheadSeconds[i];
    }
    return at;
}

// W1 over one way: the yards inside shut circles that were ever in sight, and whether it enters one it was outside of
void CheckOutside(Walker const& walker, Answer const& answer, bool inside)
{
    World const& w = walker.w;
    constexpr float SLACK = 0.1f;
    float walked = 0.0f;
    float in = 0.0f;
    float exit = 0.0f;
    std::array<bool, CIRCLES_MAX> left{};
    float worst = 0.0f;
    for (std::size_t c = 0; c < w.circles.size(); ++c)
    {
        float const depth = w.circles[c].radius - Yards(w.circles[c].at, answer.way.points[0]);
        left[c] = depth <= 0.0f;
        if (w.circles[c].entry == Entry::Shut)
            exit = std::max(exit, depth);
    }
    for (std::size_t i = 0; i + 1 < answer.way.count; ++i)
    {
        float const length = Yards(answer.way.points[i], answer.way.points[i + 1]);
        for (float s = 0.0f; s < length; s += 1.0f)
        {
            Spot const spot = Between(answer.way.points[i], answer.way.points[i + 1], s / length);
            bool any = false;
            for (std::size_t c = 0; c < w.circles.size(); ++c)
            {
                if (w.circles[c].entry != Entry::Shut || !walker.known.contains(w.circles[c].id))
                    continue;
                float const edge =
                    Yards(CreatureAt(w.circles[c], (walked + s) / walker.speed), spot) - w.circles[c].radius;
                if (edge >= 0.0f)
                    left[c] = true;
                else if (left[c])
                    worst = std::min(worst, edge);
                else
                    any = true;
            }
            in += any ? 1.0f : 0.0f;
        }
        walked += length;
    }
    Check(1, worst > -SLACK, "a way enters a shut circle", worst);
    // The lattice turns by eighths and a second circle may lie on the straight way out
    if (inside && w.circles.size() == 1)
        Check(1, in <= exit * 1.2f + 2.0f, "a bot inside a circle does not leave it the shortest way", in, exit);
}

// W9: no way enters a second fight's circle while it is in a first one's; one marked as a pair does so from the first
// alone, whose creature stands outside the second's circle
void CheckOneFight(Walker const& walker, Answer const& answer)
{
    World const& w = walker.w;
    constexpr float SLACK = 0.5f;  // the rule looks at each yard: it may miss two circles that share less of the way
    std::uint32_t before = 0xFFFFFFFFu;
    float walked = 0.0f;
    bool two = false;
    for (std::size_t i = 0; i + 1 < answer.way.count; ++i)
    {
        float const length = Yards(answer.way.points[i], answer.way.points[i + 1]);
        for (float s = 0.0f; s < length; s += 0.25f)
        {
            Spot const spot = Between(answer.way.points[i], answer.way.points[i + 1], s / length);
            std::uint32_t in = 0;
            for (std::size_t c = 0; c < w.circles.size(); ++c)
                if (w.circles[c].entry == Entry::Fight && walker.known.contains(w.circles[c].id) &&
                    Yards(CreatureAt(w.circles[c], (walked + s) / walker.speed), spot) < w.circles[c].radius - SLACK)
                    in |= 1u << c;
            std::uint32_t const next = in & ~before;
            two = two || ((in & (in - 1)) && next);
            before = in;
        }
        walked += length;
    }
    Check(9, !two, "a way enters a second fight in the first", walked);
}

void CheckGround(Walker const& walker, Answer const& answer)
{
    bool asked = Yards(answer.aim, answer.way.points[0]) == 0.0f;
    for (Piece const& piece : walker.passed)
    {
        float const length = Yards(piece.from, piece.to);
        asked = asked || (Yards(piece.from, answer.way.points[0]) < 0.01f &&
                          Yards(Between(piece.from, piece.to, ShareNearest(piece.from, piece.to, answer.aim)),
                                answer.aim) < 0.05f &&
                          length > 0.0f);
    }
    Check(2, asked, "the piece to the aim asked no ground");
    Check(2, walker.w.Reach(answer.way.points[0], answer.aim) + 0.05f >= Yards(answer.way.points[0], answer.aim),
          "a wall lies before the aim");
    // The walk skips a point within SAME_PLACE_YARDS of the bot
    std::size_t next = 1;
    while (next + 1 < answer.way.count && Yards(answer.way.points[next], answer.way.points[0]) < SAME_PLACE_YARDS)
        ++next;
    if (next > 1 && Yards(answer.way.points[next], answer.way.points[0]) <= DRAW_YARDS)
        Check(2,
              walker.w.Reach(answer.way.points[0], answer.way.points[next]) + 0.5f >=
                  Yards(answer.way.points[0], answer.way.points[next]),
              "a wall lies behind a point the bot stands at", Yards(answer.way.points[0], answer.way.points[next]));
}

bool Found(Answer const& answer) { return answer.result == Result::Clear || answer.result == Result::Round; }

void CheckBounds(Walker const& walker, Answer const& answer)
{
    Check(7, answer.searches <= SEARCHES_MAX, "too many searches", answer.searches);
    Check(7, answer.questions <= QUESTIONS_MAX && walker.asked <= static_cast<long>(QUESTIONS_MAX),
          "too many ground questions", static_cast<float>(walker.asked));
    Check(7, walker.allocated == 0, "a question allocates", static_cast<float>(walker.allocated));
    Check(7, answer.way.count <= WAY_MAX, "a way over its bound");
}

// W3: every point of the answer is a point of the route, in order
void CheckItself(Walker const& walker, Answer const& answer)
{
    bool same = answer.result == Result::Clear && answer.way.count == walker.route.size();
    for (std::size_t i = 0; same && i < walker.route.size(); ++i)
        same = Yards(answer.way.points[i], walker.route[i]) < 0.01f;
    Check(3, same, "a clear route is not its own answer", static_cast<float>(answer.way.count));
}

// W6: a search on a 1-yd grid from the bot to the walk's end, over cells outside every shut circle; no step leads into
// a fight's circle beside another's (W9)
bool ReferenceFinds(World const& w)
{
    constexpr int HALF = 61;
    constexpr int SIDE = 2 * HALF + 1;
    Spot const bot = w.route.front();
    std::vector<char> seen(SIDE * SIDE, 0);
    auto const spotOf = [&](int i, int j)
    { return Spot{bot.x + static_cast<float>(i - HALF), bot.y + static_cast<float>(j - HALF), 0.0f}; };
    auto const open = [&](Spot const& spot)
    {
        if (Yards(spot, bot) > 60.0f || !w.Floored(spot))
            return false;
        return std::none_of(w.circles.begin(), w.circles.end(), [&](Circle const& c)
                            { return c.entry == Entry::Shut && Yards(c.at, spot) < c.radius + CELL_MARGIN_YARDS; });
    };
    auto const fights = [&](Spot const& spot)
    {
        std::uint32_t in = 0;
        for (std::size_t c = 0; c < w.circles.size(); ++c)
            if (w.circles[c].entry == Entry::Fight &&
                Yards(w.circles[c].at, spot) < w.circles[c].radius + CELL_MARGIN_YARDS)
                in |= 1u << c;
        return in;
    };
    std::queue<std::pair<int, int>> queue;
    queue.push({HALF, HALF});
    seen[HALF * SIDE + HALF] = 1;
    while (!queue.empty())
    {
        auto const [i, j] = queue.front();
        queue.pop();
        Spot const at = spotOf(i, j);
        if (Yards(at, w.goal) <= 1.5f && w.Reach(at, w.goal) >= Yards(at, w.goal))
            return true;
        for (auto const& side : NEIGHBOURS)
        {
            int const a = i + side[0];
            int const b = j + side[1];
            if (a < 0 || b < 0 || a >= SIDE || b >= SIDE || seen[a * SIDE + b])
                continue;
            Spot const to = spotOf(a, b);
            if (!open(to) || w.Reach(at, to) < Yards(at, to))
                continue;
            if (std::uint32_t const in = fights(to); (in & (in - 1)) && (in & ~fights(at)))
                continue;
            seen[a * SIDE + b] = 1;
            queue.push({a, b});
        }
    }
    return false;
}

// The angle a way turns about a creature: its sign is the side
float Turned(Way const& way, Spot const& about)
{
    float turned = 0.0f;
    for (std::size_t i = 0; i + 1 < way.count; ++i)
    {
        Spot const& a = way.points[i];
        Spot const& b = way.points[i + 1];
        float const cross = Cross(about, a, b);
        float const dot = (a.x - about.x) * (b.x - about.x) + (a.y - about.y) * (b.y - about.y);
        turned += std::atan2(cross, dot);
    }
    return turned;
}

// What a way costs on the present circles, by the test's own sum over quarters of a yard
float CostOf(World const& w, Way const& way)
{
    float cost = 0.0f;
    for (std::size_t i = 0; i + 1 < way.count; ++i)
    {
        float const length = Yards(way.points[i], way.points[i + 1]);
        int const steps = std::max(1, static_cast<int>(length * 4.0f));
        for (int k = 0; k < steps; ++k)
        {
            Spot const spot =
                Between(way.points[i], way.points[i + 1], (static_cast<float>(k) + 0.5f) / static_cast<float>(steps));
            float edge = 10.0f;
            for (Circle const& c : w.circles)
                edge = std::min(edge, std::max(0.0f, Yards(c.at, spot) - c.radius));
            cost += (1.0f + 3.0f * (1.0f - edge / 10.0f)) * length / static_cast<float>(steps);
        }
    }
    return cost;
}

struct Seen
{
    long questions = 0;
    long none = 0;
    long bounds = 0;
    long missed = 0;  // none or bounds, and the reference finds a way
    long kept = 0;
    long searches = 0;
};

Seen seen;

void Note(Answer const& answer)
{
    ++seen.questions;
    seen.none += answer.result == Result::None;
    seen.bounds += answer.result == Result::Bounds;
    seen.kept += answer.kept;
    seen.searches += answer.searches;
}

void CheckAnswer(Walker const& walker, Answer const& answer, bool inside)
{
    Note(answer);
    CheckBounds(walker, answer);
    if (!Found(answer))
        return;
    CheckOutside(walker, answer, inside);
    CheckGround(walker, answer);
    CheckOneFight(walker, answer);
}

bool ClearInSight(Input const& in)
{
    std::uint32_t among = 0;
    for (std::size_t c = 0; c < in.circleCount; ++c)
        among |= InSight(in, in.circles[c]) ? 1u << c : 0u;
    return !Meets(in, MEET_YARDS, NO_WAY, among);
}

// One question in every kind of world
void Single(Dice& dice, int worlds)
{
    std::array<Kind, 7> kinds{};
    kinds[1].walls = 4;
    kinds[2].holes = 3;
    kinds[2].walls = 2;
    kinds[3].moving = true;
    kinds[4].fights = true;
    kinds[4].moving = true;
    kinds[4].nearest = 70.0f;
    kinds[4].farthest = 85.0f;
    kinds[5].inside = true;
    kinds[5].circles = 2;
    // With its own dice, so that the worlds after it stay the ones they were
    Dice own{std::mt19937(seed + 2)};
    kinds[6].fights = true;
    kinds[6].circles = 12;
    for (std::size_t k = 0; k < kinds.size(); ++k)
    {
        Seen const before = seen;
        long missed = 0;
        // W6 is a rate: it takes more worlds
        bool const compared = k < 3 || k == 6;
        int const most = compared ? worlds * 5 : worlds;
        for (world = 0; world < most; ++world)
        {
            World const w = Make(k == 6 ? own : dice, kinds[k]);
            Walker walker(w);
            Input const in = walker.In();
            bool const clear = ClearInSight(in);
            Answer const answer = walker.Ask();
            CheckAnswer(walker, answer, k == 5);
            if (clear)
                CheckItself(walker, answer);
            if (compared && !Found(answer))
                missed += ReferenceFinds(w);
        }
        if (compared)
            Check(6, missed * 50 <= most, "no way where a 1-yd grid finds one, in more than 2 of 100 worlds",
                  static_cast<float>(missed), static_cast<float>(most));
        if (!quiet)
            std::printf("worlds %zu: %ld questions, %ld none, %ld bounds, %ld missed, %ld searches\n", k,
                        seen.questions - before.questions, seen.none - before.none, seen.bounds - before.bounds, missed,
                        seen.searches - before.searches);
    }
}

// A clear route: the circles lie at its side
void ClearRoutes(Dice& dice, int worlds)
{
    for (world = 0; world < worlds; ++world)
    {
        World w = Make(dice, Kind{});
        Input in;
        in.route = w.route.data();
        in.routeCount = w.route.size();
        in.bot = w.route.front();
        std::erase_if(w.circles,
                      [&](Circle const& circle)
                      {
                          in.circles = &circle;
                          in.circleCount = 1;
                          return Meets(in, MEET_YARDS, NO_WAY);
                      });
        Walker walker(w);
        Answer const answer = walker.Ask();
        CheckItself(walker, answer);
        CheckAnswer(walker, answer, false);
    }
}

// The rest of a way from the bot on
Way RestOf(Way const& way, Spot const& bot)
{
    Way rest;
    rest.points[rest.count++] = bot;
    std::size_t from = 0;
    float best = NO_WAY;
    for (std::size_t i = 0; i + 1 < way.count; ++i)
    {
        Spot const& a = way.points[i];
        Spot const& b = way.points[i + 1];
        if (float const off = Yards(Between(a, b, ShareNearest(a, b, bot)), bot); off < best)
        {
            best = off;
            from = i + 1;
        }
    }
    for (std::size_t i = from; i < way.count; ++i)
        rest.points[rest.count++] = way.points[i];
    return rest;
}

bool Closed(World const& w, Way const& way)
{
    for (std::size_t i = 0; i + 1 < way.count; ++i)
        for (Circle const& c : w.circles)
            if (Yards(Between(way.points[i], way.points[i + 1], ShareNearest(way.points[i], way.points[i + 1], c.at)),
                      c.at) < c.radius)
                return true;
    return false;
}

bool ToRoute(Answer const& answer) { return Found(answer) && answer.way.joins < answer.way.count; }

// W5: the side changes only where the old way is closed or the new one costs less than the kept share of it, by the
// test's own sum
void CheckSide(Walker const& walker, Walk const& kept, Answer const& now, long& closed, long& cheaper)
{
    constexpr float SLACK = 1.01f;  // the rule sums a way in yards, the test in quarters of a yard
    World const& w = walker.w;
    Way const rest = RestOf(kept.way, walker.bot);
    bool const shut = Closed(w, rest);
    bool const less = !now.kept && CostOf(w, now.way) < walker.In().numbers.keptShare * SLACK * CostOf(w, rest);
    closed += shut;
    cheaper += !shut && less;
    for (std::size_t c = 0; c < w.circles.size(); ++c)
    {
        float const was = Turned(rest, w.circles[c].at);
        float const is = Turned(now.way, w.circles[c].at);
        bool const same = std::abs(was - is) < 3.0f;
        Check(5, same || shut || less, "the side changes", was, is);
    }
}

struct Trip
{
    char const* name = "";
    Kind kind;
    bool jitter = false;
    bool sure = false;    // every circle is in sight from the start
    bool strict = false;  // no walk comes back to a place; else about 1 of 100 (TooMany)
    bool finds = false;   // about 1 of 100 walks ends in none (TooMany)
};

// More than 1 of 100, and by more than chance explains (3 standard deviations)
bool TooMany(long count, int of)
{
    float const allowed = 0.01f * static_cast<float>(of);
    return static_cast<float>(count) > allowed + 3.0f * std::sqrt(allowed);
}

// W4: circles that stand still, walked to the end; W5: the same with each circle a little off at every question
void Walked(Dice& dice, int worlds, Trip const& trip)
{
    long turnedBack = 0;
    long arrived = 0;
    long none = 0;
    long compared = 0;
    long closed = 0;
    long cheaper = 0;
    for (world = 0; world < worlds; ++world)
    {
        World w = Make(dice, trip.kind);
        if (trip.sure)
            std::erase_if(w.circles,
                          [&](Circle const& c) { return Yards(c.at, w.route.front()) - c.radius >= SURE_YARDS; });
        std::vector<Circle> const still = w.circles;
        Walker walker(w);
        Answer before = walker.Ask();
        CheckAnswer(walker, before, false);
        std::vector<Spot> trail{walker.bot};
        bool back = false;
        for (int step = 0; step < 90 && Found(before) && Yards(walker.bot, w.goal) > 1.0f; ++step)
        {
            float const walked = walker.Go(before.way, ASK_YARDS);
            for (std::size_t i = 0; i + 3 < trail.size(); ++i)
                back = back || Yards(trail[i], walker.bot) < 7.0f;
            trail.push_back(walker.bot);
            if (trip.jitter)
                for (std::size_t c = 0; c < w.circles.size(); ++c)
                {
                    float const turn = dice.In(0.0f, 6.283f);
                    float const yards = dice.In(0.0f, 0.49f);
                    w.circles[c].at.x = still[c].at.x + std::cos(turn) * yards;
                    w.circles[c].at.y = still[c].at.y + std::sin(turn) * yards;
                }
            Walk const kept = walker.walk;
            Answer const now = walker.Ask();
            CheckAnswer(walker, now, false);
            if (Yards(walker.bot, w.goal) <= 1.0f)
                break;
            // A way that ends at the rim is a guess, its cost no measure; none after a way to the route is a fault
            if (!trip.jitter && !walker.learned && ToRoute(before) && (ToRoute(now) || !Found(now)))
            {
                ++compared;
                Check(4, ToRoute(now) && before.cost - now.cost >= 0.9f * walked - 0.05f,
                      "the cost left does not fall by what was walked", before.cost - now.cost, walked);
            }
            if (trip.jitter && kept.has && Found(now))
                CheckSide(walker, kept, now, closed, cheaper);
            before = now;
        }
        bool const there = Yards(walker.bot, w.goal) <= 1.0f;
        arrived += there;
        none += !there && before.result == Result::None;
        turnedBack += back || (!there && Found(before));
    }
    if (!trip.jitter)
        Check(4, trip.strict ? !turnedBack : !TooMany(turnedBack, worlds), "walks lead to and fro",
              static_cast<float>(turnedBack), static_cast<float>(worlds));
    if (trip.finds)
        Check(4, !TooMany(none, worlds), "more than 1 of 100 walks end in none", static_cast<float>(none),
              static_cast<float>(worlds));
    if (!quiet)
        std::printf(
            "walked %s: %ld of %d arrived, %ld none, %ld came back to a place, %ld costs compared, %ld old "
            "ways closed, %ld much dearer\n",
            trip.name, arrived, worlds, none, turnedBack, compared, closed, cheaper);
}

void Walks(Dice& dice, int worlds)
{
    Kind const near;
    Kind walled = near;
    walled.walls = 4;
    walled.holes = 3;
    Kind far;
    far.circles = 14;
    far.nearest = 120.0f;
    far.farthest = 200.0f;
    Kind farWalled = far;
    farWalled.walls = 8;
    farWalled.holes = 4;
    Walked(dice, worlds, {"near", near, false, true, true, false});
    Walked(dice, worlds, {"near, moving a little", near, true, true, false, false});
    Walked(dice, worlds, {"near, walls and holes", walled, false, false, false, false});
    Walked(dice, worlds, {"far", far, false, false, false, true});
    Walked(dice, worlds, {"far, walls and holes", farWalled, false, false, false, false});
}

// W4: the walk's end lies in a circle, or in a ring of circles without a gap. Each walk ends in none
void ShutEnds(Dice& dice, int worlds)
{
    constexpr float RING_YARDS = 22.0f;
    constexpr float RING_RADIUS = 13.0f;
    constexpr int RING = 8;
    constexpr float LONGEST = 3.0f;  // times the straight line to the end
    for (int k = 0; k < 4; ++k)
    {
        bool const ring = (k & 1) != 0;
        Kind kind;
        kind.circles = 10;
        kind.nearest = k < 2 ? 40.0f : 120.0f;
        kind.farthest = k < 2 ? 55.0f : 200.0f;
        float most = 0.0f;
        for (world = 0; world < worlds; ++world)
        {
            World w = Make(dice, kind);
            for (int i = 0; i < (ring ? RING : 1); ++i)
            {
                float const turn = 6.283f * static_cast<float>(i) / static_cast<float>(RING);
                Circle circle;
                circle.id = w.circles.size() + 1;
                circle.at = {w.goal.x + (ring ? RING_YARDS * std::cos(turn) : dice.In(-4.0f, 4.0f)),
                             w.goal.y + (ring ? RING_YARDS * std::sin(turn) : dice.In(-4.0f, 4.0f)), 0.0f};
                circle.radius = ring ? RING_RADIUS : dice.In(8.0f, 18.0f);
                w.circles.push_back(circle);
            }
            Walker walker(w);
            float const straight = Yards(walker.bot, w.goal);
            float walked = 0.0f;
            Answer answer = walker.Ask();
            CheckAnswer(walker, answer, false);
            while (Found(answer) && walked < LONGEST * straight)
            {
                walked += walker.Go(answer.way, ASK_YARDS);
                answer = walker.Ask();
                CheckAnswer(walker, answer, false);
            }
            most = std::max(most, walked / straight);
            Check(4, answer.result == Result::None, "an end shut on all sides does not end in none", walked, straight);
        }
        if (!quiet)
            std::printf("ends %s, %s: walked at most %.1f times the straight line\n", ring ? "ringed" : "in a circle",
                        k < 2 ? "near" : "far", most);
    }
}

// W8: a walk's end 1 to 3 yd outside a circle, free otherwise, is reached
void NearEnds(Dice& dice, int worlds)
{
    constexpr float LONGEST = 3.0f;  // times the straight line to the end
    constexpr float THERE_YARDS = 1.5f;
    Kind kind;
    kind.circles = 1;
    for (world = 0; world < worlds; ++world)
    {
        World w = Make(dice, kind);
        float const turn = dice.In(0.0f, 6.283f);
        Circle circle;
        circle.id = 1;
        circle.radius = dice.In(6.0f, 18.0f);
        float const yards = circle.radius + dice.In(1.05f, 2.95f);
        circle.at = {w.goal.x + std::cos(turn) * yards, w.goal.y + std::sin(turn) * yards, 0.0f};
        if (Yards(circle.at, w.route.front()) < circle.radius + 2.0f)
            continue;
        w.circles.assign(1, circle);
        Walker walker(w);
        float const straight = Yards(walker.bot, w.goal);
        float walked = 0.0f;
        bool none = false;
        while (!none && Yards(walker.bot, w.goal) > THERE_YARDS && walked < LONGEST * straight)
        {
            Answer const answer = walker.Ask();
            CheckAnswer(walker, answer, false);
            none = !Found(answer);
            if (!none)
                walked += walker.Go(answer.way, ASK_YARDS);
        }
        Check(8, !none && Yards(walker.bot, w.goal) <= THERE_YARDS, "an end just outside a circle is not reached",
              Yards(walker.bot, w.goal), Yards(w.goal, circle.at) - circle.radius);
    }
}

// The creatures that shut the route are named, one at its very end too
void NamedEnds()
{
    constexpr float RADIUS = 10.0f;
    World w;
    w.goal = {40.0f, 0.0f, 0.0f};
    w.route = {Spot{}, w.goal};
    Circle circle;
    circle.id = 1;
    circle.radius = RADIUS;
    circle.at = {w.goal.x + RADIUS - 0.5f, 0.0f, 0.0f};
    w.circles.assign(1, circle);
    Answer const answer = Walker(w).Ask();
    Check(4, answer.result == Result::None && answer.shuts == 1u, "a circle on the route's end is not named",
          static_cast<float>(answer.shuts));
}

// W1: a creature just past its height band on the lattice's heights is inside it on the ground; one far above is not
void HeightBands()
{
    constexpr float BAND = 3.0f;
    World w;
    w.goal = {50.0f, 0.0f, 0.0f};
    w.route = {Spot{}, w.goal};
    Circle circle;
    circle.id = 1;
    circle.radius = 10.0f;
    circle.bandYards = BAND;
    circle.at = {25.0f, 0.0f, BAND + 0.5f};
    w.circles.assign(1, circle);
    Walker near(w);
    Answer const round = near.Ask();
    Check(1, round.result == Result::Round, "a way under a creature just outside its band");
    if (round.result == Result::Round)
        CheckOutside(near, round, false);
    w.circles[0].at.z = BAND + 1.5f;
    Check(1, Walker(w).Ask().result == Result::Clear, "a creature far above shuts the way");
}

float Hills(Spot const& spot) { return 9.0f * std::sin(spot.x / 14.0f) * std::cos(spot.y / 11.0f); }

// W6: on uneven floor, where the height bands end between the cells, a way the search found is no "none": its steps
// are as open as the drawing holds them (live: a way along a slope below a creature, found and refused)
void BandsOnHills()
{
    Dice dice{std::mt19937(seed + 2)};
    for (world = 0; world < WORLDS; ++world)
    {
        World w;
        w.height = Hills;
        for (int i = 0; i <= 30; ++i)
        {
            Spot at{3.0f * static_cast<float>(i), 0.0f, 0.0f};
            at.z = Hills(at);
            w.route.push_back(at);
        }
        w.goal = w.route.back();
        for (std::uint64_t id = 1; id <= 5; ++id)
        {
            Circle circle;
            circle.id = id;
            circle.at = {dice.In(20.0f, 90.0f), dice.In(-40.0f, 40.0f), 0.0f};
            circle.at.z = Hills(circle.at);
            circle.radius = dice.In(12.0f, 28.0f);
            circle.bandYards = 5.8f;
            if (id > 2)
            {
                circle.entry = Entry::Fight;
                circle.fightSeconds = 10.0f;
            }
            w.circles.push_back(circle);
        }
        Walker walker(w);
        Answer const answer = walker.Ask();
        Check(6, answer.result != Result::None || !walker.scratch->found.ok, "a way was found and refused");
    }
}

// A route of 50 yd between shut circles `aside` from it, one every `every` yards; from 38 the corridor is 16 yd wide
World Corridor(float aside, float every)
{
    World w;
    w.goal = {50.0f, 0.0f, 0.0f};
    w.route = {Spot{}, w.goal};
    for (int side = -1; side <= 1; side += 2)
        for (float x = -10.0f; x <= 56.0f; x += every)
        {
            Circle circle;
            circle.id = w.circles.size() + 1;
            circle.radius = 30.0f;
            circle.at = {x, aside * static_cast<float>(side), 0.0f};
            w.circles.push_back(circle);
        }
    return w;
}

// W9: in a corridor, one circle to fight across it is a way, and so are two apart
void TwoFights()
{
    World w = Corridor(38.0f, 22.0f);
    Circle fight;
    fight.entry = Entry::Fight;
    fight.fightSeconds = 5.0f;
    fight.radius = 12.0f;
    fight.id = 20;
    fight.at = {20.0f, 0.0f, 0.0f};
    w.circles.push_back(fight);
    Walker one(w);
    Check(9, Found(one.Ask()), "one fight in the corridor is no way");
    fight.id = 21;
    w.circles.push_back(fight);
    // Apart
    w.circles.back().at.x = 45.5f;
    w.circles.back().radius = 6.0f;
    w.circles[w.circles.size() - 2].at.x = 18.0f;
    w.goal.x = w.route[1].x = 58.0f;
    Walker apart(w);
    Check(9, Found(apart.Ask()), "two fights one after the other are no way");
}

// Asks from one place until the answer is not cut short, `most` times at most
Answer AskOut(Walker& walker, int most)
{
    Answer answer = walker.Ask();
    for (int look = 1; look < most && answer.result == Result::Bounds; ++look)
        answer = walker.Ask();
    CheckAnswer(walker, answer, false);
    return answer;
}

// A strip of floor 16 yd wide and a wall across it with a passage 2 yd wide and 10 yd long on the route, between two
// lines of the lattice: no step from cell to cell leads through. Past it a creature shuts the route, so that no way
// ends in the passage. shut: a wall in the passage too
World Passage(float from, float goal, float creature, bool shut)
{
    constexpr float FAR_YARDS = 40.0f;
    constexpr float STRIP_YARDS = 8.0f;
    constexpr float BESIDE_YARDS = 300.0f;
    float const to = from + 10.0f;
    World w;
    w.goal = {goal, 2.0f, 0.0f};
    w.route = {{0.0f, 2.0f, 0.0f}, w.goal};
    for (float const y : {1.0f, 3.0f})
    {
        float const away = y < 2.0f ? -FAR_YARDS : FAR_YARDS;
        w.walls.push_back({{from, y, 0.0f}, {to, y, 0.0f}});
        w.walls.push_back({{from, y, 0.0f}, {from, away, 0.0f}});
        w.walls.push_back({{to, y, 0.0f}, {to, away, 0.0f}});
    }
    for (float const side : {-1.0f, 1.0f})
        w.holes.push_back({.at = {from, 2.0f + side * (STRIP_YARDS + BESIDE_YARDS), 0.0f}, .radius = BESIDE_YARDS});
    if (shut)
        w.walls.push_back({{from + 5.0f, 0.5f, 0.0f}, {from + 5.0f, 3.5f, 0.0f}});
    Circle circle;
    circle.id = 1;
    circle.at = {creature, 8.0f, 0.0f};
    circle.radius = 7.0f;
    w.circles.push_back(circle);
    return w;
}

// W6: the passage is walked, right before the bot and in the middle of a way round; a wall across it ends in none
void NarrowPassage()
{
    constexpr int LOOKS = 12;
    struct Place
    {
        float from;
        float goal;
        float creature;
    };
    for (Place const place : {Place{3.0f, 45.0f, 28.0f}, Place{19.0f, 58.0f, 43.0f}})
    {
        World const open = Passage(place.from, place.goal, place.creature, false);
        Walker walker(open);
        float walked = 0.0f;
        while (Yards(walker.bot, open.goal) > 1.0f && walked < 3.0f * place.goal)
        {
            Answer const answer = AskOut(walker, LOOKS);
            if (!Found(answer))
                break;
            walked += walker.Go(answer.way, ASK_YARDS);
        }
        Check(6, Yards(walker.bot, open.goal) <= 1.0f, "a passage narrower than the lattice is not walked", walked,
              place.from);
        World const shut = Passage(place.from, place.goal, place.creature, true);
        Walker before(shut);
        Check(6, AskOut(before, LOOKS).result == Result::None, "a wall in the passage does not end in none",
              place.from);
    }
}

// A creature on the route, a little off it so that the way round it is shorter on the side of +y
World WetStrip(bool (*water)(Spot const&))
{
    World w;
    w.goal = {40.0f, 0.0f, 0.0f};
    w.route = {{0.0f, 0.0f, 0.0f}, w.goal};
    w.water = water;
    Circle circle;
    circle.id = 1;
    circle.at = {20.0f, -1.0f, 0.0f};
    circle.radius = 6.0f;
    w.circles.push_back(circle);
    return w;
}

// Whether the way swims anywhere along it
bool SwimsAlong(World const& w, Spot from, Way const& way)
{
    for (std::size_t p = 0; p < way.count; ++p)
    {
        for (float share = 0.0f; share <= 1.0f; share += 0.02f)
            if (w.water(Between(from, way.points[p], share)))
                return true;
        from = way.points[p];
    }
    return false;
}

// BE1b: one question about dry ground. A walk that keeps dry goes round a wet strip or has no way; another crosses it
void WetStripCase()
{
    constexpr int LOOKS = 12;
    World const beside =
        WetStrip([](Spot const& spot) { return spot.x > 12.0f && spot.x < 28.0f && spot.y > 2.0f && spot.y < 40.0f; });
    World const across = WetStrip([](Spot const& spot) { return spot.x > 7.0f && spot.x < 13.0f; });
    for (bool const dry : {false, true})
    {
        Walker walker(beside);
        walker.dry = dry;
        Answer const round = AskOut(walker, LOOKS);
        Check(2, Found(round) && SwimsAlong(beside, walker.bot, round.way) != dry,
              "a wet strip beside the creature: the dry walk goes round it, another through it", dry ? 1.0f : 0.0f);
        Walker river(across);
        river.dry = dry;
        Answer const over = AskOut(river, LOOKS);
        Check(2, Found(over) != dry, "water across the whole way: none for the dry walk, a way for another",
              dry ? 1.0f : 0.0f);
    }
}

World Drawn(Spot const& from, Spot const& to, std::vector<Circle> const& circles)
{
    World w;
    w.goal = to;
    w.route = {from, to};
    w.circles = circles;
    for (std::size_t c = 0; c < w.circles.size(); ++c)
        w.circles[c].id = c + 1;
    return w;
}

Circle ShutAt(float x, float y, float radius)
{
    Circle circle;
    circle.at = {x, y, 0.0f};
    circle.radius = radius;
    return circle;
}

// W9: a straight piece drawn over the cells keeps their yard: beside the first creature's circle it does not touch the
// second's, where the layer would stand
void BesideTwoFights()
{
    World w = Drawn(Spot{}, {60.0f, 0.0f, 0.0f},
                    {ShutAt(25.0f, -40.0f, 30.0f), ShutAt(25.0f, 40.0f, 30.0f), ShutAt(19.02f, -5.82f, 10.96f),
                     ShutAt(24.54f, 10.31f, 6.07f)});
    Circle& first = w.circles[2];
    Circle& second = w.circles[3];
    first.entry = second.entry = Entry::Fight;
    first.fightSeconds = second.fightSeconds = 5.0f;
    Answer const answer = Walker(w).Ask();
    Check(9, Found(answer), "one fight beside another's circle is no way");
    float least = NO_WAY;  // to the farther one of the two
    for (std::size_t i = 0; i + 1 < answer.way.count; ++i)
    {
        float const length = Yards(answer.way.points[i], answer.way.points[i + 1]);
        for (float s = 0.0f; s < length; s += 0.25f)
        {
            Spot const spot = Between(answer.way.points[i], answer.way.points[i + 1], s / length);
            least =
                std::min(least, std::max(Yards(spot, first.at) - first.radius, Yards(spot, second.at) - second.radius));
        }
    }
    Check(9, least > CELL_MARGIN_YARDS - 0.25f, "a straight piece passes within a yard of two fights", least);
}

// W2: the bot stands half a yard from a cell at a wall: the walk skips a turn there, and the wall would lie before the
// next one (live and in the harness: the bot stood under a way that was free)
void TurnBesideTheBot()
{
    World w = Drawn({0.22f, 0.41f, 0.0f}, {45.0f, 0.0f, 0.0f}, {ShutAt(15.52f, 1.42f, 8.43f)});
    w.walls = {{{0.12f, -1.81f, 0.0f}, {0.91f, 6.50f, 0.0f}}};
    Walker walker(w);
    Answer answer = walker.Ask();
    for (int look = 0; look < 3 && answer.result == Result::Bounds; ++look)
        answer = walker.Ask();
    Check(2, Found(answer), "a wall beside the bot leaves no way");
    if (Found(answer))
        CheckGround(walker, answer);
}

// W2: the bot comes back to a place it asked from, over a floor read anew since: the floor keeps the ground answers,
// and the aim's piece is not asked again
void AskedBeforeTheNewFloor()
{
    World const w = Drawn(Spot{}, {160.0f, 0.0f, 0.0f}, {ShutAt(60.0f, 5.0f, 20.0f)});
    Walker walker(w);
    for (Spot const& stand : {Spot{}, Spot{-60.0f, 0.0f, 0.0f}})
    {
        walker.bot = stand;
        walker.route = {stand, w.goal};
        walker.Ask();
    }
    walker.bot = Spot{};
    walker.route = w.route;
    walker.walk = {};
    Answer const answer = walker.Ask();
    Check(7, Found(answer) && !walker.asked, "the ground is asked again from a place asked before",
          static_cast<float>(walker.asked));
    if (Found(answer))
        CheckGround(walker, answer);
}

// Walks until it arrives, has no way or has walked 3 times the straight line
Answer WalkOut(Walker& walker, float& walked)
{
    float const longest = 3.0f * Yards(walker.bot, walker.w.goal);
    Answer answer = walker.Ask();
    while (Found(answer) && Yards(walker.bot, walker.w.goal) > 1.0f && walked < longest)
    {
        walked += walker.Go(answer.way, ASK_YARDS);
        answer = walker.Ask();
    }
    return answer;
}

// W1: the bot stands 4 yd inside a circle's edge and the lattice offers a longer way out in smaller steps
void WayOut()
{
    World const w = Drawn({-10.45f, 121.42f, 0.0f}, {-61.93f, 123.21f, 0.0f}, {ShutAt(-12.89f, 116.94f, 9.24f)});
    Walker walker(w);
    Answer const answer = walker.Ask();
    Check(1, Found(answer), "a bot in one circle finds no way out");
    CheckOutside(walker, answer, true);
}

// W1: a bot in a shut circle pays a fight its way out leads into once: also where the step out ends in the last yard
// before the fight's circle, and where it starts there
void FightOutside()
{
    auto const fight = [](float x, float y, float radius, float seconds)
    {
        Circle circle = ShutAt(x, y, radius);
        circle.entry = Entry::Fight;
        circle.fightSeconds = seconds;
        return circle;
    };
    World free = Drawn(
        {188.26f, 14.31f, 0.0f}, {177.43f, 50.01f, 0.0f},
        {ShutAt(186.68f, 11.60f, 15.21f), fight(205.28f, 68.38f, 9.63f, 14.9f), fight(198.63f, 32.34f, 8.34f, 12.9f)});
    free.route = {free.route[0], {188.56f, 28.05f, 0.0f}, {175.59f, 37.76f, 0.0f}, free.goal};
    Answer const round = Walker(free).Ask();
    Check(1, Found(round) && round.enters == NO_CIRCLE, "a fight outside a shut circle is free",
          static_cast<float>(round.enters), round.cost);

    World taken = Drawn({-31.16f, -71.85f, 0.0f}, {2.52f, -37.04f, 0.0f},
                        {ShutAt(-35.56f, -74.19f, 10.66f), fight(-34.72f, -55.37f, 14.08f, 14.6f)});
    taken.route = {taken.route[0], {-16.91f, -62.05f, 0.0f}, {-5.42f, -49.57f, 0.0f}, taken.goal};
    Answer const through = Walker(taken).Ask();
    Check(1, Found(through) && through.enters == 1, "a fight outside a shut circle is paid twice",
          static_cast<float>(through.enters), through.cost);
}

// W9: the walk's own end in the circle of one creature to fight is reached, by way of the fight; in two it is not
void EndInFights()
{
    auto const fight = [](float x, float y)
    {
        Circle circle = ShutAt(x, y, 12.0f);
        circle.entry = Entry::Fight;
        circle.fightSeconds = 5.0f;
        return circle;
    };
    Spot const goal{40.0f, 0.0f, 0.0f};
    // From 1.5 yd before the circle: no place on the route is 3 yd outside it
    World const one = Drawn({31.5f, 0.0f, 0.0f}, goal, {fight(45.0f, 0.0f)});
    Answer const in = Walker(one).Ask();
    Check(9, Found(in) && in.enters == 0, "an end in one creature's circle is no end", static_cast<float>(in.enters));
    World const two = Drawn(Spot{}, goal, {fight(45.0f, -8.0f), fight(45.0f, 8.0f)});
    Check(9, !Found(Walker(two).Ask()), "a way ends in two creatures' circles");
    // Round a shut circle on the route to an end half a yard outside the fight's circle, then outside two: the way
    // itself is in neither
    World w = Drawn(Spot{}, goal, {ShutAt(25.0f, 0.0f, 8.0f), fight(52.5f, 0.0f)});
    Check(9, Found(Walker(w).Ask()), "an end beside one creature's circle is no end");
    w.circles.push_back(fight(40.0f, 12.5f));
    w.circles.back().id = 3;
    Check(9, !Found(Walker(w).Ask()), "a way ends beside two creatures' circles");
}

// W8: a circle not seen bars no end: the bot sets out in the note of an earlier give-up, which lies over the walk's end
// too (awareness-8 BA8)
void EndUnseen()
{
    Circle note = ShutAt(40.0f, 4.0f, 15.0f);
    World w = Drawn({28.0f, 0.0f, 0.0f}, {40.0f, 0.0f, 0.0f}, {note});
    Check(8, !Found(Walker(w).Ask()), "a way ends in a shut circle");
    w.circles[0].entry = Entry::Unseen;
    Check(8, Found(Walker(w).Ask()), "no way ends in a circle not seen");
}

// W9: two creatures to fight whose circles shut a corridor together are no way: the walk's choice fights the first
// (AX.16)
void TwoTogether()
{
    auto const with = [](World w, std::vector<Circle> fights)
    {
        for (Circle& fight : fights)
        {
            fight.id = w.circles.size() + 1;
            fight.entry = fight.fightSeconds > 0.0f ? Entry::Fight : Entry::Shut;
            w.circles.push_back(fight);
        }
        return w;
    };
    auto const fight = [](float x, float y, float radius, float seconds)
    {
        Circle circle = ShutAt(x, y, radius);
        circle.fightSeconds = seconds;
        return circle;
    };
    World const wide = Corridor(38.0f, 22.0f);
    int const first = static_cast<int>(wide.circles.size());
    Circle const near = fight(20.0f, 0.0f, 12.0f, 5.0f);
    Circle const next = fight(34.0f, 0.0f, 12.0f, 5.0f);

    for (float const apart : {8.0f, 14.0f})
    {
        World const both = with(wide, {near, fight(20.0f + apart, 0.0f, 12.0f, 5.0f)});
        Walker walker(both);
        Answer const answer = walker.Ask();
        CheckAnswer(walker, answer, false);
        Check(9, answer.result == Result::None, "a way from one fight into the next", apart);
    }
    World const left = with(wide, {next});
    Answer const second = Walker(left).Ask();
    Check(9, Found(second) && second.enters == first, "the second is not fought once the first is gone",
          static_cast<float>(second.enters));

    World const shut = with(wide, {near, fight(34.0f, 0.0f, 12.0f, 0.0f)});
    Check(9, Walker(shut).Ask().result == Result::None, "a way from a fight into a shut circle");

    // So narrow that only the route leads through: both circles begin at the same yard of it
    World const narrow = Corridor(34.5f, 8.0f);
    World const one = with(narrow, {fight(30.0f, 9.0f, 12.0f, 5.0f)});
    Check(9, Found(Walker(one).Ask()), "one fight in the narrow corridor is no way");
    World const same = with(narrow, {fight(30.0f, 9.0f, 12.0f, 5.0f), fight(30.0f, -9.0f, 12.0f, 5.0f)});
    Check(9, Walker(same).Ask().result == Result::None, "a way enters two fights at the same yard");

    // Another way, through one creature's circle, dearer than both fights
    World other = Corridor(38.0f, 22.0f);
    for (std::size_t c = other.circles.size() / 2; c < other.circles.size(); ++c)
        other.circles[c].at.y = 68.0f;
    other = with(other,
                 {fight(20.0f, 0.0f, 12.0f, 1.0f), fight(34.0f, 0.0f, 12.0f, 1.0f), fight(27.0f, 27.0f, 14.5f, 12.0f)});
    Answer const round = Walker(other).Ask();
    Check(9, Found(round) && round.enters == first + 2, "two fights though one is enough",
          static_cast<float>(round.enters));
}

// W4: the route itself runs through a gap of 1.4 yd between two circles, narrower than the lattice
void NarrowGap()
{
    World const w = Drawn(Spot{}, {50.0f, 0.0f, 0.0f}, {ShutAt(29.0f, -16.7f, 16.0f), ShutAt(32.0f, 16.7f, 16.0f)});
    Walker walker(w);
    float walked = 0.0f;
    WalkOut(walker, walked);
    Check(4, Yards(walker.bot, w.goal) <= 1.0f, "a bot turns round in a narrow gap", walked, Yards(walker.bot, w.goal));
}

// W4: two pockets before a ringed end; from each one's mouth the other looks open at the rim
void TwoPockets()
{
    World const w =
        Drawn({-187.36f, -67.89f, 0.0f}, {-303.31f, 36.51f, 0.0f},
              {ShutAt(-272.27f, -26.74f, 16.37f), ShutAt(-239.77f, 13.85f, 10.23f), ShutAt(-296.27f, -15.57f, 14.81f),
               ShutAt(-258.02f, 28.95f, 15.50f), ShutAt(-281.31f, 36.51f, 13.00f), ShutAt(-287.75f, 52.06f, 13.00f),
               ShutAt(-303.30f, 58.51f, 13.00f), ShutAt(-318.86f, 52.07f, 13.00f), ShutAt(-325.31f, 36.51f, 13.00f),
               ShutAt(-318.86f, 20.95f, 13.00f), ShutAt(-303.31f, 14.51f, 13.00f), ShutAt(-287.75f, 20.95f, 13.00f)});
    Walker walker(w);
    float walked = 0.0f;
    Answer const answer = WalkOut(walker, walked);
    Check(4, answer.result == Result::None, "a bot goes to and fro between two pockets", walked);
}

// W5: a creature on the middle of the route sways by 0.4 yd: both ways past it cost nearly the same, one is kept
void SwayingCreature()
{
    constexpr float SWAY = 0.4f;
    Spot const middle{25.0f, 0.0f, 0.0f};
    World w = Drawn(Spot{}, {50.0f, 0.0f, 0.0f}, {ShutAt(middle.x, SWAY, 12.0f)});
    Walker walker(w);
    Answer const first = walker.Ask();
    Check(5, first.result == Result::Round, "a creature on the route is not walked round");
    float const was = Turned(first.way, middle);
    for (int i = 0; i < 6; ++i)
    {
        w.circles[0].at.y = -w.circles[0].at.y;
        Answer const now = walker.Ask();
        float const is = Turned(now.way, middle);
        Check(5, Found(now) && was * is > 0.0f, "a swaying creature changes the side", was, is);
    }
}

// W7: two walls beside the route use up the first question; one more from the same place finds the way
void CutShort()
{
    World w = Drawn({-67.92f, 68.92f, 0.0f}, {-32.88f, 77.99f, 0.0f}, {ShutAt(-55.80f, 87.86f, 14.52f)});
    w.route = {w.route[0], {-56.89f, 76.85f, 0.0f}, {-42.60f, 72.23f, 0.0f}, w.goal};
    w.walls = {{{-36.67f, 52.84f, 0.0f}, {-26.38f, 57.70f, 0.0f}}, {{-49.97f, 67.70f, 0.0f}, {-48.59f, 47.64f, 0.0f}}};
    Walker walker(w);
    Check(7, walker.Ask().result == Result::Bounds, "the first question is not cut short");
    Check(7, Found(walker.Ask()), "a search cut short does not go on at the next question");
}

// The short answers the next question from the bot's place begins with: asked here, or kept from another place and met
// again here
std::size_t ShortHere(Floor const& floor)
{
    std::size_t count = 0;
    std::size_t const first = std::max(floor.askedHere, floor.askedCount - std::min(floor.askedCount, ASKED_MAX));
    for (std::size_t i = first; i < floor.askedCount; ++i)
    {
        Asked const& one = floor.asked[i % ASKED_MAX];
        bool again = one.reached + REACH_SLACK_YARDS >= Yards(one.from, one.to);
        for (std::size_t k = first; k < i && !again; ++k)
            again = floor.asked[k % ASKED_MAX].from == one.from && floor.asked[k % ASKED_MAX].to == one.to;
        count += !again;
    }
    return count;
}

// W7: walks on by steps of 1.5 yd. A question cut short learns ground: it asks some, or the next one begins with more
// short answers. Returns how many asked none
int WalkAndLearn(World const& w)
{
    int unasked = 0;
    Walker walker(w);
    for (int place = 0; place < 12; ++place)
    {
        Answer answer = walker.Ask();
        for (int look = 0; look < 6 && answer.result == Result::Bounds; ++look)
        {
            std::size_t const before = ShortHere(*walker.floor);
            answer = walker.Ask();
            bool const asksNone = answer.result == Result::Bounds && !answer.questions;
            unasked += asksNone;
            Check(7, !asksNone || ShortHere(*walker.floor) > before, "a question cut short learns nothing",
                  static_cast<float>(place), static_cast<float>(look));
        }
        if (!Found(answer))
            break;
        walker.Go(answer.way, 1.5f);
    }
    return unasked;
}

// W7: every wall a question meets is known from other places: it asks no ground and is cut short, and the next one,
// which begins with those walls, finds the way
void KnownFromElsewhere()
{
    World w = Drawn({-163.832f, 141.452f, 0.0f}, {-214.693f, 144.888f, 0.0f},
                    {ShutAt(-183.663f, 111.308f, 16.011f), ShutAt(-203.386f, 165.040f, 12.272f),
                     ShutAt(-191.017f, 138.609f, 6.614f)});
    w.route = {w.route[0], {-181.276f, 147.949f, 0.0f}, {-199.696f, 139.995f, 0.0f}, w.goal};
    w.walls = {{{-178.355f, 133.737f, 0.0f}, {-180.250f, 124.018f, 0.0f}},
               {{-165.587f, 141.894f, 0.0f}, {-189.859f, 139.800f, 0.0f}},
               {{-196.342f, 140.473f, 0.0f}, {-217.752f, 126.665f, 0.0f}},
               {{-168.369f, 145.426f, 0.0f}, {-174.111f, 173.204f, 0.0f}},
               {{-161.501f, 156.023f, 0.0f}, {-152.039f, 158.736f, 0.0f}},
               {{-160.528f, 164.063f, 0.0f}, {-153.865f, 189.246f, 0.0f}},
               {{-198.519f, 118.230f, 0.0f}, {-200.677f, 131.716f, 0.0f}},
               {{-186.800f, 148.664f, 0.0f}, {-192.249f, 151.404f, 0.0f}},
               {{-196.473f, 146.024f, 0.0f}, {-215.208f, 155.513f, 0.0f}},
               {{-192.016f, 134.398f, 0.0f}, {-175.681f, 139.209f, 0.0f}}};
    Check(7, WalkAndLearn(w) > 0, "no question is cut short by the walls of other places alone");
}

// W7: a bot that stands learns ground at every question cut short, also where the ground asked on its way here is short
void LearnsWhereItStands()
{
    Dice dice{std::mt19937(seed + 7)};
    Kind kind;
    kind.walls = 30;
    int const was = world;
    for (world = 0; world < 600; ++world)
        WalkAndLearn(Make(dice, kind));
    world = was;

    // It stands beside the floor: no line from its place has any, and the route is open but for the margin
    World off = Drawn(Spot{}, {60.0f, 0.0f, 0.0f}, {ShutAt(30.0f, 12.0f, 10.0f)});
    off.route = {off.route[0],       {-1.5f, 1.0f, 0.0f}, {-1.0f, 3.0f, 0.0f}, {1.0f, 3.5f, 0.0f},
                 {3.0f, 3.0f, 0.0f}, {4.5f, 2.0f, 0.0f},  {8.0f, 0.0f, 0.0f},  off.goal};
    off.holes.push_back(ShutAt(0.0f, 0.0f, 0.3f));
    Walker walker(off);
    Answer answer = walker.Ask();
    for (int look = 0; look < 6 && answer.result == Result::Bounds; ++look)
        answer = walker.Ask();
    Check(7, answer.result == Result::None, "a bot beside the floor is never told that no way is left");
}

// W11: a bot half a yard from a wall, whose places where the ground ended lie on all sides of it: it still walks off
void BesideAWall()
{
    constexpr int LOOKS_MOST = 4;
    World w = Drawn({82.405f, 62.405f, 0.0f}, {30.6f, 38.2f, 0.0f}, {ShutAt(41.2f, 78.5f, 28.5f)});
    w.route = {w.route[0], {67.2f, 76.8f, 0.0f}, w.goal};
    w.walls = {{{57.917f, 62.631f, 0.0f}, {71.111f, 50.130f, 0.0f}},
               {{71.111f, 50.130f, 0.0f}, {100.654f, 81.311f, 0.0f}}};
    Walker walker(w);
    int looks = 1;
    while (!Found(walker.Ask()) && looks < 20)
        ++looks;
    Check(11, looks <= LOOKS_MOST, "a bot beside a wall stands", static_cast<float>(looks));
}

// W6: the only way leads out of one fight's circle into another's, and between two cells both circles lie: that step is
// none, and the search goes round it instead of a way the drawing refuses
void NextFightBetweenCells()
{
    World w = Drawn(Spot{}, {60.0f, 0.0f, 0.0f},
                    {ShutAt(30.0f, 36.0f, 22.0f), ShutAt(30.0f, -38.0f, 22.0f), ShutAt(30.0f, 70.0f, 24.0f),
                     ShutAt(30.0f, -70.0f, 24.0f), ShutAt(32.7f, -16.8f, 8.2f), ShutAt(28.1f, 11.7f, 22.9f)});
    for (std::size_t c = 4; c < w.circles.size(); ++c)
    {
        w.circles[c].entry = Entry::Fight;
        w.circles[c].fightSeconds = 1.0f;
    }
    Walker walker(w);
    Answer const answer = walker.Ask();
    CheckAnswer(walker, answer, false);
    Check(6, Found(answer), "a step between two fights hides the way");
}

// W2: the route's next point lies at the bot's place. The walk skips it, so the ground from the bot to the point after
// it counts, and there is a wall
void CornerAtTheBot()
{
    World w = Drawn(Spot{}, {20.0f, 0.4f, 0.0f}, {});
    w.route = {w.route[0], {0.0f, 0.4f, 0.0f}, w.goal};
    w.walls = {{{10.0f, -5.0f, 0.0f}, {10.0f, 0.3f, 0.0f}}};
    Walker walker(w);
    Answer const answer = walker.Ask();
    Check(2, Found(answer), "a corner at the bot's place leaves no way");
    CheckAnswer(walker, answer, false);
}

// W7: what fell short is not asked again when the bot's floor is read anew: a pocket between two walls beside a wide
// circle, walked into and out again (AV.51)
void KeptOverANewFloor()
{
    World w = Drawn(Spot{}, {160.0f, 0.0f, 0.0f}, {ShutAt(60.0f, 20.0f, 28.5f)});
    w.walls = {{{60.0f, -3.0f, 0.0f}, {60.0f, -48.5f, 0.0f}}, {{60.0f, -48.5f, 0.0f}, {15.0f, -48.5f, 0.0f}}};
    Walker walker(w);
    int floors = 0;
    for (int look = 0; look < 60 && Yards(walker.bot, w.goal) > 1.0f; ++look)
    {
        Spot const middle = walker.floor->middle;
        Answer const answer = walker.Ask();
        floors += !(walker.floor->middle == middle);
        if (Found(answer))
            walker.Go(answer.way, ASK_YARDS);
    }
    int again = 0;
    for (std::size_t i = 0; i < walker.fell.size(); ++i)
        for (std::size_t k = 0; k < i; ++k)
            again += walker.fell[k].from == walker.fell[i].from && walker.fell[k].to == walker.fell[i].to;
    Check(7, floors > 1 && !walker.fell.empty(), "no floor is read anew after a step fell short",
          static_cast<float>(floors));
    Check(7, !again, "the ground is asked again for a step that fell short", static_cast<float>(again));
    Check(7, Yards(walker.bot, w.goal) <= 1.0f, "a walk out of a pocket does not arrive", walker.bot.x, walker.bot.y);
}

// W10: on open ground a way round a group beside the route keeps 5 yd from each of it
void GroupBeside()
{
    for (float reach : {20.0f, 25.0f, 30.0f})
        for (float side : {4.0f, 8.0f, 12.0f, 16.0f, 22.0f})
            for (float goal : {90.0f, 140.0f})
            {
                World const w = Drawn(
                    Spot{}, {goal, 0.0f, 0.0f},
                    {ShutAt(43.0f, side, reach), ShutAt(47.0f, side + 3.0f, reach), ShutAt(45.0f, side + 6.0f, reach)});
                Walker walker(w);
                Answer const answer = walker.Ask();
                Check(10, answer.result == Result::Round, "no way round a group", reach, side);
                for (std::size_t c = 0; Found(answer) && c < w.circles.size(); ++c)
                    Check(10, answer.leastEdge[c] >= 5.0f, "a way round close to a group", answer.leastEdge[c], side);
            }
}

// W7: 32 circles, all of them on a path in the disc, with walls across
double Worst(Dice& dice, int worlds, double& most)
{
    std::vector<double> times;
    for (world = 0; world < worlds; ++world)
    {
        World w = Make(dice, Kind{});
        w.circles.clear();
        Spot const bot = w.route.front();
        while (w.circles.size() < CIRCLES_MAX)
        {
            Circle circle;
            circle.id = w.circles.size() + 1;
            circle.radius = dice.In(5.0f, 8.0f);
            circle.at = {bot.x + dice.In(-58.0f, 58.0f), bot.y + dice.In(-58.0f, 58.0f), 0.0f};
            if (Yards(circle.at, bot) < circle.radius + 5.0f)
                continue;
            circle.aheadCount = AHEAD_MAX;
            for (std::size_t i = 0; i < AHEAD_MAX; ++i)
            {
                circle.ahead[i] = {circle.at.x + dice.In(-9.0f, 9.0f), circle.at.y + dice.In(-9.0f, 9.0f), 0.0f};
                circle.aheadSeconds[i] = 3.0f * static_cast<float>(i + 1);
            }
            w.circles.push_back(circle);
        }
        for (int i = 0; i < 24; ++i)
        {
            Spot const a{bot.x + dice.In(-40.0f, 40.0f), bot.y + dice.In(-40.0f, 40.0f), 0.0f};
            float const turn = dice.In(0.0f, 6.283f);
            w.walls.push_back({a, {a.x + std::cos(turn) * 15.0f, a.y + std::sin(turn) * 15.0f, 0.0f}});
        }
        Walker walker(w);
        Answer const answer = walker.Ask();
        CheckAnswer(walker, answer, false);
        times.push_back(walker.us);
    }
    std::sort(times.begin(), times.end());
    most = times.back();
    return times[times.size() / 2];
}

void Timing()
{
    Dice dice{std::mt19937(seed + 1)};
    Kind kind;
    kind.circles = 14;
    kind.walls = 3;
    kind.nearest = 120.0f;
    kind.farthest = 200.0f;
    std::vector<double> times;
    for (world = 0; world < 300; ++world)
    {
        World const w = Make(dice, kind);
        Walker walker(w);
        Answer const answer = walker.Ask();
        if (answer.result != Result::Clear)
            times.push_back(walker.us);
    }
    std::sort(times.begin(), times.end());
    double most = 0.0;
    double const worst = Worst(dice, 200, most);
    std::printf(
        "one question: median %.0f us, 95 of 100 %.0f us; 32 moving circles and 24 walls: median %.0f us, most "
        "%.0f us\n",
        times[times.size() / 2], times[times.size() * 95 / 100], worst, most);
}

void All(int worlds)
{
    Dice dice{std::mt19937(seed)};
    Single(dice, worlds);
    ClearRoutes(dice, worlds / 2);
    Walks(dice, worlds);
    ShutEnds(dice, worlds / 4);
    NamedEnds();
    HeightBands();
    BandsOnHills();
    TwoFights();
    BesideTwoFights();
    NarrowPassage();
    WetStripCase();
    TurnBesideTheBot();
    AskedBeforeTheNewFloor();
    EndInFights();
    EndUnseen();
    TwoTogether();
    WayOut();
    FightOutside();
    NarrowGap();
    TwoPockets();
    SwayingCreature();
    CutShort();
    KnownFromElsewhere();
    BesideAWall();
    NextFightBetweenCells();
    CornerAtTheBot();
    LearnsWhereItStands();
    KeptOverANewFloor();
    GroupBeside();
    double most = 0.0;
    Worst(dice, worlds / 4, most);
    NearEnds(dice, worlds / 2);
}

// ---- Wide circles: a player the bot keeps away from (INTERFACE.md §9; the rule for these numbers stood before them)

enum class Terrain : std::uint8_t
{
    Open,
    Wall,  // across the shorter way round, from the circle outward
    Bay    // the same with a second wall back toward the bot at its outer end
};

enum class Motion : std::uint8_t
{
    Stands,
    Ahead,  // the way the bot goes
    On,     // toward the bot
    Crosses
};

struct Wide
{
    char const* name = "";
    Terrain terrain = Terrain::Open;
    Motion motion = Motion::Stands;
};

struct WideWorld
{
    World w;
    Circle player;
    Spot velocity;
};

constexpr float SEEN_YARDS = 70.0f;         // a player is first seen this near ...
constexpr float FORGOTTEN_SECONDS = 20.0f;  // ... and forgotten after so long out of it
constexpr int WIDE_WORLDS = 50;             // of each kind
constexpr float WAY_SHARE = 1.25f;          // the longest way, of the shortest one round
constexpr std::array<float, 2> WIDE_RADII{28.5f, 43.5f};
constexpr std::array<float, 4> WIDE_ASIDE{0.0f, 10.0f, 20.0f, 30.0f};
constexpr std::array<float, 2> WIDE_SPEEDS{7.0f, 14.0f};

WideWorld MakeWide(Dice& dice, Wide const& wide, float radius, float aside, float speed)
{
    constexpr float END_YARDS = 5.0f;  // the walk's end lies this far outside the circle
    WideWorld made;
    Spot const bot{dice.In(-200.0f, 200.0f), dice.In(-200.0f, 200.0f), 0.0f};
    float const angle = dice.In(0.0f, 6.283f);
    float const length = dice.In(150.0f, 200.0f);
    float const side = dice.Of(2) ? 1.0f : -1.0f;  // the circle's middle lies on this side, the shorter way opposite
    auto const at = [&](float ahead, float off)
    {
        return Spot{bot.x + std::cos(angle) * ahead - std::sin(angle) * off * side,
                    bot.y + std::sin(angle) * ahead + std::cos(angle) * off * side, 0.0f};
    };
    auto const along = [&](float ahead, float off)
    {
        return Spot{std::cos(angle) * ahead - std::sin(angle) * off * side,
                    std::sin(angle) * ahead + std::cos(angle) * off * side, 0.0f};
    };
    World& w = made.w;
    w.goal = at(length, 0.0f);
    w.route = {bot, w.goal};
    made.player.id = 1;
    made.player.radius = radius;
    float const middle = dice.In(SEEN_YARDS + 5.0f, length - radius - END_YARDS);
    float const goes = std::array<float, 3>{2.5f, 7.0f, 14.0f}[dice.Of(3)];
    switch (wide.motion)
    {
        case Motion::Stands:
            made.player.at = at(middle, aside);
            break;
        case Motion::Ahead:
            made.player.at = at(middle, aside);
            made.velocity = along(goes, 0.0f);
            break;
        case Motion::On:
            made.player.at = at(middle + goes * middle / speed, aside);
            made.velocity = along(-goes, 0.0f);
            break;
        case Motion::Crosses:
            made.player.at = at(middle, aside - goes * middle / speed);
            made.velocity = along(0.0f, goes);
            break;
    }
    if (wide.terrain == Terrain::Open)
        return made;
    float const outer = aside - radius - dice.In(10.0f, 40.0f);
    w.walls.push_back({at(middle, -3.0f), at(middle, outer)});
    if (wide.terrain == Terrain::Bay)
        w.walls.push_back({at(middle, outer), at(middle - dice.In(15.0f, 45.0f), outer)});
    return made;
}

// The shortest way from a to b outside a circle that stands: two tangents and the arc between them
float ShortestRound(Spot const& a, Spot const& b, Circle const& circle)
{
    float const straight = Yards(a, b);
    if (Yards(Between(a, b, ShareNearest(a, b, circle.at)), circle.at) >= circle.radius)
        return straight;
    float const from = Yards(a, circle.at);
    float const to = Yards(b, circle.at);
    float const between =
        std::acos(std::clamp((from * from + to * to - straight * straight) / (2.0f * from * to), -1.0f, 1.0f));
    float const arc =
        between - std::acos(std::min(1.0f, circle.radius / from)) - std::acos(std::min(1.0f, circle.radius / to));
    return std::sqrt(from * from - circle.radius * circle.radius) + std::sqrt(to * to - circle.radius * circle.radius) +
           circle.radius * std::max(0.0f, arc);
}

// The length of the way a grid finds from the bot's place outside every circle, each where it is when the bot gets
// there: to the walk's end or, with `sight` and an end beyond it, out of sight. NO_WAY without one
float GridWay(World const& w, Spot const& bot, float speed, float cell, float reach, bool sight)
{
    struct Node
    {
        float yards;
        int at;
        bool operator<(Node const& other) const { return yards > other.yards; }
    };
    constexpr std::array<std::array<int, 2>, 16> SIDES{{{1, 0},
                                                        {-1, 0},
                                                        {0, 1},
                                                        {0, -1},
                                                        {1, 1},
                                                        {-1, -1},
                                                        {1, -1},
                                                        {-1, 1},
                                                        {2, 1},
                                                        {-2, -1},
                                                        {2, -1},
                                                        {-2, 1},
                                                        {1, 2},
                                                        {-1, -2},
                                                        {1, -2},
                                                        {-1, 2}}};
    int const half = static_cast<int>(reach / cell) + 1;
    int const wide = 2 * half + 1;
    float const straight = Yards(bot, w.goal);
    bool const far = sight && straight > reach;
    Spot const ahead{(w.goal.x - bot.x) / straight, (w.goal.y - bot.y) / straight, 0.0f};
    auto const spotOf = [&](int at)
    {
        float const x = static_cast<float>(at / wide - half) * cell;
        float const y = static_cast<float>(at % wide - half) * cell;
        return Spot{bot.x + ahead.x * x - ahead.y * y, bot.y + ahead.y * x + ahead.x * y, 0.0f};
    };
    auto const shut = [&](Spot const& spot, float yards)
    {
        return std::any_of(w.circles.begin(), w.circles.end(), [&](Circle const& c)
                           { return Yards(CreatureAt(c, yards / speed), spot) < c.radius + CELL_MARGIN_YARDS; });
    };
    std::vector<float> least(static_cast<std::size_t>(wide) * wide, NO_WAY);
    std::priority_queue<Node> queue;
    queue.push({0.0f, half * wide + half});
    least[half * wide + half] = 0.0f;
    while (!queue.empty())
    {
        Node const node = queue.top();
        queue.pop();
        if (node.yards > least[node.at])
            continue;
        Spot const at = spotOf(node.at);
        float const left = Yards(at, w.goal);
        if (far ? Yards(at, bot) > reach - 1.5f * cell : left <= cell && w.Reach(at, w.goal) >= left)
            return node.yards + (far ? 0.0f : left);
        for (auto const& side : SIDES)
        {
            int const a = node.at / wide + side[0];
            int const b = node.at % wide + side[1];
            if (a < 0 || b < 0 || a >= wide || b >= wide)
                continue;
            int const next = a * wide + b;
            Spot const to = spotOf(next);
            float const yards = node.yards + Yards(at, to);
            if (yards >= least[next] || Yards(to, bot) > reach || shut(to, yards) ||
                shut(Between(at, to, 0.5f), (node.yards + yards) * 0.5f) || w.Reach(at, to) < Yards(at, to))
                continue;
            least[next] = yards;
            queue.push({yards, next});
        }
    }
    return NO_WAY;
}

Spot PlaceOn(Way const& way, float yards)
{
    for (std::size_t i = 0; i + 1 < way.count; ++i)
    {
        float const length = Yards(way.points[i], way.points[i + 1]);
        if (yards < length)
            return Between(way.points[i], way.points[i + 1], yards / length);
        yards -= length;
    }
    return way.points[way.count - 1];
}

struct WideTally
{
    int walks = 0;
    int arrived = 0;
    int none = 0;    // walks with an answer that there is no way
    int missed = 0;  // walks with one where the grid finds a way
    int cut = 0;     // walks with a search cut short
    int row = 0;     // the most answers without a way in a row where the grid finds one
    int back = 0;    // walks that come back to a place
    int longer = 0;  // walks over WAY_SHARE
    double share = 0.0;
    float most = 0.0f;

    void Add(WideTally const& other)
    {
        walks += other.walks;
        arrived += other.arrived;
        none += other.none;
        missed += other.missed;
        cut += other.cut;
        row = std::max(row, other.row);
        back += other.back;
        longer += other.longer;
        share += other.share;
        most = std::max(most, other.most);
    }
};

void WideWalk(Dice& dice, Wide const& wide, float radius, float aside, float speed, WideTally& sum)
{
    constexpr float LONGEST = 6.0f;  // times the straight line
    constexpr float ASK_SECONDS = static_cast<float>(ASK_MS) / 1000.0f;
    WideWorld made = MakeWide(dice, wide, radius, aside, speed);
    World& w = made.w;
    Circle& player = made.player;
    Walker walker(w);
    walker.speed = speed;
    float const straight = Yards(walker.bot, w.goal);
    // Of a player that moves, from where it is first seen on, by the grid. None: no way keeps clear of it, and none
    // counts
    float shortest = wide.motion == Motion::Stands ? ShortestRound(walker.bot, w.goal, player) : NO_WAY;
    float before = 0.0f;  // the yards until then
    float unseen = FORGOTTEN_SECONDS;
    float walked = 0.0f;
    bool none = false;
    bool missed = false;
    bool cut = false;
    int row = 0;
    bool back = false;
    std::vector<Spot> trail{walker.bot};
    int const steps = static_cast<int>(LONGEST * straight / (speed * ASK_SECONDS));
    // Until the player comes into sight in the next seconds; the walk asks at once then
    auto const until = [&](Way const& way)
    {
        constexpr float LOOK_SECONDS = 0.25f;
        float seconds = LOOK_SECONDS;
        for (; unseen >= FORGOTTEN_SECONDS && seconds < ASK_SECONDS; seconds += LOOK_SECONDS)
        {
            Spot const player2{player.at.x + made.velocity.x * seconds, player.at.y + made.velocity.y * seconds, 0.0f};
            if (Yards(PlaceOn(way, speed * seconds), player2) <= SEEN_YARDS)
                return seconds;
        }
        return ASK_SECONDS;
    };
    for (int step = 0; step < steps && Yards(walker.bot, w.goal) > 1.0f; ++step)
    {
        w.circles.clear();
        if (unseen < FORGOTTEN_SECONDS)
        {
            // As WalkChoiceRules::MovesOn gives it: at its velocity for as long as the bot needs for the rest
            player.aheadCount = made.velocity.x != 0.0f || made.velocity.y != 0.0f ? 1 : 0;
            float const seconds = std::max(60.0f, Yards(walker.bot, w.goal)) / speed;
            player.ahead[0] = {player.at.x + made.velocity.x * seconds, player.at.y + made.velocity.y * seconds, 0.0f};
            player.aheadSeconds[0] = seconds;
            w.circles.push_back(player);
            if (shortest == NO_WAY && walker.known.empty())
            {
                shortest = GridWay(w, walker.bot, speed, 2.0f, 1.3f * straight, false);
                before = walked;
            }
        }
        walker.players = static_cast<std::uint32_t>(w.circles.size());
        Answer const answer = walker.Ask();
        CheckAnswer(walker, answer, false);
        float const seconds = Found(answer) ? until(answer.way) : ASK_SECONDS;
        if (Found(answer))
            walked += walker.Go(answer.way, speed * seconds);
        none = none || answer.result == Result::None;
        cut = cut || answer.result == Result::Bounds;
        bool const leads = !Found(answer) && GridWay(w, walker.bot, speed, 1.0f, 60.0f, true) < NO_WAY;
        missed = missed || (leads && answer.result == Result::None);
        row = leads ? row + 1 : 0;
        sum.row = std::max(sum.row, row);
        player.at.x += made.velocity.x * seconds;
        player.at.y += made.velocity.y * seconds;
        unseen = Yards(player.at, walker.bot) <= SEEN_YARDS ? 0.0f : unseen + seconds;
        for (std::size_t i = 0; i + 3 < trail.size() && Found(answer); ++i)
            back = back || Yards(trail[i], walker.bot) < 7.0f;
        trail.push_back(walker.bot);
    }
    float const share = shortest < NO_WAY ? (walked - before) / shortest : 1.0f;
    ++sum.walks;
    sum.arrived += Yards(walker.bot, w.goal) <= 1.0f;
    sum.none += none;
    sum.missed += missed;
    sum.cut += cut;
    sum.back += back;
    sum.longer += share > WAY_SHARE;
    sum.share += share;
    sum.most = std::max(sum.most, share);
}

// W11. `moves`: only the players that move
void WideCircles(int worlds, bool moves)
{
    constexpr int ROW_MOST = 3;  // searches cut short one after the other: each goes on where the last one ended
    Dice dice{std::mt19937(seed + 2)};
    Tally const own = tally;
    WideTally moving;
    for (Wide const& wide :
         {Wide{"open ground"}, Wide{"a wall", Terrain::Wall}, Wide{"a bay", Terrain::Bay},
          Wide{"it walks ahead", Terrain::Open, Motion::Ahead}, Wide{"it comes on", Terrain::Open, Motion::On},
          Wide{"it crosses", Terrain::Open, Motion::Crosses}})
    {
        if (moves && wide.motion == Motion::Stands)
            continue;
        WideTally all;
        for (float const speed : WIDE_SPEEDS)
            for (float const radius : WIDE_RADII)
            {
                WideTally sum;
                for (float const aside : WIDE_ASIDE)
                    for (world = 0; world < worlds; ++world)
                        WideWalk(dice, wide, radius, aside, speed, sum);
                all.Add(sum);
                if (!quiet)
                    std::printf(
                        "wide, %s, %.0f yd a second, circle %.1f yd: %d of %d arrived, %d none, %d of them where the "
                        "grid finds a way, %d cut short, %d in a row, %d came back, %d over %.2f; the way %.2f of the "
                        "shortest, at most %.2f\n",
                        wide.name, speed, radius, sum.arrived, sum.walks, sum.none, sum.missed, sum.cut, sum.row,
                        sum.back, sum.longer, WAY_SHARE, sum.share / sum.walks, sum.most);
            }
        if (wide.motion != Motion::Stands)
        {
            moving.Add(all);
            continue;
        }
        Check(11, !all.missed && all.row <= ROW_MOST, "a walk stands beside a wide circle where the grid finds a way",
              static_cast<float>(all.missed), static_cast<float>(all.row));
        // Asked every 2 s and with the source never given back; the walk's own looks and patience are K7's
        Check(11,
              wide.terrain == Terrain::Open ? all.arrived == all.walks : !TooMany(all.walks - all.arrived, all.walks),
              "walks round a wide circle do not arrive", static_cast<float>(all.arrived));
        if (wide.terrain != Terrain::Open)
            continue;
        Check(11, !all.none && !all.cut, "no way round a wide circle on open ground", static_cast<float>(all.none));
        Check(11, !TooMany(all.back, all.walks), "walks round a wide circle come back", static_cast<float>(all.back));
        Check(11, !all.longer, "a way round a wide circle is over its share", all.most);
    }
    // One that moves: nobody gets out of the way of a faster one, and one that ends at the walk's end shuts it
    Check(11, moving.arrived == moving.walks, "walks round a player that moves do not arrive",
          static_cast<float>(moving.arrived));
    Check(11, !TooMany(moving.missed, moving.walks), "no way round a player that moves where the grid finds one",
          static_cast<float>(moving.missed));
    Check(11, !TooMany(moving.back, moving.walks), "walks round a player that moves come back",
          static_cast<float>(moving.back));
    Check(11, !TooMany(moving.longer, moving.walks), "ways round a player that moves are over their share",
          static_cast<float>(moving.longer));

    // What W1 to W10 say of these ways counts here
    Tally const now = tally;
    tally = own;
    tally.passed[11] = now.passed[11];
    tally.failed[11] = now.failed[11];
    for (int i = 1; i < INVARIANTS; ++i)
    {
        tally.passed[11] += now.passed[i] - own.passed[i];
        tally.failed[11] += now.failed[i] - own.failed[i];
    }
}

void PlayersThatMove() { WideCircles(WIDE_WORLDS, true); }

struct MutantRow
{
    Mutant mutant;
    char const* rule;
    int invariant;
    void (*drawn)() = nullptr;  // the world made by hand that catches it by itself; else the made-up ones do
};

constexpr std::array<MutantRow, 33> MUTANTS{{
    {Mutant::CirclesStandStill, "takes a creature on a path where it stands now", 1},
    {Mutant::NoGround, "asks no ground", 2},
    {Mutant::ClearRouteSearched, "searches a way where the route is clear", 3},
    {Mutant::KeptFromItsStart, "walks a kept way from its start again", 4},
    {Mutant::NothingKept, "keeps no way between two questions", 5, SwayingCreature},
    {Mutant::KeptToItsJoin, "forgets a kept way's part on the route", 4, NarrowGap},
    {Mutant::GuessReplacesGuess, "gives up a guess for another guess", 4, TwoPockets},
    {Mutant::ExitByTheStep, "prices the way out of a circle by the step", 1, WayOut},
    {Mutant::ExitFightFree, "takes a fight at the end of the step out of a circle for free", 1, FightOutside},
    {Mutant::ExitFightTwice, "pays a fight beside the way out of a circle twice", 1, FightOutside},
    {Mutant::OneSearch, "gives up at the first wall", 6},
    {Mutant::NoBounds, "searches on without the bounds", 7},
    {Mutant::EndKeepsMargin, "holds the walk's end to 3 yd", 8},
    {Mutant::UnseenBarsTheEnd, "ends no way in a circle not seen", 8, EndUnseen},
    {Mutant::TwoFightsAtOnce, "goes from one fight's circle into another's", 9},
    {Mutant::BandExact, "takes a height band as it is on the lattice's heights", 1},
    {Mutant::AnswersForgotten, "asks the ground the same again at the next question", 7, CutShort},
    {Mutant::RouteStepsForgotten, "asks a closed step to the route again at the next question", 7, LearnsWhereItStands},
    {Mutant::ElsewhereForgotten, "forgets a kept answer from another place at the next question", 7,
     LearnsWhereItStands},
    {Mutant::EndOutsideFights, "ends no way in the circle of a creature to fight", 9, EndInFights},
    {Mutant::EndInTwoFights, "ends a way in two creatures' circles", 9, EndInFights},
    {Mutant::BandAtTheCells, "holds a step to be open when its two cells are", 6, BandsOnHills},
    {Mutant::NextFightAtTheCells, "steps from one fight's cell to another's through both", 6, NextFightBetweenCells},
    {Mutant::NoStepOffTheWall, "takes a step away from a wall for one through it", 11, BesideAWall},
    {Mutant::BesideInTheCellsAlone, "draws a straight piece within a yard of a second fight", 9, BesideTwoFights},
    {Mutant::RouteLeftOut, "never walks the route's own points", 6, NarrowPassage},
    {Mutant::PointStepsForgotten, "forgets that a step from a point of the route fell short", 6, NarrowPassage},
    {Mutant::TurnsAtTheBot, "turns at a point the walk counts as passed", 2, TurnBesideTheBot},
    {Mutant::TurnsAtTheBot, "walks to a corner of the route the walk counts as passed", 2, CornerAtTheBot},
    {Mutant::NoRim, "prices every yard alike, near a circle or not", 10, GroupBeside},
    {Mutant::GuessThroughThePlayer, "guesses the rest straight through a player's circle", 11, PlayersThatMove},
    {Mutant::AnswersLeftWithTheFloor, "forgets what the ground answered with the bot's floor", 7, KeptOverANewFloor},
    {Mutant::WetIsGround, "takes wet ground for ground in a dry walk", 2, WetStripCase},
}};
}  // namespace

int main(int argc, char** argv)
{
    if (argc > 1)
        seed = static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10));
    All(WORLDS);
    WideCircles(WIDE_WORLDS, false);
    for (int i = 1; i <= INVARIANTS; ++i)
        std::printf("W%d: %ld checks passed, %ld failed\n", i, tally.passed[i], tally.failed[i]);
    Tally const real = tally;
    long failed = 0;
    long passed = 0;
    for (int i = 1; i <= INVARIANTS; ++i)
    {
        failed += real.failed[i];
        passed += real.passed[i];
        if (!real.passed[i])
        {
            std::printf("FAILED W%d: no check of its own\n", i);
            ++failed;
        }
    }
    if (argc > 1)
    {
        std::printf("way-round, seed %u: %ld passed, %ld failed\n", seed, passed, failed);
        return failed ? 1 : 0;
    }
    quiet = true;
    for (MutantRow const& row : MUTANTS)
    {
        tally = {};
        mutant = row.mutant;
        if (row.drawn)
            row.drawn();
        else
            All(WORLDS / 4);
        mutant = Mutant::None;
        bool const caught = tally.failed[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by W%d (%ld)\n", row.rule, caught ? "caught" : "NOT caught", row.invariant,
                    tally.failed[row.invariant]);
        ++(caught ? passed : failed);
    }
    Timing();
    std::printf("way-round: %ld passed, %ld failed\n", passed, failed);
    return failed ? 1 : 0;
}
