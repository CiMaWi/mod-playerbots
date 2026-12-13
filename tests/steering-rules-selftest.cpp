/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The steering layer's rule (src/Ai/Steering/SteeringRules.h; INTERFACE.md §6, §12): the hand-made cases of §4,
// generated worlds played step by step with invariants 1 to 11 checked at every step, a counterexample search over
// fixed seeds, each wrong rule of §12 built by the mutant switch and caught, and the time per decision.

#define STEERING_RULES_MUTANTS

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

#include "SteeringRanks.h"
#include "SteeringRules.h"

namespace
{
std::size_t allocations = 0;
}

// Invariant 10: Decide must allocate nothing; every allocation of the test passes here and is counted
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
using namespace SteeringRules;
using Steering::Rank;

constexpr std::uint32_t SEED = 20261211;
constexpr int SEARCH_WORLDS = 240;
constexpr int MUTANT_WORLDS = 40;
constexpr int WORLD_STEPS = 150;
constexpr std::uint32_t STEP_MS = 200;
constexpr int RENEW_STEPS = 5;
constexpr std::uint32_t RENEW_LAPSE_MS = 1500;
constexpr std::uint8_t SOURCE_WALK = 0;
constexpr std::uint8_t SOURCE_CAST = 1;
constexpr float CLEARANCE_YARDS = 0.5f;
constexpr int INVARIANTS = 11;
constexpr float EPS = 1e-3f;

std::uint8_t RankOf(Rank rank) { return Steering::RankValue(rank); }

// A small fixed-seed generator (xorshift32): the same worlds on every run and every compiler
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

// The invariant each one's own hand-made case proves; its checks are counted apart
constexpr std::array<char const*, INVARIANTS + 1> OWN_CASE{
    "",          "wall",   "rank-order", "stand-when-held", "between-directions", "blink", "chaser", "lapse", "pocket",
    "breaks-in", "counts", "pure"};

struct Tally
{
    long passed = 0;
    long failed = 0;
    std::array<long, INVARIANTS + 1> passedBy{};
    std::array<long, INVARIANTS + 1> failedBy{};
    std::array<long, INVARIANTS + 1> passedInOwnCase{};
    bool quiet = false;
    int printed = 0;
};

Tally tally;
char const* currentCase = "";
std::uint32_t currentSeed = 0;
int currentStep = -1;
int counterexamples = 0;

// Invariant 0 is a case's own expectation (§4 behaviour), 1 to 11 are §12's
void Check(int invariant, bool pass, char const* what)
{
    if (pass)
    {
        ++tally.passed;
        ++tally.passedBy[invariant];
        if (std::strcmp(currentCase, OWN_CASE[invariant]) == 0)
            ++tally.passedInOwnCase[invariant];
        return;
    }
    ++tally.failed;
    ++tally.failedBy[invariant];
    if (!tally.quiet && tally.printed < 30)
    {
        ++tally.printed;
        std::printf("FAIL invariant %d: %s (case %s, seed %u, step %d)\n", invariant, what, currentCase, currentSeed,
                    currentStep);
    }
}

float Wrap(float angle)
{
    angle = std::fmod(angle, TWO_PI);
    return angle < 0.0f ? angle + TWO_PI : angle;
}

float Cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }

struct Wall
{
    Point a;
    Point b;
};

// The distance along the ray to the wall, or -1 when it misses
float RayHit(Point from, Point dir, Wall const& wall)
{
    Point const edge = Sub(wall.b, wall.a);
    float const den = Cross(dir, edge);
    if (std::fabs(den) < 1e-6f)
        return -1.0f;
    Point const toWall = Sub(wall.a, from);
    float const along = Cross(toWall, edge) / den;
    float const at = Cross(toWall, dir) / den;
    return along >= 0.0f && at >= 0.0f && at <= 1.0f ? along : -1.0f;
}

bool Crosses(Point from, Point to, Wall const& wall)
{
    float const length = Length(Sub(to, from));
    if (length <= 0.0f)
        return false;
    float const hit = RayHit(from, Scale(Sub(to, from), 1.0f / length), wall);
    return hit >= 0.0f && hit <= length;
}

enum class Mover : std::uint8_t
{
    Stand,
    Straight,
    Turner,
    Chaser,
    Blinker,
    HomeRunner
};

struct Body
{
    Unit unit;
    Mover mover = Mover::Stand;
};

// A plane with units, walls and pockets; the fake ground answers from it
struct World
{
    explicit World(std::uint32_t seed) : rng(seed) {}

    Generator rng;
    Bot bot;
    std::vector<Body> bodies;
    std::vector<Wall> walls;
    bool voidOn = false;
    Point voidAt;
    float voidRadius = 0.0f;
    int voidEnds = -1;
    bool unknownOn = false;
    float unknownFrom = 0.0f;
    float unknownWidth = 0.0f;
    bool placeOn = false;
    Point place;
    float placeRange = 1.5f;
    bool isStatic = false;
};

// What the sources do over a world: the walk renews its entries, a cast holds still, a death empties the list
struct Script
{
    std::vector<Entry> walk;
    int castAt = -1;
    int castEvery = 0;
    Point castPoint;
    int stopRenewAt = -1;
    int emptyAt = -1;
    int stunFrom = -1;
    int stunTo = -1;
};

// The fake ground (AS5a's call): no floor in a void, unknown in a sector, else the floor up to a wall
GroundAnswer GroundOf(World const& world, Point from, float angle, float yards)
{
    GroundAnswer answer;
    if (world.voidOn && Length(Sub(from, world.voidAt)) < world.voidRadius)
    {
        answer.status = Ground::NoFloor;
        return answer;
    }
    if (world.unknownOn && Wrap(angle - world.unknownFrom) < world.unknownWidth)
        return answer;
    Point const dir{std::cos(angle), std::sin(angle)};
    float reach = yards;
    for (Wall const& wall : world.walls)
    {
        float const hit = RayHit(from, dir, wall);
        if (hit >= 0.0f)
            reach = std::min(reach, hit - CLEARANCE_YARDS);
    }
    reach = std::max(0.0f, reach);
    Point const end = Add(from, Scale(dir, reach));
    answer.status = Ground::Floor;
    answer.reached = reach;
    answer.endX = end.x;
    answer.endY = end.y;
    answer.endZ = 0.05f * end.x;
    return answer;
}

bool Walkable(World const& world, Point from, std::size_t candidate, float yards)
{
    return candidate == STANDING || Passes(GroundOf(world, from, DirectionAngle(candidate), yards), yards);
}

// The directions the decision under check had refused by its ground; invariant 2 compares it with the candidates the
// ground left it (a candidate it never asked stays one, since the ground is asked lazily in order of preference)
std::uint32_t refusedNow = 0;

struct GroundLog
{
    std::uint32_t calls = 0;
    float angle = 0.0f;
    float yards = 0.0f;
    GroundAnswer answer;
};

// Invariant 8's definition over the reports: the highest broken rank's depth, improved by PROGRESS_YARDS or not
struct ProgressOracle
{
    bool broken = false;
    std::uint8_t rank = 0;
    float ref = 0.0f;
    std::uint32_t at = 0;

    bool Step(Output const& out, std::uint32_t now)
    {
        if (out.report.state == State::Inactive)
        {
            *this = ProgressOracle{};
            return false;
        }
        Prepared const& p = out.prepared;
        bool any = false;
        std::uint8_t worst = 0;
        for (std::size_t e = 0; e < p.entryCount; ++e)
            if (p.measured[e] && out.report.entries[e].state == EntryState::Broken &&
                (!any || p.entries[e].rank < worst))
            {
                worst = p.entries[e].rank;
                any = true;
            }
        if (!any)
        {
            broken = false;
            return false;
        }
        float depth = 0.0f;
        for (std::size_t e = 0; e < p.entryCount; ++e)
            if (p.measured[e] && out.report.entries[e].state == EntryState::Broken && p.entries[e].rank == worst)
                depth += out.report.entries[e].yards;
        if (!broken || worst != rank)
        {
            broken = true;
            rank = worst;
            ref = depth;
            at = now;
        }
        else if (depth <= ref - PROGRESS_YARDS)
        {
            ref = depth;
            at = now;
        }
        else if (depth > ref)
            ref = depth;
        return now - at >= NO_PROGRESS_MS;
    }
};

struct Run
{
    List list;
    Memory memory;
    std::array<Unit, UNITS_MAX + 8> units{};
    std::uint32_t now = 1000;
    ProgressOracle oracle;
    std::array<int, 2> previous{{-2, -2}};
    std::uint32_t previousRefused = 0;  // the directions the last step's ground refused
    bool previousForcedOff = false;     // the last step's last direction would break a rank that can be kept
    bool previousInside = false;        // the last step: every option broke some rank
    bool insideWobbled = false;         // this stay inside has had its one exempt wobble (AS.23)
    bool reached = false;
    int topBroken = 0;
    int noProgress = 0;
};

// `steering-rules-selftest trace <case or seed>` prints that world's steps: the bot, the decision, the report and the
// breaks by rank of the decision and its neighbours
char const* traceCase = nullptr;
std::uint32_t traceSeed = 0;

bool Traced()
{
    return (traceCase && std::strcmp(currentCase, traceCase) == 0) || (traceSeed && currentSeed == traceSeed);
}

void Trace(Output const& out, int step)
{
    if (!Traced())
        return;
    Prepared const& p = out.prepared;
    Decision const& d = out.decision;
    std::printf("step %d bot (%.2f, %.2f) move %d cand %d state %d tests %u refused %u |", step, p.bot.x, p.bot.y,
                static_cast<int>(d.move), d.candidate == NO_DIRECTION ? -1 : d.candidate,
                static_cast<int>(out.report.state), out.groundTests, out.refused);
    std::size_t const c0 = d.move == Move::Go ? d.candidate : STANDING;
    static std::size_t traced = STANDING;  // the previous traced step's decision
    std::array<std::size_t, 3> shown{c0, traced == c0 ? STANDING : traced, STANDING};
    traced = c0;
    std::printf("\n");
    for (std::size_t c : shown)
    {
        std::printf("   c%zu:", c);
        for (std::size_t i = 0; i < p.rankCount; ++i)
        {
            std::printf(" r%u=", p.ranks[i]);
            for (std::size_t s = 1; s <= (c == STANDING ? 1 : STOPS); ++s)
                std::printf("%s%.3f", s > 1 ? "/" : "", RankBreak(p, c, p.ranks[i], c == STANDING ? INTERVALS : s));
        }
        std::printf("\n");
    }
}

