/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

#ifndef _PLAYERBOT_WAYROUNDRULES_H
#define _PLAYERBOT_WAYROUNDRULES_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

// The way round (awareness-supervised INTERFACE.md §1): the cheapest way over the floor in sight that keeps out of the
// notice circles. Game-free, std only, no allocation, for the selftest (tests/way-round-selftest.cpp). The caller
// keeps a Floor and a Walk with each walk; one Scratch per thread is enough.
namespace WayRoundRules
{
constexpr std::uint32_t ASK_MS = 2000;       // between two questions
constexpr float MEET_YARDS = 3.0f;           // a circle meets the route: its radius and the layer's margin
constexpr float LEAVE_YARDS = 10.0f;         // the walk source is given back: no circle this near to the route
constexpr float FLOOR_STEP_YARDS = 4.0f;     // the floor's lattice; its points lie at whole multiples of it
constexpr float FLOOR_RADIUS_YARDS = 75.0f;  // the floor's disc
constexpr float FLOOR_MOVE_YARDS = 15.0f;    // the bot is this far from the disc's middle: ask the floor again
constexpr float EDGE_YARDS = 10.0f;          // a yard this far outside every circle costs 1
constexpr float EDGE_WEIGHT = 3.0f;          // added at the rim of a circle
constexpr float CELL_MARGIN_YARDS = 1.0f;    // a shut circle has no cells inside its radius and this
constexpr float BAND_MARGIN_YARDS = 1.0f;  // the way's heights come from the lattice: a height band is this much wider
constexpr float INSIDE_PRICE = 1000.0f;    // a yard inside a shut circle, only for a bot that starts there
constexpr float CLIMB = 1.2f;              // the height difference of two joined cells for each yard between them
constexpr float DRAW_YARDS = 25.0f;        // the longest straight piece that replaces cells
constexpr float GROUND_AHEAD_YARDS = 40.0f;  // the pieces up to here ask the ground
constexpr float REACH_SLACK_YARDS = 0.01f;   // a ground answer this much short still passes, as in the layer
constexpr float SAME_WALL_YARDS = 1.0f;      // a step this near to where the ground ended meets the same wall ...
constexpr float SAME_WALL_COSINE = 0.7f;     // ... when it goes the same way, within an eighth turn
constexpr float ONE_WALL_YARDS = 12.0f;      // two places this near where the ground ended are one wall ...
constexpr float WALL_ON_YARDS = 8.0f;        // ... that goes on this far past both
constexpr float LOOK_SINE = 0.35f;           // the look beside a piece that fell short turns by this, 20 degrees
constexpr float JOIN_YARDS = 6.0f;           // the bot and a route point join the cells this near
constexpr float SAME_PLACE_YARDS = 0.5f;     // two points this near are one
constexpr float SAME_GOAL_YARDS = 3.0f;      // the walk's end moved more: another walk, no kept way
constexpr float KEPT_ROUTE_YARDS = 2.0f;     // a kept way's end this near to the route is on it
constexpr float COST_SLACK = 0.001f;         // rounding between two sums of one way

constexpr std::size_t CIRCLES_MAX = 32;
constexpr std::size_t AHEAD_MAX = 3;
constexpr std::size_t ROUTE_MAX = 64;
constexpr std::size_t WAY_MAX = 128;
constexpr std::size_t CELLS_MAX = 2048;
constexpr std::size_t SEARCHES_MAX = 4;
constexpr std::size_t QUESTIONS_MAX = 12;
constexpr std::size_t QUESTIONS_KEPT = 5;  // not spent on looks beside: the next ways need them
constexpr std::size_t ASKED_MAX = 64;      // ground answers kept with the floor, the oldest go first

constexpr float NO_WAY = std::numeric_limits<float>::infinity();
constexpr float NO_BAND = 1.0e9f;
constexpr std::int8_t NO_CIRCLE = -1;

#ifdef WAY_ROUND_RULES_MUTANTS
// The selftest's wrong rules, one for each invariant; none of it exists outside the test's build
enum class Mutant : std::uint8_t
{
    None,
    CirclesStandStill,
    NoGround,
    ClearRouteSearched,
    KeptFromItsStart,
    KeptToItsJoin,
    NothingKept,
    GuessReplacesGuess,
    ExitByTheStep,
    ExitFightFree,
    ExitFightTwice,
    OneSearch,
    NoBounds,
    EndKeepsMargin,
    TwoFightsAtOnce,
    BandExact,
    AnswersForgotten,
    EndOutsideFights,
    EndInTwoFights,
    BandAtTheCells
};
inline Mutant mutant = Mutant::None;
inline bool keptShort = false;  // a kept answer that fell short was used: the caller's ground was not asked
inline bool Is(Mutant one) { return mutant == one; }
#endif

struct Spot
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    bool operator==(Spot const&) const = default;
};

inline float Yards(Spot const& a, Spot const& b) { return std::hypot(a.x - b.x, a.y - b.y); }
// With the height, for a way that passes above itself
inline float Apart(Spot const& a, Spot const& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

inline Spot Between(Spot const& a, Spot const& b, float share)
{
    return {a.x + (b.x - a.x) * share, a.y + (b.y - a.y) * share, a.z + (b.z - a.z) * share};
}

// The place on the piece from a to b that is nearest to p, as a share of the piece
inline float ShareNearest(Spot const& a, Spot const& b, Spot const& p)
{
    float const dx = b.x - a.x;
    float const dy = b.y - a.y;
    float const length2 = dx * dx + dy * dy;
    return length2 > 0.0f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length2, 0.0f, 1.0f) : 0.0f;
}

enum class Entry : std::uint8_t
{
    Shut,   // no way enters it
    Fight,  // it costs fightSeconds to enter
    Unseen  // the bot does not see the creature now: inside costs as the rim does
};

struct Circle
{
    std::uint64_t id = 0;
    Spot at;
    float radius = 0.0f;
    float bandYards = NO_BAND;
    Entry entry = Entry::Shut;
    float fightSeconds = 0.0f;
    // A creature on a path: its places ahead and when it is there, in rising order
    std::uint8_t aheadCount = 0;
    std::array<Spot, AHEAD_MAX> ahead{};
    std::array<float, AHEAD_MAX> aheadSeconds{};
};

// Where the creature is after `seconds`; past the last stored time, its last stored place
inline Spot PlaceAt(Circle const& circle, float seconds)
{
#ifdef WAY_ROUND_RULES_MUTANTS
    if (Is(Mutant::CirclesStandStill))
        return circle.at;
#endif
    Spot from = circle.at;
    float since = 0.0f;
    for (std::size_t i = 0; i < circle.aheadCount; ++i)
    {
        float const until = circle.aheadSeconds[i];
        if (seconds < until)
            return Between(from, circle.ahead[i], (seconds - since) / (until - since));
        from = circle.ahead[i];
        since = until;
    }
    return from;
}

// The distance outside the circle after `seconds`; NO_WAY outside its height band and the margin
inline float EdgeAt(Circle const& circle, Spot const& spot, float seconds)
{
    Spot const at = PlaceAt(circle, seconds);
    float margin = BAND_MARGIN_YARDS;
#ifdef WAY_ROUND_RULES_MUTANTS
    if (Is(Mutant::BandExact))
        margin = 0.0f;
#endif
    if (std::abs(at.z - spot.z) > circle.bandYards + margin)
        return NO_WAY;
    return Yards(at, spot) - circle.radius;
}

inline float PriceOf(float edge) { return 1.0f + EDGE_WEIGHT * (1.0f - std::clamp(edge / EDGE_YARDS, 0.0f, 1.0f)); }

// The numbers the harness may change (INTERFACE.md §1, *try*)
struct Numbers
{
    float sightYards = 60.0f;
    float keptShare = 0.85f;  // a new way replaces the kept one below this share of its cost
    float rim = 1.25f;        // a yard of ground not seen, on the straight line
};