int MoveValue(Decision const& decision)
{
    if (decision.move == Move::None)
        return -1;
    return decision.move == Move::Stand ? static_cast<int>(STANDING) : decision.candidate;
}

bool IsDirection(int value) { return value >= 0 && value < static_cast<int>(DIRECTIONS); }

// The selftest's move value as the header's (the wobble row's): -2 no step yet, -1 no order
std::uint8_t AsMove(int value)
{
    if (value == -2)
        return NO_MOVE_YET;
    return value == -1 ? NO_DIRECTION : static_cast<std::uint8_t>(value);
}

// Invariant 4's measure: two directions more than 7.5 degrees apart; standing and no order are values of their own
bool Apart(int a, int b)
{
    if (!IsDirection(a) || !IsDirection(b))
        return a != b;
    float const turn = std::fabs(std::remainder(
        DirectionAngle(static_cast<std::size_t>(a)) - DirectionAngle(static_cast<std::size_t>(b)), TWO_PI));
    return turn > 7.5f * TWO_PI / 360.0f;
}

// Invariant 4's exemptions used: 0 a return the ground forced, 1 a sidestep a rank that can be kept forced, 2 the one
// wobble of a stay inside something every option breaks (AS.23)
std::array<long, 3> exempted{};
std::array<bool, 3> worldExempted{};
std::array<long, 3> exemptedWorlds{};

bool SameOutput(Output const& a, Output const& b)
{
    Decision const& x = a.decision;
    Decision const& y = b.decision;
    if (x.move != y.move || x.candidate != y.candidate || x.endX != y.endX || x.endY != y.endY || x.endZ != y.endZ)
        return false;
    if (a.report.state != b.report.state || a.report.noProgress != b.report.noProgress ||
        a.report.stuckMs != b.report.stuckMs || a.report.quietMs != b.report.quietMs)
        return false;
    if (a.prepared.entryCount != b.prepared.entryCount)
        return false;
    for (std::size_t e = 0; e < a.prepared.entryCount; ++e)
    {
        EntryReport const& r = a.report.entries[e];
        EntryReport const& s = b.report.entries[e];
        if (r.state != s.state || r.yards != s.yards || r.seconds != s.seconds || r.closing != s.closing)
            return false;
    }
    Memory const& m = a.memory;
    Memory const& n = b.memory;
    return m.lastDirection == n.lastDirection && m.broken == n.broken && m.worstRank == n.worstRank &&
           m.refDepth == n.refDepth && m.improvedAtMs == n.improvedAtMs && m.pushedAtMs == n.pushedAtMs;
}

// Set by CheckRanks for invariant 4: the last direction would break a rank that can be kept (the hold failed there)
bool lastForcedOff = false;
// Set by CheckRanks for invariant 4: the bot is inside something, every walkable option (standing too) breaks a rank
bool insideNow = false;

// Invariants 2 and 3 against the truth of the ground, for every option: a direction with one of its stops, standing
void CheckRanks(World const& world, Output const& out, std::size_t last)
{
    lastForcedOff = false;
    insideNow = false;
    if (out.decision.move == Move::None)
        return;
    Prepared const& p = out.prepared;
    Point const from{p.bot.x, p.bot.y};
    std::array<bool, OPTIONS> walkable{};
    std::array<std::array<float, RANKS_MAX>, OPTIONS> breaks{};
    bool same = true;
    for (std::size_t c = 0; c < CANDIDATES; ++c)
    {
        bool const open = c == STANDING || (p.canMove && !(refusedNow & (1u << c)));
        // The ground's truth: a refusal the fake ground would not give is a fault of the decision
        if (c != STANDING && (refusedNow & (1u << c)))
            Check(2, !Walkable(world, from, c, p.yards), "a walkable direction was refused");
        for (std::size_t i = 0; i < p.rankCount; ++i)
        {
            std::size_t const r = p.ranks[i];
            std::array<float, STOPS> atOnce{};
            StopBreaks(p, c, r, atOnce.data());
            for (std::size_t s = 1; s <= (c == STANDING ? 1 : STOPS); ++s)
            {
                std::size_t const o = c == STANDING ? STANDING_OPTION : c * STOPS + s - 1;
                walkable[o] = open;
                // Each option on its own, track by track: the rule's shared computation must give the same number
                breaks[o][r] = RankBreak(p, c, r, c == STANDING ? INTERVALS : s);
                same = same && std::fabs(atOnce[s - 1] - breaks[o][r]) <= 1e-5f;
            }
        }
    }
    Check(2, same, "the breaks of all stops at once differ from each stop on its own");
    for (std::size_t i = 0; i < p.rankCount; ++i)
    {
        float least = std::numeric_limits<float>::max();
        for (std::size_t o = 0; o < OPTIONS; ++o)
            if (walkable[o])
                least = std::min(least, breaks[o][p.ranks[i]]);
        insideNow = insideNow || least > KEPT_YARDS;
    }
    std::size_t const d = out.decision.move == Move::Go ? out.decision.candidate : STANDING;
    // Rank by rank from the highest: some option of the decision is within the tolerance of the best walkable option
    // among those equal to the best (within the tolerance) at every higher rank. So when a walkable option keeps a
    // rank, the decision keeps it by one of its stops, and no lower rank buys more of a higher one's break.
    // The held last direction (§6.5, AS.22) may instead be up to HOLD_YARDS worse at a rank the best breaks anyway.
    std::array<bool, OPTIONS> equal = walkable;
    std::array<bool, OPTIONS> held = walkable;  // read for the last direction's options only
    bool ordered = true;
    for (std::size_t i = 0; i < p.rankCount; ++i)
    {
        std::size_t const r = p.ranks[i];
        float best = std::numeric_limits<float>::max();
        for (std::size_t o = 0; o < OPTIONS; ++o)
            if (equal[o])
                best = std::min(best, breaks[o][r]);
        float const limit = best + Tolerance(best);
        float const holdLimit = best > KEPT_YARDS ? best + HOLD_YARDS : limit;
        bool lastBefore = false;
        bool lastAfter = false;
        for (std::size_t o = 0; o < OPTIONS; ++o)
        {
            equal[o] = equal[o] && breaks[o][r] <= limit;
            if (CandidateOf(o) == last)
            {
                lastBefore = lastBefore || held[o];
                held[o] = held[o] && breaks[o][r] <= holdLimit;
                lastAfter = lastAfter || held[o];
            }
        }
        lastForcedOff = lastForcedOff || (best <= KEPT_YARDS && lastBefore && !lastAfter);
        bool left = false;
        for (std::size_t o = 0; o < OPTIONS; ++o)
            left = left || ((equal[o] || (d == last && held[o])) && CandidateOf(o) == d);
        if (ordered && !left && !tally.quiet)
        {
            std::printf("  rank %zu: decision %zu has no option within %.4f of the best;", r, d,
                        best + Tolerance(best));
            for (std::size_t s = 0; s < (d == STANDING ? 1 : STOPS); ++s)
                std::printf(" s%zu=%.4f", s + 1, breaks[d == STANDING ? STANDING_OPTION : d * STOPS + s][r]);
            std::printf(" | refused %u tests %u\n", out.refused, out.groundTests);
        }
        ordered = ordered && left;
    }
    Check(2, ordered, "a lower rank bought a break of a higher one");
    bool standingKeeps = true;
    for (std::size_t i = 0; i < p.rankCount; ++i)
        standingKeeps = standingKeeps && breaks[STANDING_OPTION][p.ranks[i]] <= KEPT_YARDS;
    if (standingKeeps)
        Check(3, out.decision.move == Move::Stand, "standing keeps every entry and the bot moves");
}

// Invariants 5 and 6: every unit's predicted track, for a spread of the bot's candidates
void CheckPrediction(Output const& out)
{
    Prepared const& p = out.prepared;
    bool slow = true;
    bool closes = true;
    bool anyChaser = false;
    constexpr std::array<std::size_t, 5> spread{0, 5, 11, 17, STANDING};
    for (std::size_t u = 0; u < p.unitCount; ++u)
    {
        Unit const& unit = p.units[u];
        for (std::size_t c : spread)
        {
            std::array<Point, INTERVALS + 1> bot;
            std::array<Point, INTERVALS + 1> track;
            BotTrack(p.bot, c, bot.data());
            UnitTrack(unit, bot.data(), track.data());
            for (std::size_t k = 1; k <= INTERVALS; ++k)
            {
                slow = slow && Length(Sub(track[k], track[k - 1])) <= unit.allowedSpeed * INTERVAL_SECONDS + EPS;
                if (!unit.targetsBot || unit.allowedSpeed <= 0.0f)
                    continue;
                anyChaser = true;
                float const before = Length(Sub(bot[k], track[k - 1]));
                float const expected = before > unit.closesTo
                                           ? std::max(unit.closesTo, before - unit.allowedSpeed * INTERVAL_SECONDS)
                                           : before;
                closes = closes && std::fabs(Length(Sub(bot[k], track[k])) - expected) <= 0.01f;
            }
        }
    }
    Check(5, slow, "a unit predicted faster than its allowed speed");
    if (anyChaser)
        Check(6, closes, "a unit that targets the bot is not predicted as closing on it");
}

// Invariant 9: each entry's report against the world the step saw, computed here on its own
void CheckReport(Output const& out)
{
    Prepared const& p = out.prepared;
    bool ok = true;
    for (std::size_t e = 0; e < p.entryCount; ++e)
    {
        Entry const& entry = p.entries[e];
        EntryReport const& report = out.report.entries[e];
        if (entry.kind == Kind::DefaultRank || entry.kind == Kind::DefaultDrop)
        {
            ok = ok && report.state == EntryState::Override;
            continue;
        }
        Point at{entry.x, entry.y};
        bool seen = true;
        if (entry.anchor != Anchor::Point)
        {
            std::size_t u = 0;
            while (u < p.unitCount && p.units[u].id != entry.unitId)
                ++u;
            seen = u < p.unitCount;
            if (seen)
            {
                Unit const& unit = p.units[u];
                at = {unit.x, unit.y};
                if (entry.anchor == Anchor::Offset)
                {
                    float const c = std::cos(unit.facing);
                    float const s = std::sin(unit.facing);
                    at = Add(at, Point{c * entry.x - s * entry.y, s * entry.x + c * entry.y});
                }
            }
        }
        if (!seen)
        {
            ok = ok && report.state == EntryState::NoAnchor;
            continue;
        }
        float const distance = Length(Sub(at, Point{p.bot.x, p.bot.y}));
        float const depth = entry.kind == Kind::FartherThan ? std::max(0.0f, entry.range - distance)
                                                            : std::max(0.0f, distance - entry.range);
        if (report.state == EntryState::Holds || report.state == EntryState::BreaksIn)
            ok = ok && depth <= KEPT_YARDS + 1e-4f;
        else if (report.state == EntryState::Broken)
            ok = ok && std::fabs(report.yards - depth) <= 0.01f;
        else
            ok = false;
    }
    Check(9, ok, "an entry's report disagrees with the world the step saw");
}

void MoveBodies(World& world)
{
    float const dt = static_cast<float>(STEP_MS) / 1000.0f;
    for (Body& body : world.bodies)
    {
        Unit& u = body.unit;
        u.lastX = u.x;
        u.lastY = u.y;
        switch (body.mover)
        {
            case Mover::Stand:
                u.moving = false;
                break;
            case Mover::Turner:
                u.moveAngle += world.rng.Range(-0.6f, 0.6f);
                [[fallthrough]];
            case Mover::Straight:
            case Mover::Blinker:
                u.moving = u.allowedSpeed > 0.0f;
                u.x += std::cos(u.moveAngle) * u.allowedSpeed * dt;
                u.y += std::sin(u.moveAngle) * u.allowedSpeed * dt;
                break;
            case Mover::Chaser:
            {
                Point const to = Sub(Point{world.bot.x, world.bot.y}, Point{u.x, u.y});
                float const distance = Length(to);
                float const step = std::min(u.allowedSpeed * dt, std::max(0.0f, distance - u.closesTo));
                u.moving = step > 0.001f;
                if (u.moving)
                {
                    u.moveAngle = std::atan2(to.y, to.x);
                    u.x += to.x / distance * step;
                    u.y += to.y / distance * step;
                }
                break;
            }
            case Mover::HomeRunner:
            {
                Point const to = Sub(Point{u.homeX, u.homeY}, Point{u.x, u.y});
                float const distance = Length(to);
                if (distance <= u.allowedSpeed * dt || u.allowedSpeed <= 0.0f)
                {
                    u.x = u.homeX;
                    u.y = u.homeY;
                    u.state = UnitState::Free;
                    u.moving = false;
                    body.mover = Mover::Stand;
                    break;
                }
                u.moving = true;
                u.moveAngle = std::atan2(to.y, to.x);
                u.x += to.x / distance * u.allowedSpeed * dt;
                u.y += to.y / distance * u.allowedSpeed * dt;
                break;
            }
        }
        if (body.mover == Mover::Blinker && world.rng.Chance(0.07f))
        {
            u.x += std::cos(u.moveAngle + 1.57f) * 10.0f;
            u.y += std::sin(u.moveAngle + 1.57f) * 10.0f;
        }
        if (u.moving)
            u.facing = u.moveAngle;
    }
}

// One step: the rule's decision, every invariant checked on it, then the world played forward
Output PlayStep(World& world, Run& run, bool isStatic)
{
    Lapse(run.list, run.now);
    bool ended = false;
    for (std::size_t e = 0; e < run.list.count; ++e)
        ended = ended || Ended(run.list.entries[e].endsAtMs, run.now);
    Check(7, !ended, "an entry past its lapse is still in the list");

    std::size_t const unitCount = std::min(world.bodies.size(), run.units.size());
    for (std::size_t u = 0; u < unitCount; ++u)
        run.units[u] = world.bodies[u].unit;
    Input in;
    in.bot = world.bot;
    in.units = run.units.data();
    in.unitCount = unitCount;
    in.entries = run.list.entries.data();
    in.entryCount = run.list.count;
    in.defaultRank = RankOf(Rank::DefaultKeepOut);
    in.memory = run.memory;
    in.nowMs = run.now;
    Point const from{world.bot.x, world.bot.y};

    GroundLog log;
    auto ground = [&](float angle, float yards)
    {
        GroundAnswer const answer = GroundOf(world, from, angle, yards);
        ++log.calls;
        log.angle = angle;
        log.yards = yards;
        log.answer = answer;
        if (!Passes(answer, yards))
        {
            long const index = std::lround(angle / (TWO_PI / static_cast<float>(DIRECTIONS)));
            refusedNow |=
                1u << static_cast<std::uint32_t>((index % static_cast<long>(DIRECTIONS) + DIRECTIONS) % DIRECTIONS);
        }
        return answer;
    };
    refusedNow = 0;
    std::size_t const before = allocations;
    Output const out = Decide(in, ground);
    std::size_t const allocated = allocations - before;
    GroundLog again;
    auto groundAgain = [&](float angle, float yards)
    {
        ++again.calls;
        return GroundOf(world, from, angle, yards);
    };
    Output const twin = Decide(in, groundAgain);

    Decision const& d = out.decision;
    Prepared const& p = out.prepared;
    Trace(out, currentStep);
    // 1
    if (d.move == Move::Go)
    {
        bool const tested = log.calls > 0 && log.angle == d.angle && log.yards == d.yards &&
                            Passes(log.answer, d.yards) && log.answer.endX == d.endX && log.answer.endY == d.endY &&
                            log.answer.endZ == d.endZ && d.yards == world.bot.speed * ORDER_SECONDS;
        Check(1, tested, "an order for a stretch the ground did not pass in full");
    }
    // 2, 3
    CheckRanks(world, out, in.memory.lastDirection);
    // 4, counted by angle: A, then B more than 7.5 degrees from A, then back within 7.5 of A. Exempt are a return the
    // ground forced (it refused B in this step, or A in the step before) and a turn that a rank which can be kept
    // forced (the last direction would have broken it: B in this step, or A in the step before), and (AS.23) one
    // wobble while the bot is getting out of something every option breaks (inside in the step of B and of the return;
    // once per stay inside)
    int const value = MoveValue(d);
    if (!insideNow)
        run.insideWobbled = false;
    bool const alternates =
        run.previous[0] != -2 && Apart(run.previous[0], run.previous[1]) && !Apart(run.previous[0], value);
    bool const forced = alternates && ((IsDirection(run.previous[1]) && (refusedNow & (1u << run.previous[1]))) ||
                                       (IsDirection(value) && (run.previousRefused & (1u << value))));
    // The layer's wobble row (AS5c) asks the header's test in every world: the same A, B, A, the same return forced
    Check(4,
          Wobbles(AsMove(run.previous[0]), AsMove(run.previous[1]), AsMove(value), run.previousRefused, refusedNow) ==
              (alternates && !forced),
          "the wobble row's test differs from invariant 4's");
    if (isStatic)
    {
        bool const sidestep =
            alternates && !forced && ((IsDirection(run.previous[1]) && lastForcedOff) || run.previousForcedOff);
        bool const inside = alternates && !forced && !sidestep && insideNow && run.previousInside && !run.insideWobbled;
        if (forced || sidestep || inside)
        {
            std::size_t const kind = forced ? 0 : sidestep ? 1 : 2;
            ++exempted[kind];
            worldExempted[kind] = true;
            run.insideWobbled = run.insideWobbled || inside;
        }
        if (alternates && Traced())
            std::printf("   invariant 4: %d -> %d -> %d, %s\n", run.previous[0], run.previous[1], value,
                        forced     ? "exempt: the ground forced the return"
                        : sidestep ? "exempt: a sidestep forced by a rank that can be kept"
                        : inside   ? "exempt: the one wobble getting out of something every option breaks"
                                   : "FAILS");
        Check(4, !alternates || forced || sidestep || inside,
              "the direction alternates in a world that does not change");
    }
    run.previous[0] = run.previous[1];
    run.previous[1] = value;
    run.previousRefused = refusedNow;
    run.previousForcedOff = lastForcedOff;
    run.previousInside = insideNow;
    // 5, 6
    CheckPrediction(out);
    // 7
    if (run.list.count == 0)
        Check(7, d.move == Move::None && out.report.state == State::Inactive && log.calls == 0 && !Active(run.list),
              "an empty list ordered or tested something");
    // 8
    Check(8, run.oracle.Step(out, run.now) == out.report.noProgress, "no progress not said, or said without cause");
    // 9
    CheckReport(out);
    // 10
    Check(10,
          allocated == 0 && log.calls == out.groundTests && out.groundTests <= GROUND_TESTS_MAX &&
              out.groundTests <= out.refused + 1 && p.unitCount <= UNITS_MAX && p.listCount <= LIST_MAX &&
              p.entryCount <= ENTRIES_MAX,
          "a step allocated, or tested more ground than it ordered on");
    // 11
    Check(11, SameOutput(out, twin) && again.calls == log.calls, "the same inputs gave another decision");

    run.memory = out.memory;
    if (d.move == Move::Go)
    {
        Point const to = Add(from, Scale(Direction(d.candidate), world.bot.speed * STEP_SECONDS));
        bool crosses = false;
        for (Wall const& wall : world.walls)
            crosses = crosses || Crosses(from, to, wall);
        Check(1, !crosses, "the bot walked through a wall");
        world.bot.x = to.x;
        world.bot.y = to.y;
        world.bot.facing = d.angle;
    }
    if (world.placeOn && Length(Sub(Point{world.bot.x, world.bot.y}, world.place)) <= world.placeRange + 0.01f)
        run.reached = true;
    for (std::size_t e = 0; e < p.entryCount; ++e)
        if (p.entries[e].rank == RankOf(Rank::TestKeepOut) && out.report.entries[e].state == EntryState::Broken)
        {
            ++run.topBroken;
            break;
        }
    if (out.report.noProgress)
        ++run.noProgress;
    MoveBodies(world);
    run.now += STEP_MS;
    return out;
}