struct Input
{
    Spot bot;
    float speed = 7.0f;
    Spot goal;  // the walk's own end
    // The rest of the route: the bot's place, then its points. final: the last one is the goal
    Spot const* route = nullptr;
    std::size_t routeCount = 0;
    bool final = true;
    Circle const* circles = nullptr;
    std::size_t circleCount = 0;
    Numbers numbers;
};

struct FloorPoint
{
    Spot at;
    std::uint32_t piece = 0;  // the piece of floor it lies on
};

constexpr std::uint16_t NO_CELL = 0xFFFF;
constexpr int FLOOR_HALF = static_cast<int>(FLOOR_RADIUS_YARDS / FLOOR_STEP_YARDS) + 1;
constexpr int FLOOR_SIDE = 2 * FLOOR_HALF + 1;

// The 8 neighbours; the one opposite to direction d is d ^ 1
constexpr std::array<std::array<int, 2>, 8> NEIGHBOURS{
    {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, -1}, {1, -1}, {-1, 1}}};

// A ground question and its answer: how many yards of the straight line have floor
struct Asked
{
    Spot from;
    Spot to;
    float reached = 0.0f;
};

// The floor of one disc as cells joined to their neighbours. A closed step stays closed as long as the floor is kept,
// and so do the ground's answers: a question from the same place goes on where the last one was cut short
struct Floor
{
    Spot middle;
    int midI = 0;
    int midJ = 0;
    std::size_t count = 0;
    bool full = false;  // more points than cells
    std::array<FloorPoint, CELLS_MAX> cells{};
    std::array<std::uint16_t, CELLS_MAX> next{};  // the next storey over the same lattice point
    std::array<std::uint16_t, FLOOR_SIDE * FLOOR_SIDE> first{};
    std::array<std::array<std::uint16_t, 8>, CELLS_MAX> joined{};
    std::array<Asked, ASKED_MAX> asked{};
    std::size_t askedCount = 0;  // may pass ASKED_MAX: the next one's place is the rest
    Spot askedAt;                // the bot's place at the last question, and the first answer since it stands there
    std::size_t askedHere = 0;

    std::uint16_t FirstAt(int i, int j) const
    {
        int const a = i - midI + FLOOR_HALF;
        int const b = j - midJ + FLOOR_HALF;
        return a < 0 || b < 0 || a >= FLOOR_SIDE || b >= FLOOR_SIDE ? NO_CELL : first[a * FLOOR_SIDE + b];
    }

    static int Index(float v) { return static_cast<int>(std::lround(v / FLOOR_STEP_YARDS)); }

    // The cell at the lattice point nearest to the spot, on the storey nearest to its height
    std::uint16_t CellAt(Spot const& spot) const
    {
        std::uint16_t best = NO_CELL;
        float least = CLIMB * FLOOR_STEP_YARDS;
        for (std::uint16_t c = FirstAt(Index(spot.x), Index(spot.y)); c != NO_CELL; c = next[c])
            if (float const off = std::abs(cells[c].at.z - spot.z); off <= least)
            {
                least = off;
                best = c;
            }
        return best;
    }

    void Build(Spot const& around, FloorPoint const* points, std::size_t pointCount)
    {
        middle = around;
        midI = Index(around.x);
        midJ = Index(around.y);
        count = 0;
        full = false;
        askedCount = askedHere = 0;
        first.fill(NO_CELL);
        for (std::size_t p = 0; p < pointCount; ++p)
        {
            int const a = Index(points[p].at.x) - midI + FLOOR_HALF;
            int const b = Index(points[p].at.y) - midJ + FLOOR_HALF;
            if (a < 0 || b < 0 || a >= FLOOR_SIDE || b >= FLOOR_SIDE)
                continue;
            if (count == CELLS_MAX)
            {
                full = true;
                break;
            }
            std::uint16_t const cell = static_cast<std::uint16_t>(count++);
            cells[cell] = points[p];
            next[cell] = first[a * FLOOR_SIDE + b];
            first[a * FLOOR_SIDE + b] = cell;
        }
        for (std::size_t c = 0; c < count; ++c)
            for (std::size_t d = 0; d < NEIGHBOURS.size(); ++d)
                joined[c][d] = Joined(cells[c], NEIGHBOURS[d]);
    }

    void Close(std::uint16_t a, std::uint16_t b)
    {
        for (std::size_t d = 0; d < NEIGHBOURS.size(); ++d)
        {
            if (joined[a][d] == b)
                joined[a][d] = NO_CELL;
            if (joined[b][d] == a)
                joined[b][d] = NO_CELL;
        }
    }

private:
    std::uint16_t Joined(FloorPoint const& from, std::array<int, 2> const& side) const
    {
        std::uint16_t best = NO_CELL;
        float least = CLIMB * FLOOR_STEP_YARDS * std::hypot(static_cast<float>(side[0]), static_cast<float>(side[1]));
        for (std::uint16_t c = FirstAt(Index(from.at.x) + side[0], Index(from.at.y) + side[1]); c != NO_CELL;
             c = next[c])
        {
            float const climb = std::abs(cells[c].at.z - from.at.z);
            if (cells[c].piece != from.piece || climb > least)
                continue;
            least = climb;
            best = c;
        }
        return best;
    }
};

struct Way
{
    std::array<Spot, WAY_MAX> points{};  // the bot's place first
    std::size_t count = 0;
    std::size_t joins = 0;  // the first point on the route; count when the way ends at the rim of the sight
};

// The way that is walked, kept between two questions; empty when the walk source is given back
struct Walk
{
    Way way;
    Spot goal;
    bool has = false;
    // The circles counted at the last question. One that was in sight counts as long as the caller gives it: forgotten
    // a few yards back, it would send the bot to and fro
    std::array<std::uint64_t, CIRCLES_MAX> counted{};
    std::size_t countedCount = 0;
};

enum class Result : std::uint8_t
{
    Clear,  // the route meets no circle: the way is the route
    Round,
    None,   // the search finds no way
    Bounds  // no way within the searches and the ground questions
};

struct Answer
{
    Result result = Result::None;
    Way way;
    float cost = NO_WAY;                         // to the walk's end, in yards
    float seconds = 0.0f;                        // the way's length at the bot's speed
    Spot aim;                                    // the way's next point, at most DRAW_YARDS ahead
    bool kept = false;                           // the way walked before
    std::int8_t enters = NO_CIRCLE;              // the first circle to fight that the way enters
    std::uint32_t shuts = 0;                     // bit i: circle i is shut and the route enters it
    std::array<float, CIRCLES_MAX> leastEdge{};  // to each circle along the way in sight
    std::uint8_t searches = 0;
    std::uint8_t questions = 0;
};

// True when a circle and `margin` lie on the first `within` yards of the route; the walk source starts with MEET_YARDS
// and ends without LEAVE_YARDS, both within the sight. among: bit i for circle i
inline bool Meets(Input const& in, float margin, float within, std::uint32_t among = 0xFFFFFFFFu)
{
    float yards = 0.0f;
    for (std::size_t i = 0; i + 1 < in.routeCount && yards < within; ++i)
    {
        float const length = Yards(in.route[i], in.route[i + 1]);
        int const steps = std::max(1, static_cast<int>(std::ceil(length)));
        for (int k = 0; k <= steps; ++k)
        {
            float const share = static_cast<float>(k) / static_cast<float>(steps);
            float const along = yards + length * share;
            if (along > within)
                break;
            Spot const spot = Between(in.route[i], in.route[i + 1], share);
            for (std::size_t c = 0; c < std::min(in.circleCount, CIRCLES_MAX); ++c)
                if ((among >> c & 1u) && EdgeAt(in.circles[c], spot, along / in.speed) < margin)
                    return true;
        }
        yards += length;
    }
    return false;
}