template <typename Each>
Run Play(World& world, Script& script, int steps, Each&& each)
{
    Run run;
    for (int step = 0; step < steps; ++step)
    {
        currentStep = step;
        bool const renewing = script.stopRenewAt < 0 || step < script.stopRenewAt;
        if (step % RENEW_STEPS == 0 && renewing && !script.walk.empty())
            Replace(run.list, SOURCE_WALK, script.walk.data(), script.walk.size(), run.now, RENEW_LAPSE_MS);
        bool const casting =
            step == script.castAt || (script.castAt >= 0 && script.castEvery > 0 && step > script.castAt &&
                                      (step - script.castAt) % script.castEvery == 0);
        if (casting)
        {
            if (step == script.castAt)
                script.castPoint = {world.bot.x, world.bot.y};
            Entry hold;
            hold.anchor = Anchor::Point;
            hold.x = script.castPoint.x;
            hold.y = script.castPoint.y;
            hold.kind = Kind::Within;
            hold.range = 0.3f;
            hold.rank = RankOf(Rank::TestHoldStill);
            Replace(run.list, SOURCE_CAST, &hold, 1, run.now, 2400);
        }
        if (step == script.emptyAt)
        {
            Empty(run.list);
            script.stopRenewAt = step;
            script.castEvery = 0;
            Check(7, !Active(run.list), "a death left entries in the list");
        }
        world.bot.canMove = !(step >= script.stunFrom && step < script.stunTo);
        if (world.voidOn && step == world.voidEnds)
            world.voidOn = false;
        Output const out = PlayStep(world, run, world.isStatic);
        each(step, out, run);
    }
    currentStep = -1;
    return run;
}

Entry PointEntry(Point at, Kind kind, float range, Rank rank)
{
    Entry entry;
    entry.anchor = Anchor::Point;
    entry.x = at.x;
    entry.y = at.y;
    entry.kind = kind;
    entry.range = range;
    entry.rank = RankOf(rank);
    return entry;
}

Entry UnitEntry(std::uint64_t id, Kind kind, float range, Rank rank)
{
    Entry entry;
    entry.anchor = Anchor::Unit;
    entry.unitId = id;
    entry.kind = kind;
    entry.range = range;
    entry.rank = RankOf(rank);
    return entry;
}

Body Enemy(std::uint64_t id, Point at, float aggroReach = 0.0f)
{
    Body body;
    Unit& u = body.unit;
    u.id = id;
    u.side = Side::Enemy;
    u.x = at.x;
    u.y = at.y;
    u.lastX = at.x;
    u.lastY = at.y;
    u.homeX = at.x;
    u.homeY = at.y;
    u.allowedSpeed = 7.0f;
    u.aggroReach = aggroReach;
    u.closesTo = 5.0f;
    return body;
}

World OpenWorld(Point bot, float speed = 7.0f)
{
    World world(SEED);
    world.bot.x = bot.x;
    world.bot.y = bot.y;
    world.bot.speed = speed;
    world.bot.canMove = true;
    return world;
}

void SetPlace(World& world, Script& script, Point place, Rank rank = Rank::TestPlace)
{
    world.placeOn = true;
    world.place = place;
    script.walk.push_back(PointEntry(place, Kind::Within, world.placeRange, rank));
}

float DistanceTo(World const& world, Point at) { return Length(Sub(Point{world.bot.x, world.bot.y}, at)); }

void NoStep(int, Output const&, Run const&) {}

// §4: a place to go is an entry; the bot reaches it and stands
void CasePlace()
{
    currentCase = "place";
    World world = OpenWorld({0.0f, 0.0f});
    world.isStatic = true;
    Script script;
    SetPlace(world, script, {30.0f, 10.0f});
    int reachedAt = -1;
    bool stood = true;
    Play(world, script, 45,
         [&](int step, Output const& out, Run const& run)
         {
             if (reachedAt >= 0)
                 stood = stood && out.decision.move == Move::Stand && out.report.state == State::Held;
             else if (run.reached)
                 reachedAt = step;
         });
    Check(0, reachedAt >= 0 && reachedAt <= 30, "place: the bot reaches its place");
    Check(0, stood, "place: the bot stands once there, and the report says held");
}

// §4: a band is two entries on one anchor; the bot goes into it and stays as the unit moves
void CaseBand()
{
    currentCase = "band";
    World world = OpenWorld({25.0f, 0.0f});
    world.isStatic = true;
    world.bodies.push_back(Enemy(1, {0.0f, 0.0f}));
    Script script;
    script.walk.push_back(UnitEntry(1, Kind::Within, 15.0f, Rank::TestBand));
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 8.0f, Rank::TestBand));
    Play(world, script, 30, NoStep);
    float const distance = DistanceTo(world, {0.0f, 0.0f});
    Check(0, distance >= 8.0f && distance <= 15.0f, "band: the bot ends in the band of a standing unit");

    World moving = OpenWorld({12.0f, 0.0f});
    Body walker = Enemy(1, {0.0f, 0.0f});
    walker.mover = Mover::Straight;
    walker.unit.allowedSpeed = 2.5f;
    walker.unit.moving = true;
    walker.unit.moveAngle = 1.5708f;
    moving.bodies.push_back(walker);
    bool inBand = true;
    Play(moving, script, 60,
         [&](int step, Output const&, Run const&)
         {
             Unit const& u = moving.bodies[0].unit;
             float const d = DistanceTo(moving, {u.x, u.y});
             if (step > 3)
                 inBand = inBand && d >= 7.5f && d <= 15.5f;
         });
    Check(0, inBand, "band: the bot stays in the band of a moving unit");
}

// §4: two ranges on one unit at two ranks; the lower gives way, the higher holds
void CaseTwoRanges()
{
    currentCase = "two-ranges";
    World world = OpenWorld({12.0f, 0.0f});
    world.isStatic = true;
    world.bodies.push_back(Enemy(1, {0.0f, 0.0f}));
    Script script;
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 5.0f, Rank::TestKeepOut));
    SetPlace(world, script, {-10.0f, 0.0f}, Rank::TestBand);
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 20.0f, Rank::TestPlace));
    float closest = 100.0f;
    bool lowBroken = false;
    Run const run = Play(world, script, 60,
                         [&](int, Output const& out, Run const&)
                         {
                             closest = std::min(closest, DistanceTo(world, {0.0f, 0.0f}));
                             lowBroken = lowBroken || out.report.entries[2].state == EntryState::Broken;
                         });
    Check(0, closest >= 5.0f - 0.01f, "two-ranges: the high range holds");
    Check(0, run.reached && lowBroken, "two-ranges: the low range gives way to the place");
}

// §4: holding still at a middle rank until the higher keep-out would break
void CaseHoldStill()
{
    currentCase = "hold-still";
    World world = OpenWorld({0.0f, 0.0f});
    Body walker = Enemy(1, {40.0f, 0.0f});
    walker.mover = Mover::Straight;
    walker.unit.allowedSpeed = 2.5f;
    walker.unit.moving = true;
    walker.unit.moveAngle = 3.14159265f;
    world.bodies.push_back(walker);
    Script script;
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 5.0f, Rank::TestKeepOut));
    script.castAt = 0;
    script.castEvery = 5;
    bool early = false;
    int movedAt = -1;
    Play(world, script, 80,
         [&](int step, Output const& out, Run const&)
         {
             if (out.decision.move != Move::Go || movedAt >= 0)
                 return;
             movedAt = step;
             early = RankBreak(out.prepared, STANDING, RankOf(Rank::TestKeepOut)) <= KEPT_YARDS;
         });
    Check(0, movedAt > 10 && !early, "hold-still: stands until the keep-out would break, then moves");
}

// §4: the default disc at a free creature's place, and at its home while it runs home or fights someone else
void CaseDefaults()
{
    currentCase = "default-place";
    {
        World world = OpenWorld({0.0f, 0.0f});
        world.isStatic = true;
        world.bodies.push_back(Enemy(1, {15.0f, 0.0f}, 10.0f));
        Script script;
        SetPlace(world, script, {30.0f, 0.0f});
        float closest = 100.0f;
        Run const run = Play(world, script, 100, [&](int, Output const&, Run const&)
                             { closest = std::min(closest, DistanceTo(world, {15.0f, 0.0f})); });
        Check(0, closest >= 13.0f - 0.05f && run.reached, "default-place: around the disc to the place");
    }
    currentCase = "default-home";
    {
        World world = OpenWorld({0.0f, 0.0f});
        Body runner = Enemy(1, {15.0f, 25.0f}, 10.0f);
        runner.mover = Mover::HomeRunner;
        runner.unit.state = UnitState::RunsHome;
        runner.unit.homeX = 15.0f;
        runner.unit.homeY = 0.0f;
        runner.unit.allowedSpeed = 2.5f;
        world.bodies.push_back(runner);
        Script script;
        SetPlace(world, script, {30.0f, 0.0f});
        float closest = 100.0f;
        Run const run = Play(world, script, 100, [&](int, Output const&, Run const&)
                             { closest = std::min(closest, DistanceTo(world, {15.0f, 0.0f})); });
        Check(0, closest >= 13.0f - 0.05f && run.reached, "default-home: around the home point to the place");
    }
    currentCase = "defaults";
    std::array<Unit, 8> units{};
    for (std::size_t i = 0; i < units.size(); ++i)
    {
        units[i] = Enemy(10 + i, {static_cast<float>(i) * 5.0f, 20.0f}, 10.0f).unit;
        units[i].homeX = -50.0f;
        units[i].homeY = -50.0f;
    }
    units[1].state = UnitState::RunsHome;
    units[2].state = UnitState::FightsOther;
    units[3].state = UnitState::FightsBot;
    units[3].targetsBot = true;
    units[4].side = Side::Ally;
    units[5].aggroReach = 0.0f;
    std::array<Entry, 3> overrides{UnitEntry(16, Kind::DefaultDrop, 0.0f, Rank::TestPlace),
                                   UnitEntry(17, Kind::DefaultRank, 0.0f, Rank::TestKeepOut),
                                   UnitEntry(17, Kind::DefaultDrop, 0.0f, Rank::TestPlace)};
    std::array<Entry, UNITS_MAX> made{};
    std::size_t const count = AddDefaults(units.data(), units.size(), overrides.data(), overrides.size(),
                                          RankOf(Rank::DefaultKeepOut), 0.0f, made.data(), made.size());
    bool const shape = count == 4 && made[0].unitId == 10 && made[0].anchor == Anchor::Unit &&
                       made[0].rank == RankOf(Rank::DefaultKeepOut) && made[0].range == 13.0f &&
                       made[1].anchor == Anchor::Point && made[1].x == -50.0f && made[2].anchor == Anchor::Point &&
                       made[2].y == -50.0f && made[3].unitId == 17 && made[3].rank == RankOf(Rank::TestKeepOut) &&
                       made[3].kind == Kind::FartherThan;
    Check(0, shape, "defaults: place while free, home while running home or fighting another, none else; overrides");

    // AS.24: with a pet out the margin grows by the distance the pet follows at, on every default
    currentCase = "default-pet";
    std::size_t const withPet = AddDefaults(units.data(), units.size(), overrides.data(), overrides.size(),
                                            RankOf(Rank::DefaultKeepOut), 4.0f, made.data(), made.size());
    bool petShape = withPet == 4;
    for (std::size_t i = 0; i < withPet; ++i)
        petShape = petShape && made[i].range == units[0].aggroReach + AGGRO_MARGIN_YARDS + 4.0f;
    Check(0, petShape, "default-pet: every default is the reach plus the margin plus the pet's follow distance");
    {
        World world = OpenWorld({0.0f, 0.0f});
        world.isStatic = true;
        world.bot.petYards = 4.0f;
        world.bodies.push_back(Enemy(1, {25.0f, 0.0f}, 10.0f));
        Script script;
        SetPlace(world, script, {50.0f, 0.0f});  // the bot and the place outside the 17 yd disc
        float closest = 100.0f;
        Run const run = Play(world, script, 100, [&](int, Output const&, Run const&)
                             { closest = std::min(closest, DistanceTo(world, {25.0f, 0.0f})); });
        Check(0, closest >= 17.0f - 0.05f && run.reached, "default-pet: around the wider disc to the place");
    }
}