// Out of sight, a circle is no part of the question
inline bool InSight(Input const& in, Circle const& circle)
{
    return Yards(circle.at, in.bot) - circle.radius < in.numbers.sightYards;
}

constexpr std::uint16_t START = CELLS_MAX;         // the bot's own place in the search
constexpr std::uint16_t ON_ROUTE = CELLS_MAX + 1;  // route sample i is ON_ROUTE + i
constexpr std::size_t SAMPLES_MAX = 192;
constexpr std::size_t CHAIN_MAX = 1024;

struct ChainPoint
{
    Spot at;
    std::uint16_t node = NO_CELL;  // a cell, START, a route sample, or NO_CELL for a point of a kept way
};

struct Chain
{
    std::array<ChainPoint, CHAIN_MAX> points{};
    std::size_t count = 0;
    std::size_t joins = 0;
    float beyond = 0.0f;  // the cost past the last point
    bool ok = false;

    void Clear()
    {
        count = 0;
        beyond = 0.0f;
        ok = false;
    }

    bool Add(Spot const& at, std::uint16_t node)
    {
        if (count == CHAIN_MAX)
            return false;
        points[count++] = {at, node};
        return true;
    }
};

struct Scratch
{
    struct Queued
    {
        float cost;
        std::uint16_t node;
    };
    struct Sample
    {
        Spot at;
        float along = 0.0f;
        float rest = NO_WAY;  // the static cost from here to the walk's end
        bool end = false;
    };
    struct Link
    {
        std::uint16_t sample;
        std::uint16_t next;
    };
    struct End
    {
        Spot at;
        Spot from;
        Spot to;
    };

    std::array<float, CELLS_MAX + 1> cost{};
    std::array<float, CELLS_MAX + 1> yards{};
    std::array<float, CELLS_MAX + 1> price{};
    std::array<std::uint16_t, CELLS_MAX + 1> from{};
    std::array<std::uint32_t, CELLS_MAX + 1> shut{};
    std::array<std::uint32_t, CELLS_MAX + 1> fight{};
    std::array<bool, CELLS_MAX + 1> settled{};
    // What the circles that stand still make of each cell, and which moving ones come near it
    std::array<float, CELLS_MAX> stillEdge{};
    std::array<std::uint32_t, CELLS_MAX> stillShut{};
    std::array<std::uint32_t, CELLS_MAX> stillFight{};
    std::array<std::uint32_t, CELLS_MAX> moving{};
    // Whether the cell lies above or below a circle that stands still: a step from it may cross into the height band
    std::array<bool, CELLS_MAX> offBand{};
    std::array<std::uint16_t, CELLS_MAX> links{};
    std::array<Link, SAMPLES_MAX * 16> linkPool{};
    std::array<Queued, CELLS_MAX * 8 + 64> queue{};
    std::array<Sample, SAMPLES_MAX> samples{};
    std::array<std::array<std::uint16_t, 2>, QUESTIONS_MAX * 2> barred{};
    std::array<End, QUESTIONS_MAX * 2> ends{};
    std::array<std::array<Spot, 2>, QUESTIONS_MAX * 4> walls{};
    Chain found;
    Chain kept;
    Chain extension;
};

template <class Ground>
class Asker
{
public:
    // ground(from, to): how many yards of the straight line from `from` to `to` have floor
    Asker(Input const& in, Floor& floor, Scratch& scratch, Ground& ground)
        : _in(in), _floor(floor), _s(scratch), _ground(ground), _circleCount(std::min(in.circleCount, CIRCLES_MAX))
    {
    }

    Answer Ask(Walk& walk)
    {
        Answer answer;
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::AnswersForgotten))
            _floor.askedCount = 0;
#endif
        Circles(walk);
        Samples();
        for (std::size_t i = 0; i < _sampleCount; ++i)
            answer.shuts |= ShutOn(_s.samples[i]);

        bool const clear = !Meets(_in, MEET_YARDS, NO_WAY, _active) && !SearchesClear();
        bool const has = walk.has && Yards(walk.goal, _in.goal) <= SAME_GOAL_YARDS && KeepsAny();
        if (clear && !has)
        {
            RouteChain(_s.found);
            if (Draw(_s.found, false, true) == Drawn::Passed)
            {
                Finish(answer, walk, Result::Clear, _drawn, _drawnCost);
                return answer;
            }
            _s.found.ok = false;
        }

        Cells();
        GoOn();
        float keptCost = NO_WAY;
        if (has)
        {
            Kept(walk.way);
            if (_s.kept.ok && DrawTight(_s.kept, false) == Drawn::Passed)
                keptCost = _drawnCost;
        }

        Result result = Result::Bounds;
        while (_searches < SearchesMost())
        {
            bool const route = clear && has && !_routeFailed;
            if (route)
                RouteChain(_s.found);
            else
                Search(_s.found, _in.bot, 0.0f);
            float cost = NO_WAY;
            if (_s.found.ok && (route ? Draw(_s.found, false, false) : DrawTight(_s.found, false)) == Drawn::Passed)
                cost = _drawnCost;
            // A way whose end is known is not given up for one that ends at the rim, whose rest is a guess
            bool const guess = _s.found.joins == _s.found.count && GuessWaits();
            if (keptCost < NO_WAY && (guess || !(cost < _in.numbers.keptShare * keptCost)))
            {
                if (TakeKept(answer, walk))
                    return answer;
                keptCost = NO_WAY;
                if (_questions >= QuestionsMost())
                    break;
            }
            if (cost == NO_WAY && _endCount)
            {
                // The walls are partly a guess: search again with the closed steps alone
                _endCount = _wallCount = 0;
                _guesses = false;
                continue;
            }
            if (cost == NO_WAY)
            {
                result = Result::None;
                break;
            }
            Drawn const drawn = route ? Draw(_s.found, false, true) : DrawTight(_s.found, true);
            if (drawn == Drawn::Passed)
            {
                Finish(answer, walk, Result::Round, _drawn, _drawnCost);
                return answer;
            }
            if (route)
            {
                _routeFailed = true;
                continue;
            }
            if (drawn == Drawn::NoMore)
                break;
        }
        if (keptCost < NO_WAY && TakeKept(answer, walk))
            return answer;
        answer.result = result;
        answer.searches = static_cast<std::uint8_t>(std::min<std::size_t>(_searches, 0xFF));
        answer.questions = static_cast<std::uint8_t>(std::min<std::size_t>(_questions, 0xFF));
        walk.has = false;
        return answer;
    }

private:
    enum class Drawn : std::uint8_t
    {
        Passed,
        Shut,       // a circle is on it
        FellShort,  // the ground ends a step: that step is closed now
        NoMore      // no question left
    };

    struct Priced
    {
        float cost = NO_WAY;
        bool ok = false;
        std::uint32_t fights = 0;  // whose circles it enters, in its cost
    };

    static bool SearchesClear()
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        return Is(Mutant::ClearRouteSearched);
#else
        return false;
#endif
    }

    // The walk's own end held to the margin of a return to the route
    static bool EndKeepsMargin()
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        return Is(Mutant::EndKeepsMargin);
#else
        return false;
#endif
    }

    static bool KeepsAny()
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        return !Is(Mutant::NothingKept);
#else
        return true;
#endif
    }

    // A kept way is priced with its part on the route, not only up to the place where it came back to it
    static bool KeepsWhole()
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        return !Is(Mutant::KeptToItsJoin);
#else
        return true;
#endif
    }

    // A way that ends at the rim replaces no kept way, not even one that ends there too
    bool GuessWaits() const
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        return !Is(Mutant::GuessReplacesGuess) || _s.kept.joins < _s.kept.count;
#else
        return true;
#endif
    }

    // A step that starts in a shut circle is priced yard by yard
    static bool ExitByTheYard()
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        return !Is(Mutant::ExitByTheStep);
#else
        return true;
#endif
    }

    static std::size_t SearchesMost()
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::OneSearch))
            return 1;
        if (Is(Mutant::NoBounds))
            return SEARCHES_MAX * 8;