// AS5d's hold-range: a keep-out of a chaser's strike reach (5 yd) holds while a place behind the bot pulls it back,
// because the chaser is predicted to come on to where its chase ends (3 yd), not to stop at the keep-out's edge. The
// bot is faster (7 against 6 yd/s); it may run round the place but never lets the chaser inside 5 yd
void CaseHoldChaser()
{
    currentCase = "hold-chaser";
    World world = OpenWorld({0.0f, 0.0f});
    Body chaser = Enemy(1, {15.0f, 0.0f});
    chaser.mover = Mover::Chaser;
    chaser.unit.targetsBot = true;
    chaser.unit.state = UnitState::FightsBot;
    chaser.unit.allowedSpeed = 6.0f;
    chaser.unit.closesTo = 3.0f;
    chaser.unit.moving = true;
    chaser.unit.moveAngle = 3.14159265f;
    world.bodies.push_back(chaser);
    Script script;
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 5.0f, Rank::TestKeepOut));
    script.walk.push_back(PointEntry({-5.0f, 0.0f}, Kind::Within, 2.0f, Rank::TestPlace));
    float closest = 100.0f;
    Play(world, script, 150,
         [&](int, Output const&, Run const&)
         {
             Unit const& u = world.bodies[0].unit;
             closest = std::min(closest, DistanceTo(world, {u.x, u.y}));
         });
    Check(0, closest >= 5.0f - 0.05f, "hold-chaser: a keep-out of the strike reach holds against a slower chaser");
}

// Invariant 7: an entry not renewed lapses, the lapse is capped, death and teleport empty the list
void CaseLapse()
{
    currentCase = "lapse";
    List list;
    Entry entry = PointEntry({1.0f, 1.0f}, Kind::Within, 1.0f, Rank::TestPlace);
    Replace(list, SOURCE_WALK, &entry, 1, 1000, 1000);
    Lapse(list, 1999);
    Check(7, list.count == 1, "an entry lapsed before its time");
    Lapse(list, 2000);
    Check(7, list.count == 0 && !Active(list), "an entry not renewed did not lapse");
    Replace(list, SOURCE_WALK, &entry, 1, 1000, 60000);
    Lapse(list, 1000 + LAPSE_CAP_MS);
    Check(7, list.count == 0, "the lapse is not capped");
    std::uint32_t const nearWrap = 0xFFFFFF00u;
    Replace(list, SOURCE_WALK, &entry, 1, nearWrap, 1000);
    Lapse(list, nearWrap + 500);
    Check(7, list.count == 1, "the lapse is wrong across the clock's wrap");
    Lapse(list, nearWrap + 1000);
    Check(7, list.count == 0, "the lapse is wrong across the clock's wrap");
    Replace(list, SOURCE_WALK, &entry, 1, 1000, 1000);
    Replace(list, SOURCE_CAST, &entry, 1, 1000, 1000);
    Clear(list, SOURCE_WALK);
    Check(7, list.count == 1 && list.entries[0].source == SOURCE_CAST, "clearing a source took another's entries");
    Empty(list);
    Check(7, !Active(list), "death or teleport left entries");
    std::uint32_t calls = 0;
    Input in;
    in.bot.speed = 7.0f;
    Output const out = Decide(in,
                              [&](float, float)
                              {
                                  ++calls;
                                  return GroundAnswer{};
                              });
    Check(7, out.decision.move == Move::None && out.report.state == State::Inactive && calls == 0,
          "an empty list ordered or tested something");

    // Live: entries not renewed on a waiting trip end, and the bot is left alone after
    World world = OpenWorld({0.0f, 0.0f});
    Script script;
    SetPlace(world, script, {40.0f, 0.0f});
    script.stopRenewAt = 6;
    bool inactiveAfter = true;
    Play(world, script, 30,
         [&](int step, Output const& o, Run const&)
         {
             if (step >= 15)
                 inactiveAfter = inactiveAfter && o.decision.move == Move::None;
         });
    Check(7, inactiveAfter, "entries not renewed still steer the bot");
}

// Invariant 1 and §11: a wall refuses the blocked directions, the next best runs along it
void CaseWall()
{
    currentCase = "wall";
    World world = OpenWorld({0.0f, 0.0f});
    world.isStatic = true;
    world.walls.push_back({{10.0f, -10.0f}, {10.0f, 3.0f}});
    Script script;
    SetPlace(world, script, {20.0f, 6.0f});
    bool refusedSome = false;
    Run const run = Play(world, script, 80,
                         [&](int, Output const& out, Run const&) { refusedSome = refusedSome || out.refused > 0; });
    Check(0, run.reached && refusedSome, "wall: runs along the wall and reaches the place behind it");
}

// Invariant 8: a pocket whose way out leads away; no progress is said
void CasePocket()
{
    currentCase = "pocket";
    World world = OpenWorld({0.0f, 0.0f});
    world.isStatic = true;
    world.walls.push_back({{6.0f, -5.0f}, {6.0f, 5.0f}});
    world.walls.push_back({{-4.0f, 5.0f}, {6.0f, 5.0f}});
    world.walls.push_back({{-4.0f, -5.0f}, {6.0f, -5.0f}});
    Script script;
    SetPlace(world, script, {30.0f, 0.0f});
    int saidAt = -1;
    Play(world, script, 50,
         [&](int step, Output const& out, Run const&)
         {
             if (saidAt < 0 && out.report.noProgress && out.report.state == State::NoProgress)
                 saidAt = step;
         });
    Check(8, saidAt >= 15 && saidAt <= 40, "pocket: no progress is said after the set time");
}

// §8 and §9: no ground, cannot move, unknown ground (refused, blocked)
void CaseStates()
{
    currentCase = "states";
    World world = OpenWorld({0.0f, 0.0f});
    world.voidOn = true;
    world.voidRadius = 2.0f;
    Script script;
    SetPlace(world, script, {30.0f, 0.0f});
    Output first;
    Play(world, script, 1, [&](int, Output const& out, Run const&) { first = out; });
    Check(0, first.decision.move == Move::None && first.report.state == State::NoGround, "states: no ground");

    World stunned = OpenWorld({0.0f, 0.0f});
    Script stun;
    SetPlace(stunned, stun, {30.0f, 0.0f});
    stun.stunFrom = 0;
    stun.stunTo = 5;
    Play(stunned, stun, 1, [&](int, Output const& out, Run const&) { first = out; });
    Check(0, first.decision.move == Move::None && first.report.state == State::CannotMove && first.groundTests == 0,
          "states: cannot move");

    World unknown = OpenWorld({0.0f, 0.0f});
    unknown.unknownOn = true;
    unknown.unknownWidth = TWO_PI + 1.0f;
    Script far;
    SetPlace(unknown, far, {30.0f, 0.0f});
    Play(unknown, far, 1, [&](int, Output const& out, Run const&) { first = out; });
    Check(0,
          first.decision.move == Move::Stand && first.report.state == State::Blocked &&
              first.refused == first.groundTests && first.groundTests > 0,
          "states: unknown ground is refused, and the bot stands blocked");
}

// Invariant 6: a chaser closes on the bot's predicted place, whichever way the bot goes, and stops at strike reach
void CaseChaser()
{
    currentCase = "chaser";
    World world = OpenWorld({0.0f, 0.0f});
    Body chaser = Enemy(1, {10.0f, 0.0f});
    chaser.mover = Mover::Chaser;
    chaser.unit.targetsBot = true;
    chaser.unit.state = UnitState::FightsBot;
    chaser.unit.moving = true;
    chaser.unit.moveAngle = 0.0f;  // its last move led away: a chaser is predicted by its target, not its course
    world.bodies.push_back(chaser);
    Body slow = Enemy(2, {-12.0f, 3.0f});
    slow.mover = Mover::Chaser;
    slow.unit.targetsBot = true;
    slow.unit.state = UnitState::FightsBot;
    slow.unit.allowedSpeed = 2.5f;
    slow.unit.moving = true;
    slow.unit.moveAngle = 1.5708f;
    world.bodies.push_back(slow);
    Script script;
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 8.0f, Rank::TestKeepOut));
    script.walk.push_back(UnitEntry(2, Kind::FartherThan, 8.0f, Rank::TestKeepOut));
    Play(world, script, 20, NoStep);
}