#endif
        return SEARCHES_MAX;
    }

    static std::size_t QuestionsMost()
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::NoBounds))
            return QUESTIONS_MAX * 4;
#endif
        return QUESTIONS_MAX;
    }

    // The circles in sight, and a disc over all places of each
    void Circles(Walk& walk)
    {
        auto const counted = walk.counted;
        auto const countedEnd = counted.begin() + static_cast<std::ptrdiff_t>(walk.countedCount);
        walk.countedCount = 0;
        for (std::size_t c = 0; c < _circleCount; ++c)
        {
            Circle const& circle = _in.circles[c];
            Spot low = circle.at;
            Spot high = circle.at;
            for (std::size_t i = 0; i < circle.aheadCount; ++i)
            {
                low = {std::min(low.x, circle.ahead[i].x), std::min(low.y, circle.ahead[i].y), 0.0f};
                high = {std::max(high.x, circle.ahead[i].x), std::max(high.y, circle.ahead[i].y), 0.0f};
            }
            _about[c] = Between(low, high, 0.5f);
            _reach[c] = Yards(low, high) * 0.5f + circle.radius + EDGE_YARDS;
            if (!InSight(_in, circle) && std::find(counted.begin(), countedEnd, circle.id) == countedEnd)
                continue;
            walk.counted[walk.countedCount++] = circle.id;
            _active |= 1u << c;
            if (circle.aheadCount)
                _moving |= 1u << c;
        }
    }

    // The route as its points and points a cell apart between them; those in sight may end a way
    void Samples()
    {
        auto const add = [this](Spot const& at, float along)
        {
            if (_sampleCount == SAMPLES_MAX)
                return false;
            Scratch::Sample& sample = _s.samples[_sampleCount++];
            sample.at = at;
            sample.along = along;
            sample.rest = NO_WAY;
            sample.end = Yards(at, _in.bot) <= _in.numbers.sightYards;
            return true;
        };
        float along = 0.0f;
        bool whole = _in.routeCount > 0 && add(_in.route[0], 0.0f);
        for (std::size_t i = 0; i + 1 < _in.routeCount && whole; ++i)
        {
            float const length = Yards(_in.route[i], _in.route[i + 1]);
            if (length <= 0.0f)
                continue;
            int const steps = std::max(1, static_cast<int>(std::ceil(length / FLOOR_STEP_YARDS)));
            for (int k = 1; k <= steps && whole; ++k)
            {
                float const share = static_cast<float>(k) / static_cast<float>(steps);
                whole = add(Between(_in.route[i], _in.route[i + 1], share), along + length * share);
            }
            along += length;
        }
        if (!_sampleCount)
            return;
        Scratch::Sample& last = _s.samples[_sampleCount - 1];
        _beyondRoute = whole && _in.final ? 0.0f : _in.numbers.rim * Yards(last.at, _in.goal);
        last.rest = InShut(last.at, last.along) ? NO_WAY : _beyondRoute;
        std::uint32_t const still = _active & ~_moving;
        for (std::size_t i = _sampleCount - 1; i-- > 0;)
        {
            Scratch::Sample& sample = _s.samples[i];
            Scratch::Sample const& after = _s.samples[i + 1];
            if (after.rest == NO_WAY || InShut(sample.at, sample.along))
                continue;
            sample.rest = after.rest + Line(sample.at, after.at, sample.along, 0.0f, false, still).cost;
        }
    }

    // A standing shut circle has the spot, the bot's own excepted while it stands there
    bool InShut(Spot const& spot, float along) const
    {
        for (std::uint32_t left = _active & ~_moving; left; left &= left - 1)
        {
            Circle const& circle = _in.circles[Lowest(left)];
            if (circle.entry == Entry::Shut && EdgeAt(circle, spot, along / _in.speed) < 0.0f)
                return true;
        }
        return false;
    }

    std::uint32_t ShutOn(Scratch::Sample const& sample) const
    {
        std::uint32_t shuts = 0;
        for (std::uint32_t left = _active; left; left &= left - 1)
        {
            int const c = Lowest(left);
            if (_in.circles[c].entry == Entry::Shut &&
                EdgeAt(_in.circles[c], sample.at, sample.along / _in.speed) < CELL_MARGIN_YARDS)
                shuts |= 1u << c;
        }
        return shuts;
    }

    // How far a place where the way may end lies outside every circle. walkEnd: the walk's own end, which may lie in
    // the circle of one creature to fight, or within CELL_MARGIN_YARDS of it (AV.28)
    float EndEdge(Scratch::Sample const& sample, float yards, bool walkEnd) const
    {
        float edge = NO_WAY;
        float fight = NO_WAY;
        int fights = 0;
        for (std::uint32_t left = _active; left; left &= left - 1)
        {
            Circle const& circle = _in.circles[Lowest(left)];
            float const one = EdgeAt(circle, sample.at, yards / _in.speed);
            bool const spared = walkEnd && circle.entry == Entry::Fight && one < CELL_MARGIN_YARDS;
            fights += spared;
            float& least = spared ? fight : edge;
            least = std::min(least, one);
        }
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::EndOutsideFights))
            return std::min(edge, fight);
        if (Is(Mutant::EndInTwoFights))
            return edge;
#endif
        return fights > 1 ? std::min(edge, fight) : edge;
    }

    // The route's own cost from sample i, reached after `yards`
    float Rest(std::size_t i, float yards) const
    {
        if (!_moving || _s.samples[i].rest == NO_WAY)
            return _s.samples[i].rest;
        float cost = _beyondRoute;
        for (; i + 1 < _sampleCount; ++i)
        {
            Priced const piece = Line(_s.samples[i].at, _s.samples[i + 1].at, yards, 0.0f, false, _active);
            if (!piece.ok)
                return NO_WAY;
            cost += piece.cost;
            yards += _s.samples[i + 1].along - _s.samples[i].along;
        }
        return cost;
    }

    static int Lowest(std::uint32_t bits)
    {
        int n = 0;
        for (; !(bits & 1u); bits >>= 1)
            ++n;
        return n;
    }

    // What the standing circles make of the cells, and the cells near the route's samples
    void Cells()
    {
        for (std::size_t c = 0; c < _floor.count; ++c)
        {
            _s.stillEdge[c] = NO_WAY;
            _s.stillShut[c] = _s.stillFight[c] = _s.moving[c] = 0;
            _s.links[c] = NO_CELL;
            _s.offBand[c] = false;
        }
        for (std::uint32_t left = _active; left; left &= left - 1)
        {
            int const c = Lowest(left);
            Circle const& circle = _in.circles[c];
            std::uint32_t const bit = 1u << c;
            Near(_about[c], _reach[c],
                 [&](std::uint16_t cell)
                 {
                     if (_moving & bit)
                     {
                         _s.moving[cell] |= bit;
                         return;
                     }
                     float const edge = EdgeAt(circle, _floor.cells[cell].at, 0.0f);
                     _s.stillEdge[cell] = std::min(_s.stillEdge[cell], edge);
                     if (edge == NO_WAY && Yards(circle.at, _floor.cells[cell].at) < circle.radius + CELL_MARGIN_YARDS)
                         _s.offBand[cell] = true;
                     if (edge < CELL_MARGIN_YARDS && circle.entry == Entry::Shut)
                         _s.stillShut[cell] |= bit;
                     if (edge < CELL_MARGIN_YARDS && circle.entry == Entry::Fight)
                         _s.stillFight[cell] |= bit;
                 });
        }
        std::uint16_t used = 0;
        for (std::size_t i = 0; i < _sampleCount; ++i)
        {
            Scratch::Sample const& sample = _s.samples[i];
            if (!sample.end || sample.rest == NO_WAY)
                continue;
            Near(sample.at, JOIN_YARDS,
                 [&](std::uint16_t cell)
                 {
                     if (used == _s.linkPool.size() || !Climbs(sample.at, _floor.cells[cell].at))
                         return;
                     _s.linkPool[used] = {static_cast<std::uint16_t>(i), _s.links[cell]};
                     _s.links[cell] = used++;
                 });
        }
    }

    static bool Climbs(Spot const& a, Spot const& b)
    {
        return std::abs(a.z - b.z) <= CLIMB * std::max(Yards(a, b), FLOOR_STEP_YARDS);
    }

    template <class Visit>
    void Near(Spot const& at, float yards, Visit const& visit) const
    {
        int const lowI = std::max(Floor::Index(at.x - yards), _floor.midI - FLOOR_HALF);
        int const highI = std::min(Floor::Index(at.x + yards), _floor.midI + FLOOR_HALF);
        int const lowJ = std::max(Floor::Index(at.y - yards), _floor.midJ - FLOOR_HALF);
        int const highJ = std::min(Floor::Index(at.y + yards), _floor.midJ + FLOOR_HALF);
        for (int i = lowI; i <= highI; ++i)
            for (int j = lowJ; j <= highJ; ++j)
                for (std::uint16_t cell = _floor.FirstAt(i, j); cell != NO_CELL; cell = _floor.next[cell])
                    if (Yards(_floor.cells[cell].at, at) <= yards)
                        visit(cell);
    }

    // A straight piece, walked after `yards`, yard by yard. It enters no shut circle and `margin`; one it starts in it
    // may leave. overFloor: every yard of it needs a cell
    Priced Line(Spot const& a, Spot const& b, float yards, float margin, bool overFloor, std::uint32_t among) const
    {
        float const length = Yards(a, b);
        std::uint32_t close = 0;
        for (std::uint32_t left = among; left; left &= left - 1)
        {
            int const c = Lowest(left);
            if (Yards(Between(a, b, ShareNearest(a, b, _about[c])), _about[c]) < _reach[c])
                close |= 1u << c;
        }
        if (!close && !overFloor)
            return {length, true};
        int const steps = std::max(1, static_cast<int>(std::ceil(length)));
        float cost = 0.0f;
        float before = 0.0f;
        std::uint32_t shutBefore = 0;
        std::uint32_t fightBefore = 0;
        std::uint32_t fights = 0;
        float z = a.z;
        std::uint16_t cellBefore = NO_CELL;
        for (int k = 0; k <= steps; ++k)
        {
            float const share = static_cast<float>(k) / static_cast<float>(steps);
            Spot spot = Between(a, b, share);
            if (k && k < steps)
            {
                std::uint16_t const cell = _floor.CellAt({spot.x, spot.y, overFloor ? z : spot.z});
                if (overFloor && cell != NO_CELL && cellBefore != NO_CELL && cell != cellBefore &&
                    std::ranges::find(_floor.joined[cellBefore], cell) == _floor.joined[cellBefore].end())
                    return {};
                cellBefore = cell;
                if (cell != NO_CELL)
                    spot.z = z = _floor.cells[cell].at.z;
                else if (overFloor)
                    return {};
            }
            else if (k && overFloor && !Climbs({spot.x, spot.y, z}, b))
                return {};
            float const seconds = (yards + length * share) / _in.speed;
            float edge = NO_WAY;
            std::uint32_t shut = 0;
            std::uint32_t fight = 0;
            for (std::uint32_t left = close; left; left &= left - 1)
            {
                int const c = Lowest(left);
                Circle const& circle = _in.circles[c];
                float const e = EdgeAt(circle, spot, seconds);
                edge = std::min(edge, e);
                if (circle.entry == Entry::Shut && e < margin)
                    shut |= 1u << c;
                if (circle.entry == Entry::Fight && e < 0.0f)
                    fight |= 1u << c;
            }
            float const price = shut ? INSIDE_PRICE : PriceOf(edge);
            if (k)
            {
                if ((shut & ~shutBefore) || TwoAtOnce(fight, fightBefore))
                    return {};
                cost += (before + price) * 0.5f * length / static_cast<float>(steps) + Fights(fight & ~fightBefore);
                fights |= fight & ~fightBefore;
            }
            before = price;
            shutBefore = shut;
            fightBefore = fight;
        }
        return {cost, true, fights};
    }

    // Never two fights at once: no step enters a circle to fight while the bot is in another (AV.25)
    static bool TwoAtOnce(std::uint32_t fight, std::uint32_t before)
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::TwoFightsAtOnce))
            return false;
#endif
        return (fight & (fight - 1)) && (fight & ~before);
    }

    float Fights(std::uint32_t entered) const
    {
        float yards = 0.0f;
        for (; entered; entered &= entered - 1)
            yards += _in.circles[Lowest(entered)].fightSeconds * _in.speed;
        return yards;
    }

    // A cell within 1 yd of a circle to fight counts as in it, a yard of a step only inside it: what the cells add to
    // the step's own fights, so that each is paid once
    float FightsLeft(std::uint32_t in, std::uint32_t before, std::uint32_t paid, [[maybe_unused]] bool leaves) const
    {
        std::uint32_t missing = in & ~before & ~paid;
        std::uint32_t twice = paid & before;
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::ExitFightFree) && leaves)
            missing = 0;
        if (Is(Mutant::ExitFightTwice))
            twice = 0;