// Invariant 5: a jump in place changes the place only
void CaseBlink()
{
    currentCase = "blink";
    World world = OpenWorld({0.0f, 0.0f});
    Body still = Enemy(1, {10.0f, 0.0f});
    still.unit.lastX = -2.0f;  // it blinked 12 yd and stands
    world.bodies.push_back(still);
    Body runner = Enemy(2, {0.0f, 15.0f});
    runner.mover = Mover::Straight;
    runner.unit.moving = true;
    runner.unit.lastY = 3.0f;  // a charge of 12 yd, then its run
    world.bodies.push_back(runner);
    Script script;
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 6.0f, Rank::TestKeepOut));
    script.walk.push_back(UnitEntry(2, Kind::FartherThan, 6.0f, Rank::TestKeepOut));
    Play(world, script, 1, NoStep);
}

// Invariant 5, the speed itself (§3): a unit moves at its spline's own speed (a walking spline sets no walk flag),
// never above its top speed (a charge, jump, knockback or flight path is not carried forward); off a spline walk or run
// by the flag; 0 if it cannot move
void CaseAllowedSpeed()
{
    currentCase = "blink";
    auto speed = [](bool canMove, bool onSpline, float splineSpeed, bool walkFlag, float top)
    {
        SpeedOf in;
        in.canMove = canMove;
        in.onSpline = onSpline;
        in.splineSpeed = splineSpeed;
        in.walkFlag = walkFlag;
        in.walk = 2.0f;
        in.top = top;
        return AllowedSpeed(in);
    };
    auto same = [](float a, float b) { return std::fabs(a - b) <= EPS; };
    Check(0, same(speed(true, true, 2.0f, false, 6.0f), 2.0f),
          "allowed-speed: a walking spline without the flag walks");
    Check(0, same(speed(true, true, 7.0f, false, 7.0f), 7.0f), "allowed-speed: a running spline runs");
    Check(5, same(speed(true, true, 42.0f, false, 7.0f), 7.0f), "allowed-speed: a charge carried forward at its speed");
    Check(5, same(speed(true, true, 32.0f, false, 7.0f), 7.0f), "allowed-speed: a flight path above the top speed");
    Check(5, same(speed(true, true, 7.0f, false, 3.5f), 3.5f), "allowed-speed: a slow not counted on a spline");
    Check(0, same(speed(true, false, 0.0f, true, 7.0f), 2.0f), "allowed-speed: off a spline the walk flag walks");
    Check(0, same(speed(true, false, 0.0f, false, 7.0f), 7.0f), "allowed-speed: off a spline it runs");
    Check(0, same(speed(true, true, 0.0f, false, 7.0f), 7.0f), "allowed-speed: a spline without a speed runs");
    Check(5, speed(false, true, 7.0f, false, 7.0f) == 0.0f, "allowed-speed: a unit that cannot move has a speed");
}

// Invariant 9: holds, breaks in so many seconds, broken by so many yards, all from the world the step saw
void CaseBreaksIn()
{
    currentCase = "breaks-in";
    World world = OpenWorld({0.0f, 0.0f});
    Body walker = Enemy(1, {20.0f, 0.0f});
    walker.mover = Mover::Straight;
    walker.unit.moving = true;
    walker.unit.moveAngle = 3.14159265f;
    world.bodies.push_back(walker);
    Script script;
    script.walk.push_back(UnitEntry(1, Kind::FartherThan, 5.0f, Rank::TestKeepOut));
    script.walk.push_back(PointEntry({10.0f, 0.0f}, Kind::Within, 1.5f, Rank::TestPlace));
    script.walk.push_back(PointEntry({-40.0f, 0.0f}, Kind::FartherThan, 5.0f, Rank::TestBand));
    script.stunFrom = 0;
    script.stunTo = 5;
    Output out;
    Play(world, script, 1, [&](int, Output const& o, Run const&) { out = o; });
    EntryReport const& coming = out.report.entries[0];
    EntryReport const& place = out.report.entries[1];
    EntryReport const& far = out.report.entries[2];
    Check(9, coming.state == EntryState::BreaksIn && std::fabs(coming.seconds - 15.0f / 7.0f) < 0.02f,
          "breaks-in: the coming unit's keep-out breaks in 2.14 s");
    Check(9, place.state == EntryState::Broken && std::fabs(place.yards - 8.5f) < 0.01f && !place.closing,
          "breaks-in: the place is broken by 8.5 yd and not closing while the bot cannot move");
    Check(9, far.state == EntryState::Holds, "breaks-in: the far keep-out holds");
}

// Invariant 3: standing keeps everything, so the bot stands even though it went somewhere last
void CaseStandWhenHeld()
{
    currentCase = "stand-when-held";
    std::array<Entry, 1> entries{PointEntry({50.0f, 50.0f}, Kind::FartherThan, 5.0f, Rank::TestKeepOut)};
    Input in;
    in.bot.speed = 7.0f;
    in.entries = entries.data();
    in.entryCount = entries.size();
    in.memory.started = true;
    in.memory.lastDirection = 3;
    World world = OpenWorld({0.0f, 0.0f});
    Output const out = Decide(in, [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); });
    CheckRanks(world, out, in.memory.lastDirection);
    Check(3, out.decision.move == Move::Stand && out.groundTests == 0, "standing keeps every entry and the bot moves");
}

// Invariant 4: a place between two directions, a disc on the way; the direction does not alternate
void CaseBetweenDirections()
{
    currentCase = "between-directions";
    World world = OpenWorld({0.0f, 0.0f});
    world.isStatic = true;
    Script script;
    SetPlace(world, script, {60.0f * std::cos(0.1309f), 60.0f * std::sin(0.1309f)});
    Play(world, script, 50, NoStep);

    World disc = OpenWorld({0.0f, 0.0f});
    disc.isStatic = true;
    disc.bodies.push_back(Enemy(1, {20.0f, 1.0f}, 8.0f));
    Script around;
    SetPlace(disc, around, {45.0f, 0.0f});
    Play(disc, around, 60, NoStep);

    World edge = OpenWorld({15.2f, 0.0f});
    edge.isStatic = true;
    edge.bodies.push_back(Enemy(1, {0.0f, 0.0f}));
    Script band;
    band.walk.push_back(UnitEntry(1, Kind::Within, 15.0f, Rank::TestBand));
    Play(edge, band, 20, NoStep);
}

// Invariant 10: the counts are capped, nothing is allocated, open floor costs one ground test
void CaseCounts()
{
    currentCase = "counts";
    World world = OpenWorld({0.0f, 0.0f});
    Script script;
    SetPlace(world, script, {0.0f, 10.0f});  // first, so the capped list keeps it
    for (std::size_t i = 0; i < UNITS_MAX + 8; ++i)
    {
        float const angle = static_cast<float>(i) * 0.4f;
        world.bodies.push_back(Enemy(100 + i, {30.0f * std::cos(angle), 30.0f * std::sin(angle)}, 5.0f));
        script.walk.push_back(UnitEntry(100 + i, Kind::FartherThan, 6.0f, Rank::TestKeepOut));
    }
    Output out;
    Play(world, script, 1, [&](int, Output const& o, Run const&) { out = o; });
    Check(10, out.prepared.unitCount == UNITS_MAX && out.prepared.listCount == LIST_MAX,
          "counts: the units and entries are capped");
    Check(10, out.decision.move == Move::Go && out.groundTests == 1, "counts: open floor costs one ground test");
}

// Invariant 11: the same inputs give the same decision, whenever the rule runs
void CasePure()
{
    currentCase = "pure";
    std::array<Entry, 1> entries{PointEntry({30.0f, 0.0f}, Kind::Within, 1.5f, Rank::TestPlace)};
    std::array<Unit, 1> units{Enemy(1, {15.0f, 2.0f}, 10.0f).unit};
    Input in;
    in.bot.speed = 7.0f;
    in.units = units.data();
    in.unitCount = units.size();
    in.entries = entries.data();
    in.entryCount = entries.size();
    in.defaultRank = RankOf(Rank::DefaultKeepOut);
    in.memory.started = true;
    in.memory.broken = true;
    in.memory.worstRank = RankOf(Rank::TestPlace);
    in.memory.refDepth = 28.5f;
    in.memory.improvedAtMs = 1000;
    in.memory.pushedAtMs = 1000;
    in.nowMs = 2000;
    World world = OpenWorld({0.0f, 0.0f});
    auto ground = [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); };
    Output const first = Decide(in, ground);
    auto const start = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(3))
    {
    }
    Output const second = Decide(in, ground);
    Check(11, SameOutput(first, second), "pure: the same inputs gave another decision");
    Check(11, first.report.stuckMs == 1000 && first.report.quietMs == 0, "pure: the clocks run on the time handed in");
}

// Invariant 2: a candidate that keeps the high rank wins over one that buys the low rank with a high break
void CaseRankOrder()
{
    currentCase = "rank-order";
    World world = OpenWorld({0.0f, 0.0f});
    world.isStatic = true;
    Script script;
    script.walk.push_back(PointEntry({8.0f, 0.5f}, Kind::FartherThan, 3.0f, Rank::TestKeepOut));
    SetPlace(world, script, {20.0f, 0.0f});
    bool keeps = true;
    Play(world, script, 10,
         [&](int, Output const& out, Run const&)
         {
             if (out.decision.move != Move::Go)
                 return;
             // The decision keeps the high rank by its best stop
             float least = std::numeric_limits<float>::max();
             for (std::size_t stop = 1; stop <= STOPS; ++stop)
                 least =
                     std::min(least, RankBreak(out.prepared, out.decision.candidate, RankOf(Rank::TestKeepOut), stop));
             keeps = keeps && least <= RANK_TOLERANCE_YARDS;
         });
    Check(2, keeps, "rank-order: the decision keeps the high rank");
}