#endif
        return Fights(missing) - Fights(twice);
    }

    bool Barred(std::uint16_t a, std::uint16_t b) const
    {
        for (std::size_t i = 0; i < _barredCount; ++i)
            if (_s.barred[i][0] == a && _s.barred[i][1] == b)
                return true;
        return false;
    }

    void Push(std::uint16_t node, std::uint16_t from, float cost, float yards)
    {
        _s.cost[node] = cost;
        _s.yards[node] = yards;
        _s.from[node] = from;
        _s.queue[_queued++] = {cost, node};
        std::push_heap(_s.queue.begin(), _s.queue.begin() + _queued, After);
    }

    static bool After(Scratch::Queued const& a, Scratch::Queued const& b)
    {
        return a.cost != b.cost ? a.cost > b.cost : a.node > b.node;
    }

    void Relax(std::uint16_t v, std::uint16_t w, Spot const& start)
    {
        if (_s.settled[w])
            return;
        Spot const& a = v == START ? start : _floor.cells[v].at;
        Spot const& b = _floor.cells[w].at;
        float const length = Yards(a, b);
        bool const leaves = _s.shut[v] && ExitByTheYard();
        if ((leaves ? _s.cost[v] : _s.cost[v] + length * (_s.price[v] + 1.0f) * 0.5f) >= _s.cost[w] ||
            Yards(b, _in.bot) > _in.numbers.sightYards)
            return;
        if (Walled(a, b))
            return;
        float const yards = _s.yards[v] + length;
        float edge = _s.stillEdge[w];
        std::uint32_t shut = _s.stillShut[w];
        std::uint32_t fight = _s.stillFight[w];
        std::uint32_t const moving = _s.moving[w];
        for (std::uint32_t left = moving; left; left &= left - 1)
        {
            int const c = Lowest(left);
            Circle const& circle = _in.circles[c];
            float const e = EdgeAt(circle, b, yards / _in.speed);
            edge = std::min(edge, e);
            if (e < CELL_MARGIN_YARDS && circle.entry == Entry::Shut)
                shut |= 1u << c;
            if (e < CELL_MARGIN_YARDS && circle.entry == Entry::Fight)
                fight |= 1u << c;
        }
        if ((shut & ~_s.shut[v]) || TwoAtOnce(fight, _s.fight[v]))
            return;
        // The bot may stand nearer to a circle than any cell does, a moving one may cross the step, and between two
        // cells off a circle's height band the floor may lie in it: the drawing would refuse the way
        bool offBand = _s.offBand[w] || (v != START && _s.offBand[v]);
#ifdef WAY_ROUND_RULES_MUTANTS
        offBand = offBand && !Is(Mutant::BandAtTheCells);
#endif
        std::uint32_t const check = v == START || offBand ? _active : moving;
        if (check && !Line(a, b, _s.yards[v], 0.0f, false, check).ok)
            return;
        float const price = shut ? INSIDE_PRICE : PriceOf(edge);
        // The mean of its ends would price a step out of a circle as if half of it lay inside
        Priced const step = leaves ? Line(a, b, _s.yards[v], 0.0f, false, _active)
                                   : Priced{length * (_s.price[v] + price) * 0.5f, true};
        float const cost = _s.cost[v] + step.cost + FightsLeft(fight, _s.fight[v], step.fights, leaves);
        if (cost >= _s.cost[w])
            return;
        _s.price[w] = price;
        _s.shut[w] = shut;
        _s.fight[w] = fight;
        Push(w, v, cost, yards);
    }

    // Dijkstra from a place reached after `yards`, over the cells in sight of the bot
    void Search(Chain& chain, Spot const& start, float yards)
    {
        ++_searches;
        chain.Clear();
        std::fill_n(_s.cost.begin(), _floor.count, NO_WAY);
        std::fill_n(_s.settled.begin(), _floor.count, false);
        _s.settled[START] = false;
        _s.shut[START] = _s.fight[START] = 0;
        float edge = NO_WAY;
        for (std::uint32_t left = _active; left; left &= left - 1)
        {
            int const c = Lowest(left);
            float const e = EdgeAt(_in.circles[c], start, yards / _in.speed);
            edge = std::min(edge, e);
            if (_in.circles[c].entry == Entry::Shut && e < CELL_MARGIN_YARDS)
                _s.shut[START] |= 1u << c;
            if (_in.circles[c].entry == Entry::Fight && e < 0.0f)
                _s.fight[START] |= 1u << c;
        }
        _s.price[START] = _s.shut[START] ? INSIDE_PRICE : PriceOf(edge);
        _queued = 0;
        Push(START, START, 0.0f, yards);

        // The rim of the sight ends a way only when no point of the route does, and not with the walk's end in sight:
        // the bot would circle an end that is shut on all sides
        bool const rim = Yards(_in.goal, _in.bot) > _in.numbers.sightYards;
        float least = NO_WAY;
        std::uint16_t last = START;
        std::size_t end = SAMPLES_MAX;
        float leastRim = NO_WAY;
        std::uint16_t lastRim = START;
        auto const tryEnd = [&](std::uint16_t v, Spot const& at, std::size_t i)
        {
            Scratch::Sample const& sample = _s.samples[i];
            float const length = Yards(at, sample.at);
            float const left = _s.samples[_sampleCount - 1].along - sample.along + _beyondRoute;
            if (_s.cost[v] + length + left >= least || i < _endsFrom ||
                Barred(v, static_cast<std::uint16_t>(ON_ROUTE + i)))
                return;
            float const reached = _s.yards[v] + length;
            // The walk's own end is where it lies: only a return to the route keeps the layer's margin
            bool const final = i + 1 == _sampleCount && _beyondRoute == 0.0f;
            if (EndEdge(sample, reached, final) < (final && !EndKeepsMargin() ? CELL_MARGIN_YARDS : MEET_YARDS) ||
                Walled(at, sample.at))
                return;
            Priced const link = Line(at, sample.at, _s.yards[v], 0.0f, false, _active);
            if (!link.ok)
                return;
            float const total = _s.cost[v] + link.cost + Rest(i, reached);
            if (total >= least)
                return;
            least = total;
            last = v;
            end = i;
        };
        while (_queued)
        {
            std::pop_heap(_s.queue.begin(), _s.queue.begin() + _queued, After);
            auto const [cost, v] = _s.queue[--_queued];
            if (_s.settled[v])
                continue;
            if (cost >= least)
                break;
            _s.settled[v] = true;
            if (v == START)
            {
                for (std::size_t i = 0; i < _sampleCount; ++i)
                    if (_s.samples[i].end && _s.samples[i].rest < NO_WAY &&
                        Yards(start, _s.samples[i].at) <= JOIN_YARDS)
                        tryEnd(v, start, i);
                Near(start, JOIN_YARDS,
                     [&](std::uint16_t w)
                     {
                         if (Climbs(start, _floor.cells[w].at) && !Barred(START, w))
                             Relax(START, w, start);
                     });
                continue;
            }
            Spot const& at = _floor.cells[v].at;
            for (std::uint16_t link = _s.links[v]; link != NO_CELL; link = _s.linkPool[link].next)
                tryEnd(v, at, _s.linkPool[link].sample);
            if (rim && Yards(at, _in.bot) > _in.numbers.sightYards - FLOOR_STEP_YARDS && !_s.shut[v])
                if (float const total = cost + _in.numbers.rim * Yards(at, _in.goal); total < leastRim)
                {
                    leastRim = total;
                    lastRim = v;
                }
            for (std::uint16_t const w : _floor.joined[v])
                if (w != NO_CELL)
                    Relax(v, w, start);
        }
        if (least == NO_WAY)
        {
            if (leastRim == NO_WAY)
                return;
            last = lastRim;
        }

        std::size_t cells = 1;
        for (std::uint16_t v = last; v != START; v = _s.from[v])
            ++cells;
        if (cells > CHAIN_MAX)
            return;
        chain.count = cells;
        for (std::uint16_t v = last; v != START; v = _s.from[v])
            chain.points[--cells] = {_floor.cells[v].at, v};
        chain.points[0] = {start, START};
        chain.joins = chain.count;
        chain.ok = end == SAMPLES_MAX || AddRoute(chain, end);
        chain.beyond = end == SAMPLES_MAX ? _in.numbers.rim * Yards(_floor.cells[last].at, _in.goal) : _beyondRoute;
    }

    // The route's samples from i on; a sample between two others on one line stays, so that a line may end there
    bool AddRoute(Chain& chain, std::size_t i) const
    {
        for (; i < _sampleCount; ++i)
            if (!chain.Add(_s.samples[i].at, static_cast<std::uint16_t>(ON_ROUTE + i)))
                return false;
        return true;
    }

    // The route as it is, its own points alone
    void RouteChain(Chain& chain) const
    {
        chain.Clear();
        chain.joins = 0;
        chain.beyond = _beyondRoute;
        chain.ok = true;
        for (std::size_t i = 0; i < _in.routeCount && chain.ok; ++i)
            chain.ok = chain.Add(_in.route[i], NO_CELL);
    }

    // The rest of the way walked before, on the route as it is now; one that ended at the rim goes on from there
    void Kept(Way const& way)
    {
        Chain& chain = _s.kept;
        chain.Clear();
        chain.Add(_in.bot, START);
        std::size_t const own = std::min(way.joins + 1, way.count);
        if (!own)
            return;
        // Past the place where the way came back to the route: its rest is the route, not a walk back to that place
        if (way.joins < way.count && _sampleCount > 1 && KeepsWhole())
        {
            std::size_t on = 0;
            float off = NO_WAY;
            for (std::size_t i = 0; i + 1 < way.count; ++i)
                if (float const to = Yards(Between(way.points[i], way.points[i + 1],
                                                   ShareNearest(way.points[i], way.points[i + 1], _in.bot)),
                                           _in.bot);
                    to < off)
                {
                    off = to;
                    on = i;
                }
#ifdef WAY_ROUND_RULES_MUTANTS
            if (Is(Mutant::KeptFromItsStart))
                on = 0;
#endif
            bool same = Yards(way.points[way.count - 1], _s.samples[_sampleCount - 1].at) <= SAME_PLACE_YARDS;
            for (std::size_t k = std::max(on + 1, way.joins); k < way.count && same; ++k)
            {
                float to = NO_WAY;
                for (std::size_t i = 0; i + 1 < _sampleCount; ++i)
                    to =
                        std::min(to, Yards(Between(_s.samples[i].at, _s.samples[i + 1].at,
                                                   ShareNearest(_s.samples[i].at, _s.samples[i + 1].at, way.points[k])),
                                           way.points[k]));
                same = to <= KEPT_ROUTE_YARDS;
            }
            if (same)
            {
                Spot at = Between(way.points[on], way.points[on + 1],
                                  ShareNearest(way.points[on], way.points[on + 1], _in.bot));
#ifdef WAY_ROUND_RULES_MUTANTS
                if (Is(Mutant::KeptFromItsStart))
                    at = way.points[0];
#endif
                if (Yards(_in.bot, at) > SAME_PLACE_YARDS)
                    chain.Add(at, NO_CELL);
                chain.joins = on >= way.joins ? 0 : chain.count + way.joins - on - 1;
                for (std::size_t i = on + 1; i < way.count; ++i)
                    chain.Add(way.points[i], NO_CELL);
                chain.beyond = _beyondRoute;
                chain.ok = true;
                return;
            }
            if (on >= way.joins)
            {
                chain.joins = 0;
                chain.beyond = _beyondRoute;
                chain.ok = AddRoute(chain, 1);
                return;
            }
        }
        std::size_t from = 0;
        float least = Yards(_in.bot, way.points[0]);
        Spot nearest = way.points[0];
        for (std::size_t i = 0; i + 1 < own; ++i)
        {
            Spot const at =
                Between(way.points[i], way.points[i + 1], ShareNearest(way.points[i], way.points[i + 1], _in.bot));
            if (float const off = Yards(at, _in.bot); off < least)
            {
                least = off;
                nearest = at;
                from = i;
            }
        }
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::KeptFromItsStart))
        {
            nearest = way.points[0];
            from = 0;
        }
#endif
        if (Yards(_in.bot, nearest) > SAME_PLACE_YARDS)
            chain.Add(nearest, NO_CELL);
        for (std::size_t i = from + 1; i < own; ++i)
            if (Yards(chain.points[chain.count - 1].at, way.points[i]) > SAME_PLACE_YARDS)
                chain.Add(way.points[i], NO_CELL);
        chain.joins = chain.count;
        Spot const end = way.points[own - 1];
        if (way.joins < way.count)
        {
            float off = KEPT_ROUTE_YARDS;
            std::size_t onward = SAMPLES_MAX;
            for (std::size_t i = 0; i + 1 < _sampleCount; ++i)
            {
                Spot const& a = _s.samples[i].at;
                Spot const& b = _s.samples[i + 1].at;
                if (float const to = Yards(Between(a, b, ShareNearest(a, b, end)), end); to < off)
                {
                    off = to;
                    onward = i + 1;
                }
            }
            if (onward < SAMPLES_MAX)
            {
                chain.joins = chain.count - 1;
                chain.beyond = _beyondRoute;
                chain.ok = AddRoute(chain, onward);
                return;
            }
        }
        if (Yards(end, _in.bot) > _in.numbers.sightYards - 2.0f * FLOOR_STEP_YARDS)
        {
            chain.beyond = _in.numbers.rim * Yards(end, _in.goal);
            chain.ok = true;
            return;
        }
        float yards = 0.0f;
        for (std::size_t i = 0; i + 1 < chain.count; ++i)
            yards += Yards(chain.points[i].at, chain.points[i + 1].at);
        Search(_s.extension, end, yards);
        if (!_s.extension.ok)
            return;
        std::size_t const before = chain.count;
        chain.beyond = _s.extension.beyond;
        chain.ok = true;
        for (std::size_t i = 1; i < _s.extension.count && chain.ok; ++i)
            chain.ok = chain.Add(_s.extension.points[i].at, _s.extension.points[i].node);
        chain.joins = before + _s.extension.joins - 1;
    }

    // Asked again from the same place: what fell short there is known before the first search
    void GoOn()
    {
        if (!(_floor.askedAt == _in.bot))
        {
            _floor.askedAt = _in.bot;
            _floor.askedHere = _floor.askedCount;
            return;
        }
        std::size_t const oldest = _floor.askedCount - std::min(_floor.askedCount, ASKED_MAX);
        for (std::size_t i = std::max(_floor.askedHere, oldest); i < _floor.askedCount; ++i)
        {
            Asked const& one = _floor.asked[i % ASKED_MAX];
            if (one.reached + REACH_SLACK_YARDS >= Yards(one.from, one.to))
                continue;
            NoteEnd(one.from, one.to, one.reached);
            std::uint16_t const cell = one.from == _in.bot ? _floor.CellAt(one.to) : NO_CELL;
            if (cell != NO_CELL && _floor.cells[cell].at == one.to && _barredCount < _s.barred.size())
                _s.barred[_barredCount++] = {START, cell};
        }
    }

    // How far the ground goes from a to b; negative when no question is left
    float Reached(Spot const& a, Spot const& b)
    {
#ifdef WAY_ROUND_RULES_MUTANTS
        if (Is(Mutant::NoGround))
            return Yards(a, b);
#endif
        for (std::size_t i = 0; i < std::min(_floor.askedCount, ASKED_MAX); ++i)
            if (_floor.asked[i].from == a && _floor.asked[i].to == b)
            {
#ifdef WAY_ROUND_RULES_MUTANTS
                keptShort = keptShort || _floor.asked[i].reached + REACH_SLACK_YARDS < Yards(a, b);
#endif
                return _floor.asked[i].reached;
            }
        if (_questions >= QuestionsMost())
            return -1.0f;
        ++_questions;
        float const reached = std::max(0.0f, _ground(a, b));
        _floor.asked[_floor.askedCount++ % ASKED_MAX] = {a, b, reached};
        return reached;
    }

    // Tight, or as the search has it when a straight piece brings the bot to a moving circle too early
    Drawn DrawTight(Chain const& chain, bool ask)
    {
        Drawn const drawn = Draw(chain, true, ask);
        return drawn == Drawn::Shut ? Draw(chain, false, ask) : drawn;
    }

    // The chain as a way in _drawn: from each point straight to the farthest one that costs no more
    Drawn Draw(Chain const& chain, bool tight, bool ask)
    {
        _drawn.count = 0;
        _drawn.joins = WAY_MAX;
        _drawnCost = chain.beyond;
        float yards = 0.0f;
        std::size_t at = 0;
        std::size_t most = chain.count;
        for (;;)
        {
            if (_drawn.count == WAY_MAX)
                return Drawn::NoMore;
            if (!_drawn.count || most == chain.count)
            {
                if (at >= chain.joins && _drawn.joins == WAY_MAX)
                    _drawn.joins = _drawn.count;
                _drawn.points[_drawn.count++] = chain.points[at].at;
            }
            if (at + 1 >= chain.count)
                break;
            Spot const& from = chain.points[at].at;
            std::size_t to = at + 1;
            float cost = Line(from, chain.points[to].at, yards, 0.0f, false, _active).cost;
            if (cost == NO_WAY)
                return Drawn::Shut;
            float along = cost;
            float walked = yards + Yards(from, chain.points[to].at);
            for (std::size_t k = at + 2; tight && k < std::min(most, chain.count); ++k)
            {
                Spot const& next = chain.points[k].at;
                along += Line(chain.points[k - 1].at, next, walked, 0.0f, false, _active).cost;
                walked += Yards(chain.points[k - 1].at, next);
                if (along == NO_WAY || walked - yards > 2.0f * DRAW_YARDS)
                    break;
                if (Yards(from, next) > DRAW_YARDS || Walled(from, next))
                    continue;
                Priced const straight = Line(from, next, yards, CELL_MARGIN_YARDS, true, _active);
                if (straight.ok && straight.cost <= along + COST_SLACK)
                {
                    to = k;
                    cost = straight.cost;
                }
            }
            float const length = Yards(from, chain.points[to].at);
            if (ask && yards < GROUND_AHEAD_YARDS)
            {
                // Of a longer piece only the part within the asked yards matters
                Spot const until = length > GROUND_AHEAD_YARDS
                                       ? Between(from, chain.points[to].at, GROUND_AHEAD_YARDS / length)
                                       : chain.points[to].at;
                float const reached = Reached(from, until);
                if (reached < 0.0f)
                    return Drawn::NoMore;
                if (reached + REACH_SLACK_YARDS < Yards(from, until))
                {
                    if (_guesses && NoteEnd(from, until, reached))
                        LookBeside(from, until);
                    for (std::size_t k = at; to > at + 1 && k < to; ++k)
                        if (Walled(chain.points[k].at, chain.points[k + 1].at))
                            return Drawn::FellShort;
                    if (to == at + 1)
                    {
                        CloseStep(chain.points[at], chain.points[to]);
                        return Drawn::FellShort;
                    }
                    // The straight piece meets a wall the cells may go round: draw it no farther than the ground went
                    most = to;
                    while (most > at + 2 && Yards(from, chain.points[most - 1].at) > reached)
                        --most;
                    continue;
                }
            }
            most = chain.count;
            _drawnCost += cost;
            yards += length;
            at = to;
        }
        if (_drawn.joins == WAY_MAX)
            _drawn.joins = _drawn.count;
        return Drawn::Passed;
    }

    // Remembers for this answer where the ground from `from` toward `to` ended; with an end near it, it is a wall. True
    // when no end is near: which way the wall goes is not known
    bool NoteEnd(Spot const& from, Spot const& to, float reached)
    {
        Spot const end = Between(from, to, reached / Yards(from, to));
        bool alone = true;
        for (std::size_t i = 0; i < _endCount; ++i)
        {
            Spot const& other = _s.ends[i].at;
            float const length = Yards(end, other);
            if (length <= SAME_PLACE_YARDS || length > ONE_WALL_YARDS)
                continue;
            alone = false;
            if (_wallCount < _s.walls.size())
                _s.walls[_wallCount++] = {Between(end, other, -WALL_ON_YARDS / length),
                                          Between(end, other, 1.0f + WALL_ON_YARDS / length)};
        }
        if (_endCount < _s.ends.size())
            _s.ends[_endCount++] = {end, from, to};
        return alone;
    }

    // One look to each side of a piece that fell short, until one meets the same wall
    void LookBeside(Spot const& from, Spot const& to)
    {
        for (float const sine : {LOOK_SINE, -LOOK_SINE})
        {
            if (_questions + QUESTIONS_KEPT >= QuestionsMost())
                return;
            float const cosine = std::sqrt(1.0f - sine * sine);
            float const dx = to.x - from.x;
            float const dy = to.y - from.y;
            Spot const beside{from.x + dx * cosine - dy * sine, from.y + dx * sine + dy * cosine, to.z};
            float const reached = Reached(from, beside);
            if (reached >= 0.0f && reached + REACH_SLACK_YARDS < Yards(from, beside) && !NoteEnd(from, beside, reached))
                return;
        }
    }

    static float Side(Spot const& a, Spot const& b, Spot const& p)
    {
        return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
    }

    // The piece meets a wall this answer found: it goes the same way through a place where the ground ended, or
    // crosses the line between two of them
    bool Walled(Spot const& a, Spot const& b) const
    {
        for (std::size_t i = 0; i < _endCount; ++i)
        {
            Scratch::End const& end = _s.ends[i];
            float const along = (b.x - a.x) * (end.to.x - end.from.x) + (b.y - a.y) * (end.to.y - end.from.y);
            if (std::abs(along) >= SAME_WALL_COSINE * Yards(a, b) * Yards(end.from, end.to) &&
                Yards(Between(a, b, ShareNearest(a, b, end.at)), end.at) <= SAME_WALL_YARDS)
                return true;
        }
        for (std::size_t i = 0; i < _wallCount; ++i)
        {
            auto const& [c, d] = _s.walls[i];
            if ((Side(c, d, a) > 0.0f) != (Side(c, d, b) > 0.0f) && (Side(a, b, c) > 0.0f) != (Side(a, b, d) > 0.0f))
                return true;
        }
        return false;
    }

    void CloseStep(ChainPoint const& a, ChainPoint const& b)
    {
        if (a.node < START && b.node < START)
            _floor.Close(a.node, b.node);
        else if (a.node >= ON_ROUTE && a.node != NO_CELL)
            _endsFrom = a.node - ON_ROUTE + 1u;
        else if (a.node != NO_CELL && b.node != NO_CELL && _barredCount < _s.barred.size())
            _s.barred[_barredCount++] = {a.node, b.node};
    }

    bool TakeKept(Answer& answer, Walk& walk)
    {
        if (DrawTight(_s.kept, true) != Drawn::Passed)
            return false;
        answer.kept = true;
        Finish(answer, walk, Result::Round, _drawn, _drawnCost);
        return true;
    }

    void Finish(Answer& answer, Walk& walk, Result result, Way const& way, float cost)
    {
        answer.result = result;
        answer.way = way;
        answer.cost = cost;
        answer.searches = static_cast<std::uint8_t>(_searches);
        answer.questions = static_cast<std::uint8_t>(_questions);
        answer.leastEdge.fill(NO_WAY);
        answer.aim = way.points[way.count > 1 ? 1 : 0];
        if (float const ahead = Yards(way.points[0], answer.aim); ahead > DRAW_YARDS)
            answer.aim = Between(way.points[0], answer.aim, DRAW_YARDS / ahead);
        float yards = 0.0f;
        for (std::size_t i = 0; i + 1 < way.count; ++i)
        {
            float const length = Yards(way.points[i], way.points[i + 1]);
            int const steps = std::max(1, static_cast<int>(std::ceil(length)));
            for (int k = 0; k <= steps && yards < _in.numbers.sightYards; ++k)
            {
                float const share = static_cast<float>(k) / static_cast<float>(steps);
                Spot const spot = Between(way.points[i], way.points[i + 1], share);
                for (std::size_t c = 0; c < _circleCount; ++c)
                {
                    float const edge = EdgeAt(_in.circles[c], spot, (yards + length * share) / _in.speed);
                    answer.leastEdge[c] = std::min(answer.leastEdge[c], edge);
                    if (edge < 0.0f && answer.enters == NO_CIRCLE && _in.circles[c].entry == Entry::Fight)
                        answer.enters = static_cast<std::int8_t>(c);
                }
            }
            yards += length;
        }
        answer.seconds = yards / _in.speed;
        walk.has = result == Result::Round;
        walk.way = way;
        walk.goal = _in.goal;
    }

    Input const& _in;
    Floor& _floor;
    Scratch& _s;
    Ground& _ground;
    std::size_t _circleCount;
    std::array<Spot, CIRCLES_MAX> _about{};
    std::array<float, CIRCLES_MAX> _reach{};
    std::uint32_t _active = 0;
    std::uint32_t _moving = 0;
    std::size_t _sampleCount = 0;
    std::size_t _endsFrom = 0;  // the route's own ground ends before this sample
    std::size_t _queued = 0;
    std::size_t _barredCount = 0;
    std::size_t _searches = 0;
    std::size_t _questions = 0;
    std::size_t _endCount = 0;
    std::size_t _wallCount = 0;
    float _beyondRoute = 0.0f;
    bool _routeFailed = false;
    bool _guesses = true;  // where the ground ended is taken for a wall
    Way _drawn;
    float _drawnCost = NO_WAY;
};

// One question: the way round from the bot's place, the one walked before kept when it is as good
template <class Ground>
inline Answer Ask(Input const& in, Floor& floor, Walk& walk, Scratch& scratch, Ground&& ground)
{
    Asker<std::remove_reference_t<Ground>> asker(in, floor, scratch, ground);
    return asker.Ask(walk);
}
}  // namespace WayRoundRules

#endif