// The wobble row's text (AS5c): no comma, the moves and walls first, the entries highest rank first; what a short
// room cannot hold is cut lowest rank first and counted
void CaseWobbleRow()
{
    currentCase = "wobble-row";
    World world = OpenWorld({0.0f, 0.0f});
    Script script;
    SetPlace(world, script, {0.0f, 10.0f});
    for (std::size_t i = 0; i < 6; ++i)
    {
        float const angle = static_cast<float>(i) * 1.0f;
        world.bodies.push_back(Enemy(200 + i, {12.0f * std::cos(angle), 12.0f * std::sin(angle)}, 5.0f));
        script.walk.push_back(UnitEntry(200 + i, Kind::FartherThan, 4.0f, Rank::TestKeepOut));
    }
    Output out;
    Play(world, script, 1, [&](int, Output const& o, Run const&) { out = o; });
    std::array<float, DIRECTIONS> reached{};
    reached[3] = 1.5f;
    std::array<char, WOBBLE_TEXT_MAX> full{};
    WobbleCut const all = WobbleText(full.data(), full.size(), 2, STANDING, 2, out.prepared, 1u << 3, reached.data());
    std::size_t const measured = out.prepared.rankStart[RANKS_MAX];
    Check(4, all.cut == 0 && all.written == measured && measured > 6, "wobble-row: the whole step fits a row");
    Check(4, std::strncmp(full.data(), "wobble 30 s 30 f", 16) == 0 && std::strstr(full.data(), " w45:1.5;"),
          "wobble-row: the moves, the facing and the walls lead");
    Check(4, !std::strchr(full.data(), ','), "wobble-row: a comma would split the row");
    std::array<char, 96> shortText{};
    WobbleCut const cut =
        WobbleText(shortText.data(), shortText.size(), 2, STANDING, 2, out.prepared, 1u << 3, reached.data());
    char const* const plus = std::strstr(shortText.data(), " +");
    Check(4, cut.written > 0 && cut.cut > 0 && cut.written + cut.cut == measured && cut.length < shortText.size(),
          "wobble-row: a short room cuts entries and counts them");
    Check(4,
          plus && std::strncmp(full.data(), shortText.data(), static_cast<std::size_t>(plus - shortText.data())) == 0,
          "wobble-row: the cut keeps the highest ranks (the full text's head)");
    Check(4,
          Wobbles(2, 5, 2, 0, 0) && !Wobbles(2, 5, 2, 0, 1u << 5) && !Wobbles(2, 5, 2, 1u << 2, 0) &&
              Wobbles(2, STANDING, 2, 0, 0) && !Wobbles(NO_MOVE_YET, 5, 2, 0, 0) && !Wobbles(2, 2, 2, 0, 0),
          "wobble-row: A, B, A wobbles unless the ground forced the return");
}

void HandMade()
{
    currentSeed = 0;
    CasePlace();
    CaseBand();
    CaseTwoRanges();
    CaseHoldStill();
    CaseDefaults();
    CaseLapse();
    CaseWall();
    CasePocket();
    CaseStates();
    CaseChaser();
    CaseHoldChaser();
    CaseBlink();
    CaseAllowedSpeed();
    CaseBreaksIn();
    CaseStandWhenHeld();
    CaseBetweenDirections();
    CaseCounts();
    CasePure();
    CaseRankOrder();
    CaseWobbleRow();
}

// A world from its seed: units that stand, move straight, turn, chase, blink and run home; walls, pockets, a void, an
// unknown sector; the walk's entries, a cast, a stun, a lapse and a death
void MakeWorld(World& world, Script& script)
{
    Generator& g = world.rng;
    world.bot.facing = g.Range(0.0f, TWO_PI);
    float const speedRoll = g.Range(0.0f, 1.0f);
    world.bot.speed = speedRoll < 0.75f ? 7.0f : (speedRoll < 0.9f ? 14.0f : 2.5f);
    world.bot.canMove = true;
    world.isStatic = g.Chance(0.25f);
    bool const largest = g.Chance(0.1f);
    int const count = largest ? static_cast<int>(UNITS_MAX) : g.Int(0, 12);
    if (g.Chance(0.9f))
    {
        float const angle = g.Range(0.0f, TWO_PI);
        float const distance = g.Range(25.0f, 60.0f);
        SetPlace(world, script, {std::cos(angle) * distance, std::sin(angle) * distance});
    }
    constexpr std::array<float, 3> speeds{2.5f, 7.0f, 14.0f};
    for (int i = 0; i < count; ++i)
    {
        float const angle = g.Range(0.0f, TWO_PI);
        float const distance = g.Range(6.0f, 45.0f);
        Body body =
            Enemy(100 + static_cast<std::uint64_t>(i), {std::cos(angle) * distance, std::sin(angle) * distance});
        Unit& u = body.unit;
        bool const enemy = g.Chance(0.85f);
        u.side = enemy ? Side::Enemy : Side::Ally;
        u.allowedSpeed = g.Chance(0.05f) ? 0.0f : speeds[static_cast<std::size_t>(g.Int(0, 2))];
        u.facing = g.Range(0.0f, TWO_PI);
        u.moveAngle = g.Range(0.0f, TWO_PI);
        u.closesTo = g.Range(3.0f, 6.0f);
        u.attacksFromRange = g.Chance(0.3f);
        u.aggroReach = enemy && g.Chance(0.6f) ? g.Range(5.0f, 20.0f) : 0.0f;
        float const roll = world.isStatic ? (enemy && g.Chance(0.1f) ? 0.99f : 0.0f) : g.Range(0.0f, 1.0f);
        if (roll < 0.3f)
            body.mover = Mover::Stand;
        else if (roll < 0.5f)
            body.mover = Mover::Straight;
        else if (roll < 0.7f)
            body.mover = Mover::Turner;
        else if (roll < 0.8f)
            body.mover = enemy ? Mover::Chaser : Mover::Turner;
        else if (roll < 0.85f)
            body.mover = Mover::Blinker;
        else if (roll < 0.95f)
            body.mover = enemy ? Mover::HomeRunner : Mover::Straight;
        else
        {
            body.mover = Mover::Stand;
            if (enemy)
                u.state = UnitState::FightsOther;
        }
        if (body.mover == Mover::Chaser)
        {
            u.targetsBot = true;
            u.state = UnitState::FightsBot;
        }
        if (body.mover == Mover::HomeRunner)
            u.state = UnitState::RunsHome;
        if (u.state == UnitState::RunsHome || u.state == UnitState::FightsOther)
        {
            float const homeAngle = g.Range(0.0f, TWO_PI);
            float const homeDistance = g.Range(10.0f, 30.0f);
            u.homeX = u.x + std::cos(homeAngle) * homeDistance;
            u.homeY = u.y + std::sin(homeAngle) * homeDistance;
        }
        u.moving = (body.mover == Mover::Straight || body.mover == Mover::Turner || body.mover == Mover::Blinker) &&
                   u.allowedSpeed > 0.0f;
        world.bodies.push_back(body);
    }
    int const keepOutsMax = largest ? 26 : 6;
    int keepOuts = 0;
    for (int i = 0; i < count && keepOuts < keepOutsMax; ++i)
        if (g.Chance(largest ? 0.9f : 0.2f))
        {
            Unit const& u = world.bodies[static_cast<std::size_t>(i)].unit;
            script.walk.push_back(
                UnitEntry(u.id, Kind::FartherThan, u.closesTo + g.Range(0.0f, 8.0f), Rank::TestKeepOut));
            ++keepOuts;
        }
    if (count > 0 && g.Chance(0.3f))
    {
        std::uint64_t const id = world.bodies[static_cast<std::size_t>(g.Int(0, count - 1))].unit.id;
        script.walk.push_back(UnitEntry(id, Kind::Within, g.Range(15.0f, 25.0f), Rank::TestBand));
        script.walk.push_back(UnitEntry(id, Kind::FartherThan, g.Range(5.0f, 10.0f), Rank::TestBand));
    }
    if (count > 0 && g.Chance(0.2f))
    {
        Entry behind = UnitEntry(world.bodies[static_cast<std::size_t>(g.Int(0, count - 1))].unit.id, Kind::Within,
                                 1.5f, Rank::TestPlace);
        behind.anchor = Anchor::Offset;
        behind.x = -3.0f;
        script.walk.push_back(behind);
    }
    if (count > 0 && g.Chance(0.15f))
    {
        std::uint64_t const id = world.bodies[static_cast<std::size_t>(g.Int(0, count - 1))].unit.id;
        script.walk.push_back(
            UnitEntry(id, g.Chance(0.5f) ? Kind::DefaultDrop : Kind::DefaultRank, 0.0f, Rank::TestBand));
    }
    if (g.Chance(0.35f))
        for (int i = g.Int(1, 3); i > 0; --i)
        {
            float const angle = g.Range(0.0f, TWO_PI);
            float const distance = g.Range(5.0f, 25.0f);
            float const turn = g.Range(0.0f, TWO_PI);
            float const half = g.Range(2.5f, 12.5f);
            Point const centre{std::cos(angle) * distance, std::sin(angle) * distance};
            Point const along{std::cos(turn) * half, std::sin(turn) * half};
            Wall const wall{Sub(centre, along), Add(centre, along)};
            Point const edge = Sub(wall.b, wall.a);
            float const t = std::clamp(-Dot(wall.a, edge) / Dot(edge, edge), 0.0f, 1.0f);
            if (Length(Add(wall.a, Scale(edge, t))) > 1.5f)
                world.walls.push_back(wall);
        }
    if (g.Chance(0.12f))
    {
        float const open = g.Range(0.0f, TWO_PI);
        Point const forward{std::cos(open), std::sin(open)};
        Point const side{-forward.y, forward.x};
        Point const back = Scale(forward, -4.0f);
        Point const left = Add(back, Scale(side, 4.0f));
        Point const right = Sub(back, Scale(side, 4.0f));
        world.walls.push_back({left, right});
        world.walls.push_back({left, Add(left, Scale(forward, 10.0f))});
        world.walls.push_back({right, Add(right, Scale(forward, 10.0f))});
    }
    if (g.Chance(0.04f))
    {
        world.voidOn = true;
        world.voidRadius = 2.0f;
        world.voidEnds = g.Int(5, 15);
    }
    if (g.Chance(0.1f))
    {
        world.unknownOn = true;
        world.unknownFrom = g.Range(0.0f, TWO_PI);
        world.unknownWidth = g.Range(0.5f, 2.0f);
    }
    if (world.isStatic)
        return;
    if (g.Chance(0.15f))
        script.castAt = g.Int(5, 60);
    if (g.Chance(0.2f))
        script.stopRenewAt = g.Int(20, 100);
    if (g.Chance(0.05f))
        script.emptyAt = g.Int(20, 100);
    if (g.Chance(0.1f))
    {
        script.stunFrom = g.Int(5, 50);
        script.stunTo = script.stunFrom + g.Int(3, 15);
    }
}

void Search(int worlds, bool record)
{
    for (int i = 0; i < worlds; ++i)
    {
        std::uint32_t const seed = SEED + static_cast<std::uint32_t>(i) * 7919u;
        currentSeed = seed;
        currentCase = "search";
        World world(seed);
        Script script;
        MakeWorld(world, script);
        long const failedBefore = tally.failed;
        worldExempted = {};
        Run const run = Play(world, script, WORLD_STEPS, NoStep);
        if (!record)
            continue;
        if (tally.failed > failedBefore && counterexamples++ < 10)
            std::printf("counterexample: seed %u (%ld failing checks)\n", seed, tally.failed - failedBefore);
        for (std::size_t k = 0; k < worldExempted.size(); ++k)
            exemptedWorlds[k] += worldExempted[k] ? 1 : 0;
        std::printf("world %u: %s, top-rank broken %d steps, no progress %d reports%s%s%s\n", seed,
                    world.placeOn ? (run.reached ? "place reached" : "place not reached") : "no place", run.topBroken,
                    run.noProgress, worldExempted[0] ? ", a return the ground forced" : "",
                    worldExempted[1] ? ", a sidestep a kept rank forced" : "",
                    worldExempted[2] ? ", a wobble getting out of what every option breaks" : "");
    }
    currentSeed = 0;
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 13> MUTANTS{{
    {Mutant::NoGround, "takes the best candidate without asking the ground", 1},
    {Mutant::RanksReversed, "compares the ranks in reverse", 2},
    {Mutant::RanksSummed, "sums the ranks", 2},
    {Mutant::LastOverStanding, "prefers the last direction over standing", 3},
    {Mutant::TiesByOrder, "breaks ties by candidate order alone", 4},
    {Mutant::VelocityFromPlaces, "takes a velocity from two places", 5},
    {Mutant::ChaserStraight, "carries a chaser straight on", 6},
    {Mutant::NoLapse, "keeps a list without the lapse", 7},
    {Mutant::NoClock, "reports without the clock", 8},
    {Mutant::LastWorld, "reports from the previous step's world", 9},
    {Mutant::GroundPerCandidate, "tests the ground for every candidate", 10},
    {Mutant::ReadsTime, "reads the time", 11},
    {Mutant::HoldAtKeptRank, "holds the last heading at a rank the best keeps", 2},
}};

void Mutants()
{
    for (MutantRow const& row : MUTANTS)
    {
        Tally const kept = tally;
        tally = Tally{};
        tally.quiet = true;
        mutant = row.mutant;
        HandMade();
        Search(MUTANT_WORLDS, false);
        mutant = Mutant::None;
        Tally const found = tally;
        tally = kept;
        currentCase = "mutants";
        bool const caught = found.failedBy[row.invariant] > 0;
        std::printf("mutant \"%s\": %s by invariant %d (%ld failing checks; failing invariants:", row.rule,
                    caught ? "caught" : "NOT caught", row.invariant, found.failedBy[row.invariant]);
        for (int i = 0; i <= INVARIANTS; ++i)
            if (found.failedBy[i])
                std::printf(" %d", i);
        std::printf(")\n");
        Check(0, caught, "a wrong rule went uncaught");
    }
}

// The largest allowed counts: every unit an enemy, the list full, the defaults added; open floor and a ring of walls
void Timing()
{
    currentCase = "timing";
    for (int pass = 0; pass < 2; ++pass)
    {
        World world(SEED);
        world.bot.speed = 7.0f;
        Script script;
        SetPlace(world, script, {40.0f, 5.0f});
        for (std::size_t i = 0; i < UNITS_MAX; ++i)
        {
            float const angle = static_cast<float>(i) * 0.7f;
            float const distance = 12.0f + static_cast<float>(i % 7) * 4.0f;
            Body body = Enemy(100 + i, {std::cos(angle) * distance, std::sin(angle) * distance}, 8.0f);
            body.unit.moving = i % 2 == 0;
            body.unit.moveAngle = angle + 2.0f;
            body.unit.targetsBot = i % 8 == 0;
            world.bodies.push_back(body);
            if (script.walk.size() < LIST_MAX - 3)
                script.walk.push_back(
                    UnitEntry(100 + i, Kind::FartherThan, 6.0f, i % 3 == 0 ? Rank::TestKeepOut : Rank::TestBand));
        }
        script.walk.push_back(UnitEntry(101, Kind::Within, 25.0f, Rank::TestBand));
        script.walk.push_back(UnitEntry(101, Kind::FartherThan, 8.0f, Rank::TestBand));
        if (pass == 1)
            for (int side = 0; side < 8; ++side)
            {
                float const a = static_cast<float>(side) * TWO_PI / 8.0f;
                float const b = static_cast<float>(side + 1) * TWO_PI / 8.0f;
                world.walls.push_back(
                    {{2.0f * std::cos(a), 2.0f * std::sin(a)}, {2.0f * std::cos(b), 2.0f * std::sin(b)}});
            }
        List list;
        Replace(list, SOURCE_WALK, script.walk.data(), script.walk.size(), 1000, RENEW_LAPSE_MS);
        std::array<Unit, UNITS_MAX> units{};
        for (std::size_t i = 0; i < UNITS_MAX; ++i)
            units[i] = world.bodies[i].unit;
        Input in;
        in.bot = world.bot;
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = list.entries.data();
        in.entryCount = list.count;
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        auto ground = [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); };
        constexpr int calls = 2000;
        Memory memory;
        Output last;
        float sink = 0.0f;
        auto const start = std::chrono::steady_clock::now();
        for (int i = 0; i < calls; ++i)
        {
            in.memory = memory;
            in.nowMs = 1000 + static_cast<std::uint32_t>(i);
            last = Decide(in, ground);
            memory = last.memory;
            sink += last.decision.endX;
        }
        double const us =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / calls;
        std::printf(
            "time per decision at the largest counts (%zu units, %zu entries, %s): %.1f us, %u ground tests, "
            "%u rank breaks a step%s\n",
            last.prepared.unitCount, last.prepared.entryCount, pass == 0 ? "open floor" : "every direction refused", us,
            last.groundTests, last.measured, sink == 12345.0f ? "." : "");
    }
}
}  // namespace

// AS11b: the flight's rows sit in AS.26's order directly under the default keep-out, above the test goals
bool FlightRanksHold()
{
    return RankOf(Rank::DefaultKeepOut) + 1 == RankOf(Rank::FlightHome) &&
           RankOf(Rank::FlightHome) + 1 == RankOf(Rank::FlightReach) &&
           RankOf(Rank::FlightReach) + 1 == RankOf(Rank::FlightTrail) &&
           RankOf(Rank::FlightTrail) < RankOf(Rank::TestBand) &&
           RankOf(Rank::FlightHome) > Steering::RankValue(Steering::WAKE_RANK);
}

int main(int argc, char** argv)
{
    if (argc == 3 && std::strcmp(argv[1], "trace") == 0)
    {
        traceSeed = static_cast<std::uint32_t>(std::strtoul(argv[2], nullptr, 10));
        traceCase = traceSeed ? nullptr : argv[2];
        tally.quiet = true;
        if (traceCase)
            HandMade();
        else
        {
            currentSeed = traceSeed;
            currentCase = "search";
            World world(traceSeed);
            Script script;
            MakeWorld(world, script);
            std::printf("units %zu walls %zu place %s (%.1f, %.1f) static %d speed %.1f\n", world.bodies.size(),
                        world.walls.size(), world.placeOn ? "on" : "off", world.place.x, world.place.y,
                        world.isStatic ? 1 : 0, world.bot.speed);
            for (Body const& body : world.bodies)
                std::printf("  unit %llu at (%.1f, %.1f) mover %d aggro %.1f state %d speed %.1f\n",
                            static_cast<unsigned long long>(body.unit.id), body.unit.x, body.unit.y,
                            static_cast<int>(body.mover), body.unit.aggroReach, static_cast<int>(body.unit.state),
                            body.unit.allowedSpeed);
            for (Entry const& e : script.walk)
                std::printf("  entry unit %llu anchor %d kind %d range %.1f rank %u at (%.1f, %.1f)\n",
                            static_cast<unsigned long long>(e.unitId), static_cast<int>(e.anchor),
                            static_cast<int>(e.kind), e.range, e.rank, e.x, e.y);
            for (Wall const& w : world.walls)
                std::printf("  wall (%.1f, %.1f) - (%.1f, %.1f)\n", w.a.x, w.a.y, w.b.x, w.b.y);
            Play(world, script, WORLD_STEPS, NoStep);
        }
        return 0;
    }
    Check(0, FlightRanksHold(),
          "flight: the default keep-out above the home distance, above the strike reach, above the trail, above the "
          "test goals; none of the flight's rows wakes the AI (AS.26, INTERFACE.md §19.1)");
    HandMade();
    std::printf("hand-made cases: %ld passed, %ld failed\n", tally.passed, tally.failed);
    Search(SEARCH_WORLDS, true);
    std::printf("search: %d worlds of %d steps from seed %u\n", SEARCH_WORLDS, WORLD_STEPS, SEED);
    std::printf(
        "invariant 4 exempted (all cases; search worlds): %ld returns the ground forced (%ld worlds), %ld "
        "sidesteps a kept rank forced (%ld worlds), %ld wobbles getting out of what every option breaks (%ld worlds; "
        "AS.23)\n",
        exempted[0], exemptedWorlds[0], exempted[1], exemptedWorlds[1], exempted[2], exemptedWorlds[2]);
    for (int i = 1; i <= INVARIANTS; ++i)
    {
        std::printf("invariant %d: %ld checks passed, %ld failed; its case \"%s\": %ld passed\n", i, tally.passedBy[i],
                    tally.failedBy[i], OWN_CASE[i], tally.passedInOwnCase[i]);
        currentCase = "invariants";
        Check(0, tally.passedInOwnCase[i] > 0, "an invariant has no passing case of its own");
    }
    Mutants();
    Timing();
    std::printf("counterexamples: %d\n", counterexamples);
    std::printf("steering-rules: %ld passed, %ld failed\n", tally.passed, tally.failed);
    return tally.failed ? 1 : 0;
}
