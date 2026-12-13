/*
 * This file is part of the mod-playerbots module for AzerothCore. See AUTHORS file for Copyright
 * information; released under GNU GPL v2 license, redistribute/modify under version 2 of the License,
 * or (at your option) any later version.
 */

// The steering layer's rule (src/Ai/Steering/SteeringRules.h; INTERFACE.md §6, §12): the hand-made cases of §4,
// generated worlds played step by step with invariants 1 to 11 checked at every step, a counterexample search over
// fixed seeds, each wrong rule of §12 built by the mutant switch and caught, and the time per decision. A fleeing bot
// (AS27a, §19.9): invariants 13 to 19 over generated camps, pockets and corridors with one to five chasers, the two
// recorded moments of the stuck flight as fixed cases, and the decisions of a bot that does not flee pinned. The watch
// (AS16, AS.31, §19.6): invariants 20 to 22 over generated pictures of up to 32 units around a bot that walks, runs or
// rides, each with its own case.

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
constexpr int INVARIANTS = 22;
constexpr int LIVE_INVARIANT = 12;  // §12's one movement: checked live (AS5d), not here
constexpr float EPS = 1e-3f;
// A fleeing bot (AS27a)
constexpr std::uint32_t FLEE_SEED = 20261213;
constexpr int FLEE_WORLDS = 160;
constexpr int FLEE_MUTANT_WORLDS = 60;
constexpr int FLEE_STEPS = 60;
constexpr float FLEE_REACH_YARDS = 5.0f;  // a melee chaser's strike reach
constexpr float CLIP_YARDS = 1.0f;        // invariant 16: a pass at most this deep into melee creatures is a clip
constexpr float ENTERED_YARDS = 0.01f;    // invariants 14 and 16: deeper than this is entered
// Invariant 19: the decisions of the hand-made cases and the search at bf74acc9, before AS27a (none of them flees)
constexpr std::uint64_t NON_FLEEING_FINGERPRINT = 0x87badffee98cb64full;
// The watch (AS16)
constexpr std::uint32_t WATCH_SEED = 20261214;
constexpr int WATCH_WORLDS = 4000;
constexpr int WATCH_MUTANT_WORLDS = 600;
constexpr int WATCH_SAMPLES = 100;  // invariant 21: the next second sampled this often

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
constexpr std::array<char const*, INVARIANTS + 1> OWN_CASE{"",
                                                           "wall",
                                                           "rank-order",
                                                           "stand-when-held",
                                                           "between-directions",
                                                           "blink",
                                                           "chaser",
                                                           "lapse",
                                                           "pocket",
                                                           "breaks-in",
                                                           "counts",
                                                           "pure",
                                                           "",
                                                           "flee-states",
                                                           "flee-beside",
                                                           "flee-between",
                                                           "flee-caster",
                                                           "flee-beside",
                                                           "flee-turn",
                                                           "fingerprint",
                                                           "watch-quiet",
                                                           "watch-reach",
                                                           "watch-friend"};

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
// Invariant 18 (b): a fleeing bot's turns of more than 90 degrees between two steps by their first cause, by the rule's
// own measures, and those of them that came back within 90 degrees of the held direction inside RETURN_STEPS steps.
// A turn with no cause fails (AS.47: turns are counted, not forbidden)
enum TurnCause : std::size_t
{
    TURN_GROUND,    // the ground refused the held direction
    TURN_FILTER,    // the held direction no longer gains while an open direction does
    TURN_KEEP_OUT,  // no direction within 90 degrees of it was as good at the default keep-out
    TURN_REACH,     // ... at the chasers' reach
    TURN_TRAIL,     // ... at the trail, its point gaining
    TURN_OTHER,     // ... at another rank
    TURN_NONE,
    TURN_CAUSES
};
constexpr std::array<char const*, TURN_CAUSES> TURN_CAUSE_NAMES{
    "the ground", "the filter", "the default keep-out", "the chasers' reach", "the trail", "another rank", "no cause"};
constexpr int RETURN_STEPS = 5;
std::array<long, TURN_CAUSES> turnCause{};
std::array<long, TURN_CAUSES> turnReturns{};

// The decisions of the hand-made cases and the search folded into one number (FNV-1a)
std::uint64_t fingerprint = 14695981039346656037ull;
bool fingerprinting = false;

void Fold(std::uint64_t value)
{
    fingerprint ^= value;
    fingerprint *= 1099511628211ull;
}

// Invariant 0 is a case's own expectation (§4 behaviour), 1 to 11 are §12's, 13 to 19 a fleeing bot's (AS27a):
// 13 it never stands while it can move, and says no way only when the ground refused every direction; 14 with a way out
// that enters no radius it enters none; 15 between two melee creatures whose radii close the way it passes between
// them; 16 a caster's radius is not clipped where a melee creature's can be; 17 the distance from the chasers' homes
// does not shrink over 3 s where a direction gains; 18 a within whose point lies on no gaining heading changes no
// decision, and every turn of more than 90 degrees between two steps has a cause ranked above the run direction
// (AS.47); 19 a bot that does not flee gets the decisions it got. The watch's (AS16): 20 watching issues no order and
// refuses none, and only a move outside a fight (no ghost, no transport, no flight) arms it; 21 no creature whose reach
// plus the margin the bot enters within the next second is missing, nor one that would attack within 30 yd; 22 a
// creature that would not attack never has attention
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
    int turnFrom = -1;                  // invariant 18: the held direction of the last turn of more than 90 degrees
    int turnLeft = 0;                   // the steps left in which coming back counts as its return
    std::size_t turnCause = TURN_NONE;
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

// The filter's sum (AS.40), in double and on its own: the bot's planar distances from the homes the list states; a home
// nearer than HOME_NEAR_YARDS gives no direction, so it is left out
double HomeSum(Prepared const& p, double x, double y)
{
    double sum = 0.0;
    for (std::size_t e = 0; e < p.listCount; ++e)
    {
        Entry const& entry = p.entries[e];
        if (entry.kind == Kind::AwayFrom && std::hypot(p.bot.x - entry.x, p.bot.y - entry.y) >= HOME_NEAR_YARDS)
            sum += std::hypot(x - entry.x, y - entry.y);
    }
    return sum;
}

// Whether a direction gains: the sum grows along it, by its difference over a micro-yard (the growth per yard against
// the rule's tolerance)
bool GainsAlong(Prepared const& p, double cosine, double sine)
{
    constexpr double STEP = 1e-6;
    double const x = p.bot.x;
    double const y = p.bot.y;
    double const grows = (HomeSum(p, x + STEP * cosine, y + STEP * sine) - HomeSum(p, x, y)) / STEP;
    return grows > GAIN_TOLERANCE;
}

bool GainsOn(Prepared const& p, std::size_t candidate)
{
    double const angle = static_cast<double>(candidate) * 6.283185307179586 / static_cast<double>(DIRECTIONS);
    return GainsAlong(p, std::cos(angle), std::sin(angle));
}

bool Within90(std::size_t a, std::size_t b)
{
    return std::fabs(std::remainder(DirectionAngle(a) - DirectionAngle(b), TWO_PI)) <= TWO_PI / 4.0f + EPS;
}

// The directions a fleeing bot's rule narrows, by the test's own measure: the open ones that gain, or every open one
// where none does
std::uint32_t FilterSet(Prepared const& p, std::uint32_t refused)
{
    std::uint32_t open = 0;
    std::uint32_t gaining = 0;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        if (!(refused & (1u << c)))
        {
            open |= 1u << c;
            if (GainsOn(p, c))
                gaining |= 1u << c;
        }
    return gaining ? gaining : open;
}

// The nearest a segment comes to the origin (relative places)
float NearestOnSegment(Point a, Point b)
{
    Point const d = Sub(b, a);
    float const length2 = Dot(d, d);
    float const t = length2 > 0.0f ? std::clamp(-Dot(a, d) / length2, 0.0f, 1.0f) : 0.0f;
    return Length(Add(a, Scale(d, t)));
}

// A direction's depths into the radii of the creatures that do not fight a fleeing bot yet (AS.41), over the
// look-ahead: the real aggro reach plus the pet's distance, at the creature's place while free, else at its home. The
// start counts, so a bot already inside a radius enters it on every option
struct Depths
{
    float melee = 0.0f;  // summed over the melee creatures entered
    float caster = 0.0f;
    float deepest = 0.0f;
    int entered = 0;
};

Depths DepthsOf(Prepared const& p, std::size_t candidate)
{
    Depths out;
    std::array<Point, INTERVALS + 1> bot;
    std::array<Point, INTERVALS + 1> track;
    BotTrack(p.bot, candidate, bot.data());
    for (std::size_t u = 0; u < p.unitCount; ++u)
    {
        Unit const& unit = p.units[u];
        if (unit.side != Side::Enemy || unit.aggroReach <= 0.0f || unit.targetsBot ||
            unit.state == UnitState::FightsBot)
            continue;
        if (unit.state == UnitState::Free)
            UnitTrack(unit, bot.data(), track.data());
        else
            track.fill(Point{unit.homeX, unit.homeY});
        float nearest = std::numeric_limits<float>::max();
        for (std::size_t k = 1; k <= FLEE_INTERVALS; ++k)
            nearest = std::min(nearest, NearestOnSegment(Sub(track[k - 1], bot[k - 1]), Sub(track[k], bot[k])));
        float const depth = unit.aggroReach + std::max(0.0f, p.bot.petYards) - nearest;
        if (depth <= 0.0f)
            continue;
        (unit.attacksFromRange ? out.caster : out.melee) += depth;
        out.deepest = std::max(out.deepest, depth);
        ++out.entered;
    }
    return out;
}

// Invariants 2 and 3 against the truth of the ground, for every option: a direction with one of its stops, standing.
// For a fleeing bot the options are the filter's (AS.40), without standing (AS.39)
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
    std::uint32_t const filtered = p.flees ? FilterSet(p, refusedNow) : 0;
    for (std::size_t c = 0; c < CANDIDATES; ++c)
    {
        bool const open =
            c == STANDING ? !p.flees : p.canMove && !(refusedNow & (1u << c)) && (!p.flees || (filtered & (1u << c)));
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
    if (standingKeeps && !p.flees)
        Check(3, out.decision.move == Move::Stand, "standing keeps every entry and the bot moves");
}

// Invariant 18 (b): the cause a turn is put down to when the narrowing of a rank left no direction within 90 degrees
std::size_t RankCause(Prepared const& p, std::size_t rank)
{
    for (std::size_t i = p.rankStart[rank]; i < p.rankStart[rank + 1]; ++i)
    {
        Entry const& entry = p.entries[p.byRank[i]];
        if (entry.source == DEFAULT_SOURCE && entry.kind == Kind::FartherThan)
            return TURN_KEEP_OUT;
    }
    if (rank == RankOf(Rank::FlightReach))
        return TURN_REACH;
    return rank == RankOf(Rank::FlightTrail) ? TURN_TRAIL : TURN_OTHER;
}

// Invariant 18 (b): the first cause of a fleeing bot's turn away from `held`, by the rule's own measures and tolerance:
// the ground refused it; the filter removed it; else, narrowing the filter's options rank by rank as the rule does, the
// first rank after which no option of a direction within 90 degrees of it is left
std::size_t TurnCauseOf(Prepared const& p, std::size_t held)
{
    if (refusedNow & (1u << held))
        return TURN_GROUND;
    std::uint32_t open = 0;
    std::uint32_t gaining = 0;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        if (!(refusedNow & (1u << c)))
        {
            open |= 1u << c;
            if (p.gains[c])
                gaining |= 1u << c;
        }
    std::uint32_t const set = gaining ? gaining : open;
    if (!(set & (1u << held)))
        return TURN_FILTER;
    std::array<bool, OPTIONS> equal{};
    for (std::size_t o = 0; o < STANDING_OPTION; ++o)
        equal[o] = (set >> CandidateOf(o)) & 1u;
    std::array<std::array<float, STOPS>, DIRECTIONS> breaks{};
    for (std::size_t i = 0; i < p.rankCount; ++i)
    {
        std::size_t const r = p.ranks[i];
        for (std::size_t c = 0; c < DIRECTIONS; ++c)
            if (set & (1u << c))
                StopBreaks(p, c, r, breaks[c].data());
        float best = std::numeric_limits<float>::max();
        for (std::size_t o = 0; o < STANDING_OPTION; ++o)
            if (equal[o])
                best = std::min(best, breaks[o / STOPS][o % STOPS]);
        float const limit = best + Tolerance(best);
        bool near = false;
        for (std::size_t o = 0; o < STANDING_OPTION; ++o)
        {
            equal[o] = equal[o] && breaks[o / STOPS][o % STOPS] <= limit;
            near = near || (equal[o] && Within90(CandidateOf(o), held));
        }
        if (!near)
            return RankCause(p, r);
    }
    return TURN_NONE;
}

// Invariant 18 (a), by the test's own measure: where the bot flees and a within's point lies on no gaining heading (the
// sum of the distances from the homes does not grow towards it), the rule without that entry decides the same
void CheckTrail(World const& world, Input const& in, Output const& out)
{
    Prepared const& p = out.prepared;
    Point const from{p.bot.x, p.bot.y};
    for (std::size_t e = 0; e < p.listCount; ++e)
    {
        Entry const& entry = p.entries[e];
        if (entry.kind != Kind::Within || !p.measured[e])
            continue;
        Point at{entry.x, entry.y};
        if (entry.anchor != Anchor::Point)
        {
            Unit const& unit = p.units[p.unitOf[e]];
            at = Add(Point{unit.x, unit.y}, entry.anchor == Anchor::Offset ? p.offsets[e] : Point{});
        }
        Point const to = Sub(at, from);
        float const yards = Length(to);
        if (yards >= HOME_NEAR_YARDS && GainsAlong(p, to.x / yards, to.y / yards))
            continue;
        std::array<Entry, LIST_MAX> without{};
        std::size_t count = 0;
        for (std::size_t f = 0; f < p.listCount; ++f)
            if (f != e)
                without[count++] = p.entries[f];
        Input other = in;
        other.entries = without.data();
        other.entryCount = count;
        Output const alone =
            Decide(other, [&](float angle, float stretch) { return GroundOf(world, from, angle, stretch); });
        Check(18, alone.decision.move == out.decision.move && alone.decision.candidate == out.decision.candidate,
              "a within whose point lies on no gaining heading changed a fleeing bot's decision");
    }
}

// Invariants 13, 14, 16, 17 and 18 (b) at a fleeing bot's step; the run holds the move of the step before
void CheckFlee(Output const& out, Run& run)
{
    Prepared const& p = out.prepared;
    Decision const& d = out.decision;
    std::uint32_t const all = (1u << DIRECTIONS) - 1;
    State const state = out.report.state;
    int const previous = run.previous[1];
    // 18 (b): whether the last turn came back within 90 degrees of the direction it left, inside RETURN_STEPS steps
    if (run.turnLeft > 0)
    {
        --run.turnLeft;
        if (d.move == Move::Go && Within90(d.candidate, static_cast<std::size_t>(run.turnFrom)))
        {
            ++turnReturns[run.turnCause];
            run.turnLeft = 0;
        }
    }
    if (!p.canMove)
        Check(13, d.move == Move::None && state == State::CannotMove, "a fleeing bot that cannot move got an order");
    else if (state != State::NoGround)
        Check(13, d.move == Move::Go || (d.move == Move::None && state == State::NoWay && refusedNow == all),
              "a fleeing bot that can move stood");
    Check(13, state != State::NoWay || (d.move == Move::None && refusedNow == all),
          "no way said while the ground left a direction");
    if (d.move != Move::Go)
        return;
    std::uint32_t const options = FilterSet(p, refusedNow);
    bool clear = false;
    bool clip = false;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        if (options & (1u << c))
        {
            Depths const depths = DepthsOf(p, c);
            clear = clear || depths.entered == 0;
            clip = clip || (depths.caster <= 0.0f && depths.melee <= CLIP_YARDS);
        }
    Depths const decided = DepthsOf(p, d.candidate);
    if (clear)
        Check(14, decided.deepest <= ENTERED_YARDS, "a fleeing bot entered a radius with a way out that enters none");
    if (clip)
        Check(16, decided.caster <= ENTERED_YARDS, "a fleeing bot clipped a caster where a melee creature would do");
    bool gains = false;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
        gains = gains || (!(refusedNow & (1u << c)) && GainsOn(p, c));
    if (gains)
    {
        Point const end = Add(Point{p.bot.x, p.bot.y}, Scale(Direction(d.candidate), p.bot.speed * HORIZON_SECONDS));
        Check(17, GainsOn(p, d.candidate) && HomeSum(p, end.x, end.y) >= HomeSum(p, p.bot.x, p.bot.y) - 1e-4,
              "the distance from the chasers' homes shrinks where a direction gains");
    }
    if (IsDirection(previous) && !Within90(d.candidate, static_cast<std::size_t>(previous)))
    {
        std::size_t const cause = TurnCauseOf(p, static_cast<std::size_t>(previous));
        ++turnCause[cause];
        Check(18, cause != TURN_NONE, "a fleeing bot turned more than 90 degrees with no cause above its direction");
        if (Traced())
            std::printf("   invariant 18: turn %d -> %d, %s\n", previous, static_cast<int>(d.candidate),
                        TURN_CAUSE_NAMES[cause]);
        run.turnFrom = previous;
        run.turnLeft = RETURN_STEPS;
        run.turnCause = cause;
    }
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
        if (entry.kind == Kind::DefaultRank || entry.kind == Kind::DefaultDrop || entry.kind == Kind::AwayFrom)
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
    if (fingerprinting && !out.prepared.flees)
        Fold(static_cast<std::uint64_t>(MoveValue(out.decision) + 2) |
             static_cast<std::uint64_t>(out.report.state) << 8 | static_cast<std::uint64_t>(out.groundTests) << 16 |
             static_cast<std::uint64_t>(out.refused) << 24 | static_cast<std::uint64_t>(out.report.noProgress) << 32);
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
    // 13 to 18
    if (p.flees)
    {
        CheckFlee(out, run);
        CheckTrail(world, in, out);
    }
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

// A creature that does not fight the bot yet; it walks straight on with a velocity
Body Fresh(std::uint64_t id, Point at, float aggroReach, bool casts, Point velocity = {})
{
    Body body = Enemy(id, at, aggroReach);
    Unit& u = body.unit;
    u.attacksFromRange = casts;
    float const speed = Length(velocity);
    if (speed > 0.0f)
    {
        body.mover = Mover::Straight;
        u.moving = true;
        u.allowedSpeed = speed;
        u.moveAngle = std::atan2(velocity.y, velocity.x);
        u.facing = u.moveAngle;
    }
    return body;
}

// A creature that fights a fleeing bot and closes on it, with the entries a flight states for it (AS27b's list): its
// home, from which the bot flees, and its strike reach when `reach`
void AddChaser(World& world, Script& script, std::uint64_t id, Point at, Point home, float speed, bool reach)
{
    Body body = Enemy(id, at);
    Unit& u = body.unit;
    body.mover = Mover::Chaser;
    u.targetsBot = true;
    u.state = UnitState::FightsBot;
    u.allowedSpeed = speed;
    u.closesTo = 2.0f;
    u.homeX = home.x;
    u.homeY = home.y;
    Point const to = Sub(Point{world.bot.x, world.bot.y}, at);
    u.moving = speed > 0.0f;
    u.moveAngle = std::atan2(to.y, to.x);
    u.facing = u.moveAngle;
    world.bodies.push_back(body);
    script.walk.push_back(PointEntry(home, Kind::AwayFrom, 0.0f, Rank::FlightHome));
    if (reach)
        script.walk.push_back(UnitEntry(id, Kind::FartherThan, FLEE_REACH_YARDS, Rank::FlightReach));
}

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
                                          RankOf(Rank::DefaultKeepOut), 0.0f, false, made.data(), made.size());
    bool const shape = count == 4 && made[0].unitId == 10 && made[0].anchor == Anchor::Unit &&
                       made[0].rank == RankOf(Rank::DefaultKeepOut) && made[0].range == 13.0f &&
                       made[1].anchor == Anchor::Point && made[1].x == -50.0f && made[2].anchor == Anchor::Point &&
                       made[2].y == -50.0f && made[3].unitId == 17 && made[3].rank == RankOf(Rank::TestKeepOut) &&
                       made[3].kind == Kind::FartherThan;
    Check(0, shape, "defaults: place while free, home while running home or fighting another, none else; overrides");

    // AS.24: with a pet out the margin grows by the distance the pet follows at, on every default
    currentCase = "default-pet";
    std::size_t const withPet = AddDefaults(units.data(), units.size(), overrides.data(), overrides.size(),
                                            RankOf(Rank::DefaultKeepOut), 4.0f, false, made.data(), made.size());
    bool petShape = withPet == 4;
    for (std::size_t i = 0; i < withPet; ++i)
        petShape = petShape && made[i].range == units[0].aggroReach + AGGRO_MARGIN_YARDS + 4.0f &&
                   made[i].intervals == INTERVALS && !made[i].whole;
    Check(0, petShape, "default-pet: every default is the reach plus the margin plus the pet's follow distance");
    // AS.41: for a fleeing bot the reach without the margin, the pet's distance kept, over the first second; a creature
    // marked as casting counts as entered to its centre
    currentCase = "default-flee";
    units[0].attacksFromRange = true;
    std::size_t const fleeing = AddDefaults(units.data(), units.size(), overrides.data(), overrides.size(),
                                            RankOf(Rank::DefaultKeepOut), 4.0f, true, made.data(), made.size());
    bool fleeShape = fleeing == 4 && made[0].whole;
    for (std::size_t i = 0; i < fleeing; ++i)
        fleeShape = fleeShape && made[i].range == units[0].aggroReach + 4.0f && made[i].intervals == FLEE_INTERVALS &&
                    made[i].whole == (i == 0);
    units[0].attacksFromRange = false;
    Check(0, fleeShape, "default-flee: the reach and the pet's distance without the margin, over the first second");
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

// AS.39: a fleeing bot never stands. With nothing in its way every direction that gains ties: it runs and keeps its
// direction. Walls all round: no way, said in that step. Stunned: no order
void CaseFleeStates()
{
    currentCase = "flee-states";
    {
        World world = OpenWorld({0.0f, 0.0f});
        world.bot.facing = 2.0f;
        Script script;
        script.walk.push_back(PointEntry({-6.0f, 2.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
        script.walk.push_back(PointEntry({-8.0f, -3.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
        int first = -2;
        bool runs = true;
        bool keeps = true;
        Play(world, script, 10,
             [&](int step, Output const& out, Run const&)
             {
                 runs = runs && out.decision.move == Move::Go;
                 if (step == 0)
                     first = MoveValue(out.decision);
                 keeps = keeps && MoveValue(out.decision) == first;
             });
        Check(13, runs, "flee-states: a fleeing bot with nothing in its way runs");
        Check(0, keeps, "flee-states: a tie keeps the last direction");
    }
    {
        World world = OpenWorld({0.0f, 0.0f});
        for (int side = 0; side < 8; ++side)
        {
            float const a = static_cast<float>(side) * TWO_PI / 8.0f;
            float const b = static_cast<float>(side + 1) * TWO_PI / 8.0f;
            world.walls.push_back({{2.0f * std::cos(a), 2.0f * std::sin(a)}, {2.0f * std::cos(b), 2.0f * std::sin(b)}});
        }
        Script script;
        script.walk.push_back(PointEntry({-5.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
        bool none = true;
        Play(world, script, 3,
             [&](int, Output const& out, Run const&)
             {
                 none = none && out.decision.move == Move::None && out.report.state == State::NoWay &&
                        out.groundTests == DIRECTIONS;
             });
        Check(13, none, "flee-states: walls all round: no way, said in that step");
    }
    {
        World world = OpenWorld({0.0f, 0.0f});
        Script script;
        script.walk.push_back(PointEntry({-5.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
        script.stunFrom = 0;
        script.stunTo = 3;
        bool none = true;
        Play(world, script, 3,
             [&](int, Output const& out, Run const&)
             {
                 none = none && out.decision.move == Move::None && out.report.state == State::CannotMove &&
                        out.groundTests == 0;
             });
        Check(13, none, "flee-states: a stunned fleeing bot gets no order and tests no ground");
    }
}

// AS27b: the report of a fleeing bot names the fresh creatures whose radius the decided step enters, with the nearest
// the step comes to each centre, and none it keeps out of; the wobble row keeps the chasers' homes readable
void CaseFleeReport()
{
    currentCase = "flee-report";
    World world = OpenWorld({0.0f, 0.0f});
    world.bodies.push_back(Enemy(301, {2.0f, 0.0f}, 6.0f));
    world.bodies.push_back(Enemy(302, {30.0f, 30.0f}, 5.0f));
    Script script;
    script.walk.push_back(PointEntry({-5.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
    Output out;
    Play(world, script, 1, [&](int, Output const& o, Run const&) { out = o; });
    Report const& report = out.report;
    Check(0,
          report.flees && out.decision.move == Move::Go && report.enteredCount == 1 && report.entered[0].id == 301 &&
              report.entered[0].yards <= 2.0f + 1e-3f && !report.entered[0].casts,
          "flee-report: the step out of a radius the bot stands in names that creature, nearest at most 2 yd");
    std::array<char, WOBBLE_TEXT_MAX> text{};
    WobbleCut const made = WobbleText(text.data(), text.size(), 0, 12, 0, out.prepared, 0, nullptr);
    Check(0,
          std::strstr(text.data(), "; h -5.0/0.0") && made.cut == 0 &&
              made.written == out.prepared.rankStart[RANKS_MAX] + 1,
          "flee-report: the wobble row writes the chaser's home before the ranked entries");
    World far = OpenWorld({0.0f, 0.0f});
    far.bodies.push_back(Enemy(302, {30.0f, 30.0f}, 5.0f));
    Script quiet;
    quiet.walk.push_back(PointEntry({-5.0f, 0.0f}, Kind::AwayFrom, 0.0f, Rank::FlightHome));
    Play(far, quiet, 3, [&](int, Output const& o, Run const&)
         { Check(0, o.report.flees && o.report.enteredCount == 0, "flee-report: a radius kept out of is not named"); });
}

// AS.40, AS.41: a fresh creature straight away from the home, a clear way beside it: the bot passes beside it without
// entering its radius and gets away
void CaseFleeBeside()
{
    currentCase = "flee-beside";
    World world = OpenWorld({0.0f, 0.0f});
    Script script;
    AddChaser(world, script, 1, {-4.0f, 0.0f}, {-10.0f, 0.0f}, 5.0f, true);
    Point const creature{14.0f, 0.0f};
    world.bodies.push_back(Fresh(10, creature, 6.0f, false));
    float nearest = std::numeric_limits<float>::max();
    Point last{0.0f, 0.0f};
    Play(world, script, 30,
         [&](int, Output const&, Run const&)
         {
             Point const at{world.bot.x, world.bot.y};
             nearest = std::min(nearest, NearestOnSegment(Sub(last, creature), Sub(at, creature)));
             last = at;
         });
    Check(14, nearest >= 6.0f - ENTERED_YARDS, "flee-beside: the bot ran through the creature's radius");
    Check(17, world.bot.x > 20.0f, "flee-beside: the bot got away past the creature");
}

// Invariants 15 and 16 on generated corridors closed by two creatures whose radii meet where they stand: two melee
// creatures, the bot passes between them (where it crosses their line it is nearer the middle than half way to either);
// a caster and a melee creature whose radii barely overlap, the bot never enters the caster's
void CaseFleeCorridors(bool caster)
{
    currentCase = caster ? "flee-caster" : "flee-between";
    Generator g(SEED + (caster ? 77u : 33u));
    // Before the closed way the bot keeps out of the radii while a step to the side still does over the look-ahead
    // (invariant 14), so it reaches the gap late: the case gives it 16 s and prints the latest crossing
    int latest = -1;
    for (int variant = 0; variant < 12; ++variant)
    {
        float const half = g.Range(5.0f, 8.0f);  // half the gap between the creatures
        float const overlap = caster ? g.Range(0.2f, 0.45f) : g.Range(0.5f, 3.0f);
        float const radius = half + overlap;
        float const ahead = g.Range(12.0f, 18.0f);
        float const start = g.Range(-1.0f, 1.0f);
        World world = OpenWorld({0.0f, start});
        // The walls run through the creatures: no way past them but between them
        world.walls.push_back({{-20.0f, half}, {ahead + 30.0f, half}});
        world.walls.push_back({{-20.0f, -half}, {ahead + 30.0f, -half}});
        Script script;
        AddChaser(world, script, 1, {-4.0f, start}, {g.Range(-15.0f, -5.0f), g.Range(-3.0f, 3.0f)}, 5.0f, true);
        Point const upper{ahead, half};
        Point const lower{ahead, -half};
        world.bodies.push_back(Fresh(10, upper, radius, caster));
        world.bodies.push_back(Fresh(11, lower, radius, false));
        bool crossed = false;
        float crossing = 0.0f;
        float nearestCaster = std::numeric_limits<float>::max();
        Point last{0.0f, start};
        Play(world, script, 80,
             [&](int step, Output const&, Run const&)
             {
                 Point const at{world.bot.x, world.bot.y};
                 if (!crossed && last.x < ahead && at.x >= ahead)
                 {
                     crossed = true;
                     crossing = last.y + (at.y - last.y) * (ahead - last.x) / (at.x - last.x);
                     latest = std::max(latest, step);
                 }
                 nearestCaster = std::min(nearestCaster, NearestOnSegment(Sub(last, upper), Sub(at, upper)));
                 last = at;
             });
        if (caster)
            Check(16, crossed && nearestCaster >= radius - ENTERED_YARDS,
                  "flee-caster: the bot entered the caster's radius where the melee creature's would do");
        else
            Check(15, crossed && std::fabs(crossing) < half / 2.0f,
                  "flee-between: the bot did not pass between the two melee creatures");
    }
    if (!tally.quiet)
        std::printf("%s: the latest crossing of the 12 corridors at step %d of 80\n", currentCase, latest);
}

// Invariant 18: a corridor that ends in a wall straight away from the home. The bot runs to the end; a turn of more
// than 90 degrees comes only where the ground refused the held direction
void CaseFleeTurn()
{
    currentCase = "flee-turn";
    World world = OpenWorld({0.0f, 0.0f});
    world.walls.push_back({{-30.0f, 4.0f}, {12.0f, 4.0f}});
    world.walls.push_back({{-30.0f, -4.0f}, {12.0f, -4.0f}});
    world.walls.push_back({{12.0f, -4.0f}, {12.0f, 4.0f}});
    Script script;
    AddChaser(world, script, 1, {-20.0f, 0.0f}, {-25.0f, 0.0f}, 3.0f, true);
    int turns = 0;
    int noWay = 0;
    int previous = -2;
    Play(world, script, 40,
         [&](int, Output const& out, Run const&)
         {
             int const value = MoveValue(out.decision);
             if (IsDirection(previous) && IsDirection(value) &&
                 std::fabs(std::remainder(DirectionAngle(static_cast<std::size_t>(value)) -
                                              DirectionAngle(static_cast<std::size_t>(previous)),
                                          TWO_PI)) > TWO_PI / 4.0f + EPS)
                 ++turns;
             noWay += out.report.state == State::NoWay ? 1 : 0;
             previous = value;
         });
    if (!tally.quiet)
        std::printf("flee-turn: %d turns of more than 90 degrees, %d steps with no way, bot at (%.1f, %.1f)\n", turns,
                    noWay, world.bot.x, world.bot.y);
}

// One creature as the wobble row printed it, from the bot's place: its keep-out (the reach plus the 3 yd margin) and
// its velocity
struct Printed
{
    float x;
    float y;
    float range;
    float vx;
    float vy;
};

// The two recorded moments of the stuck flight (NOTES Facts; the worlds of 2026-12-12, bot 53), as fixed cases. The
// chasers the row cut stand 2.9 yd from the bot towards their homes. Under the old flight list (each home farther than
// 35 yd, ranked) the rule stands, as recorded; under AS27a's the bot runs, and in the first it enters no radius
void CaseMoment(bool first)
{
    currentCase = first ? "moment-154302" : "moment-154522";
    constexpr float DEGREE = TWO_PI / 360.0f;
    std::vector<Printed> const fresh =
        first ? std::vector<Printed>{{38.4f, 20.6f, 20.0f, 0.0f, 0.0f},   {14.9f, 31.3f, 20.0f, 0.0f, 0.0f},
                                     {34.1f, 31.4f, 21.0f, 2.4f, -0.7f},  {11.2f, -46.2f, 20.0f, 1.8f, 1.8f},
                                     {20.8f, 12.7f, 20.0f, 0.0f, 0.0f},   {6.0f, -21.8f, 20.0f, 0.0f, 0.0f},
                                     {21.3f, -18.2f, 20.0f, 0.7f, 2.4f},  {39.1f, -2.4f, 20.0f, 2.4f, -0.8f},
                                     {32.8f, 4.4f, 21.0f, 0.0f, 0.0f},    {30.6f, 8.1f, 20.0f, 0.0f, 0.0f},
                                     {-12.9f, 33.0f, 20.0f, 0.0f, 0.0f},  {-28.8f, -26.8f, 20.0f, 0.0f, 0.0f},
                                     {-47.3f, -3.8f, 20.0f, 2.2f, -1.2f}, {-19.5f, 10.5f, 20.0f, 1.4f, 2.1f}}
              : std::vector<Printed>{{43.4f, -11.4f, 20.0f, 0.0f, 0.0f},   {27.7f, -12.6f, 20.0f, -1.7f, -1.8f},
                                     {37.7f, -27.2f, 20.0f, 0.0f, 0.0f},   {2.9f, 20.9f, 21.0f, 0.0f, 0.0f},
                                     {-33.7f, 11.6f, 21.0f, -1.2f, -2.2f}, {-10.6f, -18.7f, 20.0f, -1.7f, 1.9f},
                                     {-37.7f, -32.5f, 20.0f, -2.2f, -1.3f}};
    std::vector<Point> const homes = first ? std::vector<Point>{{9.9f, -2.3f}, {0.8f, -2.5f}, {-3.2f, -11.6f}}
                                           : std::vector<Point>{{-7.7f, 5.1f}, {-7.8f, -21.4f}};
    std::vector<Point> const chasers = first ? std::vector<Point>{{2.8f, -0.6f}, {0.89f, -2.77f}, {-0.77f, -2.8f}}
                                             : std::vector<Point>{{-2.9f, -0.8f}, {-2.9f, -0.8f}};
    float const chaserSpeed = first ? 4.44f : 6.02f;
    std::uint8_t const last = first ? 14 : 1;  // the move before the stand: 210 and 15 degrees
    World world = OpenWorld({0.0f, 0.0f});
    world.bot.facing = (first ? 210.0f : 15.0f) * DEGREE;
    Script script;
    for (std::size_t i = 0; i < chasers.size(); ++i)
        AddChaser(world, script, 1 + i, chasers[i], homes[i], chaserSpeed, true);
    if (!first)
        script.walk.push_back(PointEntry({-17.9f, -11.1f}, Kind::Within, 3.0f, Rank::FlightTrail));
    for (std::size_t i = 0; i < fresh.size(); ++i)
        world.bodies.push_back(Fresh(10 + i, {fresh[i].x, fresh[i].y}, fresh[i].range - AGGRO_MARGIN_YARDS, false,
                                     {fresh[i].vx, fresh[i].vy}));

    // The old flight list: each home a ranked range
    std::vector<Entry> old;
    for (Entry const& entry : script.walk)
        old.push_back(entry.kind == Kind::AwayFrom
                          ? PointEntry({entry.x, entry.y}, Kind::FartherThan, 35.0f, Rank::FlightHome)
                          : entry);
    std::array<Unit, UNITS_MAX> units{};
    for (std::size_t i = 0; i < world.bodies.size(); ++i)
        units[i] = world.bodies[i].unit;
    Input in;
    in.bot = world.bot;
    in.units = units.data();
    in.unitCount = world.bodies.size();
    in.entries = old.data();
    in.entryCount = old.size();
    in.defaultRank = RankOf(Rank::DefaultKeepOut);
    in.memory.started = true;
    in.memory.lastDirection = last;
    in.nowMs = 1000;
    Output const before = Decide(in, [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); });
    Check(0, before.decision.move == Move::Stand, "moment: under the old flight list the rule stands, as recorded");

    // AS27a: played for 3 s from the recorded memory
    Run run;
    run.memory.started = true;
    run.memory.lastDirection = last;
    // The recorded moves were the old rule's: invariant 18 starts with the first step under AS27a
    run.previous = {{-2, -2}};
    std::array<char, 160> moves{};
    std::size_t length = 0;
    bool runs = true;
    int enteredAhead = 0;  // creatures whose radius a decision's first second enters
    float nearestPass = std::numeric_limits<float>::max();
    for (int step = 0; step < 15; ++step)
    {
        currentStep = step;
        if (step % RENEW_STEPS == 0)
            Replace(run.list, SOURCE_WALK, script.walk.data(), script.walk.size(), run.now, RENEW_LAPSE_MS);
        std::array<Unit, UNITS_MAX> seen{};
        for (std::size_t i = 0; i < world.bodies.size(); ++i)
            seen[i] = world.bodies[i].unit;
        Point const from{world.bot.x, world.bot.y};
        Output const out = PlayStep(world, run, false);
        runs = runs && out.decision.move == Move::Go;
        if (out.decision.move == Move::Go)
            enteredAhead = std::max(enteredAhead, DepthsOf(out.prepared, out.decision.candidate).entered);
        int const value = MoveValue(out.decision);
        int const written = std::snprintf(moves.data() + length, moves.size() - length, "%s%d", length ? " " : "",
                                          IsDirection(value) ? value * 360 / static_cast<int>(DIRECTIONS) : -1);
        if (written > 0 && length + static_cast<std::size_t>(written) < moves.size())
            length += static_cast<std::size_t>(written);
        Point const to{world.bot.x, world.bot.y};
        for (std::size_t i = 0; i < world.bodies.size(); ++i)
            if (!seen[i].targetsBot)
            {
                Point const at{seen[i].x, seen[i].y};
                nearestPass = std::min(nearestPass, NearestOnSegment(Sub(from, at), Sub(to, at)) - seen[i].aggroReach);
            }
    }
    currentStep = -1;
    Check(13, runs, "moment: the bot moves at every step");
    if (first)
        Check(14, nearestPass >= -ENTERED_YARDS, "moment: the bot enters no radius");
    if (!tally.quiet)
        std::printf(
            "%s: old list %s; AS27a moves %s (degrees, 3 s); radii a decision's first second enters: %d; "
            "nearest pass %.1f yd outside a radius\n",
            currentCase, before.decision.move == Move::Stand ? "stands" : "moves", moves.data(), enteredAhead,
            nearestPass);
}

// The watch (AS16, AS.31): the test's own truth, written apart from the rule. A creature that would attack is an enemy
// with an aggro reach against the bot; its reach plus the margin and the pet's distance is measured from its place
// while it is free or fights the bot, from its home while it runs home or fights someone else; a free one walks
// straight on at its velocity, a home stays
bool TruthAttacks(Unit const& u) { return u.side == Side::Enemy && u.aggroReach > 0.0f; }

bool TruthAtHome(Unit const& u) { return u.state == UnitState::RunsHome || u.state == UnitState::FightsOther; }

Point TruthAnchor(Unit const& u, float seconds)
{
    if (TruthAtHome(u))
        return {u.homeX, u.homeY};
    if (!u.moving || u.allowedSpeed <= 0.0f)
        return {u.x, u.y};
    return {u.x + std::cos(u.moveAngle) * u.allowedSpeed * seconds,
            u.y + std::sin(u.moveAngle) * u.allowedSpeed * seconds};
}

// Invariants 21 and 22 for every unit of one picture; true when every check passed
bool CheckWatch(Watcher const& bot, Unit const* units, std::size_t unitCount)
{
    long const failedBefore = tally.failed;
    AttentionList const list = Attend(bot, units, unitCount);
    Check(20, list.count <= unitCount, "the attention list is longer than the picture");
    for (std::size_t u = 0; u < unitCount; ++u)
    {
        Unit const& unit = units[u];
        bool listed = false;
        for (std::size_t i = 0; i < list.count; ++i)
            if (list.unit[i] == u)
            {
                listed = true;
                Check(20, list.id[i] == unit.id, "an attention entry names another unit than its index");
            }
        if (!TruthAttacks(unit))
        {
            Check(22, !listed, "a creature that would not attack has attention");
            continue;
        }
        float const reach = unit.aggroReach + AGGRO_MARGIN_YARDS + std::max(0.0f, bot.petYards);
        bool enters = Length(Sub(TruthAnchor(unit, 0.0f), Point{bot.x, bot.y})) <= ATTENTION_YARDS - EPS;
        for (int k = 0; k <= WATCH_SAMPLES && !enters; ++k)
        {
            float const t = static_cast<float>(k) / WATCH_SAMPLES;
            Point const at = Add(Point{bot.x, bot.y}, Scale(bot.velocity, t));
            enters = Length(Sub(TruthAnchor(unit, t), at)) < reach - EPS;
        }
        if (enters)
            Check(21, listed, "a creature whose reach the bot enters within a second, or within 30 yd, is missing");
    }
    return tally.failed == failedBefore;
}

Unit WatchUnit(std::uint64_t id, Point at, float aggroReach)
{
    Body const body = Enemy(id, at, aggroReach);
    return body.unit;
}

// Invariant 20: only entries refuse; the watch arms on a move outside a fight, never for a ghost, aboard or in flight
void CaseWatchQuiet()
{
    currentCase = "watch-quiet";
    for (int active = 0; active < 2; ++active)
        for (int armed = 0; armed < 2; ++armed)
            Check(20, RefusesRaw(active != 0, armed != 0) == (active != 0),
                  "a raw order is refused without entries, or let through with them");
    for (int bits = 0; bits < 32; ++bits)
    {
        WatchIn in;
        in.moves = (bits & 1) != 0;
        in.inFight = (bits & 2) != 0;
        in.ghost = (bits & 4) != 0;
        in.aboard = (bits & 8) != 0;
        in.inFlight = (bits & 16) != 0;
        Check(20, Watches(in) == (bits == 1), "the watch arms other than on a move outside a fight, alive, afoot");
    }
}

// Invariant 21: a long reach the bot rides into within the second, beyond 30 yd; a creature within 30 yd to the side;
// one behind out of reach has none. A walking creature ahead closes on the bot faster than the bot alone would
void CaseWatchReach()
{
    currentCase = "watch-reach";
    Watcher bot;
    bot.velocity = {14.0f, 0.0f};  // ridden at 100 %
    std::array<Unit, 4> units{WatchUnit(1, {34.0f, 0.0f}, 18.0f), WatchUnit(2, {5.0f, 26.0f}, 5.0f),
                              WatchUnit(3, {-40.0f, 0.0f}, 10.0f), WatchUnit(4, {30.0f, 18.0f}, 10.0f)};
    units[3].moving = true;
    units[3].moveAngle = -TWO_PI / 4.0f;  // towards the bot's way at 7 yd/s
    CheckWatch(bot, units.data(), units.size());
    AttentionList const list = Attend(bot, units.data(), units.size());
    std::array<bool, 4> listed{};
    for (std::size_t i = 0; i < list.count; ++i)
        listed[list.unit[i]] = true;
    Check(0, listed[0], "watch-reach: the long reach ahead, 34 yd off, has no attention");
    Check(0, listed[1], "watch-reach: the creature 26 yd to the side has no attention");
    Check(0, !listed[2], "watch-reach: the creature behind, out of reach, has attention");
    Check(0, listed[3], "watch-reach: the creature walking onto the way has no attention");
    // A pet out widens the reach by its distance (AS.24): walking, the bot enters it within the horizon only with it
    bot.velocity = {2.5f, 0.0f};
    bot.petYards = 5.0f;
    Unit const far = WatchUnit(5, {38.0f, 0.0f}, 25.0f);
    Check(0, Attend(bot, &far, 1).count == 1, "watch-reach: the pet's distance is not part of the reach");
    CheckWatch(bot, &far, 1);
    // A creature that runs home is watched at its home
    Unit home = WatchUnit(6, {0.0f, 2.0f}, 10.0f);
    home.state = UnitState::RunsHome;
    home.homeX = 70.0f;
    home.homeY = 30.0f;
    bot.petYards = 0.0f;
    Check(0, Attend(bot, &home, 1).count == 0, "watch-reach: a creature running home is watched at its place");
    CheckWatch(bot, &home, 1);
}

// Invariant 22: an ally, a neutral creature (no aggro reach) and a player beside the bot have no attention
void CaseWatchFriend()
{
    currentCase = "watch-friend";
    Watcher bot;
    bot.velocity = {7.0f, 0.0f};
    std::array<Unit, 3> units{WatchUnit(1, {3.0f, 0.0f}, 20.0f), WatchUnit(2, {4.0f, 1.0f}, 0.0f),
                              WatchUnit(3, {2.0f, -2.0f}, 0.0f)};
    units[0].side = Side::Ally;
    units[2].targetsBot = true;  // a hostile player who targets the bot: no creature's aggro
    CheckWatch(bot, units.data(), units.size());
    Check(0, Attend(bot, units.data(), units.size()).count == 0,
          "watch-friend: a unit that would not attack is listed");
}

// Invariants 20 to 22 over generated pictures: the bot walks, runs, rides or stands, with or without a pet; units of
// both sides, with and without an aggro reach up to 45 yd, standing or moving up to 14 yd/s, free, fighting, running
// home; the time per watch rule at the largest picture
void SearchWatch(int worlds, bool record)
{
    long failedWorlds = 0;
    long attended = 0;
    long seen = 0;
    for (int w = 0; w < worlds; ++w)
    {
        std::uint32_t const seed = WATCH_SEED + static_cast<std::uint32_t>(w) * 7919u;
        currentSeed = seed;
        currentCase = "watch-search";
        Generator g(seed);
        Watcher bot;
        bot.x = g.Range(-100.0f, 100.0f);
        bot.y = g.Range(-100.0f, 100.0f);
        constexpr std::array<float, 6> SPEEDS{0.0f, 2.5f, 7.0f, 11.2f, 14.0f, 21.0f};
        float const speed = SPEEDS[static_cast<std::size_t>(g.Int(0, 5))];
        float const heading = g.Range(0.0f, TWO_PI);
        bot.velocity = {std::cos(heading) * speed, std::sin(heading) * speed};
        bot.petYards = g.Chance(0.3f) ? g.Range(2.0f, 6.0f) : 0.0f;
        std::array<Unit, UNITS_MAX> units{};
        std::size_t const count = static_cast<std::size_t>(g.Int(0, static_cast<int>(UNITS_MAX)));
        for (std::size_t u = 0; u < count; ++u)
        {
            float const angle = g.Range(0.0f, TWO_PI);
            float const distance = g.Range(0.0f, 50.0f);
            Unit unit = WatchUnit(100 + u, {bot.x + std::cos(angle) * distance, bot.y + std::sin(angle) * distance},
                                  g.Chance(0.2f) ? 0.0f : g.Range(3.0f, 45.0f));
            unit.side = g.Chance(0.15f) ? Side::Ally : Side::Enemy;
            unit.moving = g.Chance(0.5f);
            unit.moveAngle = g.Range(0.0f, TWO_PI);
            unit.allowedSpeed = g.Chance(0.1f) ? 0.0f : g.Range(1.0f, 14.0f);
            unit.targetsBot = g.Chance(0.1f);
            unit.state = static_cast<UnitState>(g.Int(0, 3));
            unit.homeX = unit.x + g.Range(-30.0f, 30.0f);
            unit.homeY = unit.y + g.Range(-30.0f, 30.0f);
            units[u] = unit;
        }
        WatchIn in;
        in.moves = g.Chance(0.6f);
        in.inFight = g.Chance(0.2f);
        in.ghost = g.Chance(0.1f);
        in.aboard = g.Chance(0.1f);
        in.inFlight = g.Chance(0.1f);
        Check(20, Watches(in) == (in.moves && !in.inFight && !in.ghost && !in.aboard && !in.inFlight),
              "the watch arms other than on a move outside a fight, alive, afoot");
        Check(20, !RefusesRaw(false, Watches(in)), "watching refuses a raw order");
        if (!CheckWatch(bot, units.data(), count))
        {
            ++failedWorlds;
            if (record && counterexamples++ < 10)
                std::printf("counterexample: watch picture seed %u (%zu units)\n", seed, count);
        }
        attended += static_cast<long>(Attend(bot, units.data(), count).count);
        seen += static_cast<long>(count);
    }
    if (!record)
        return;
    std::printf("watch search: %d pictures from seed %u, %ld units seen, %ld with attention, %ld pictures failed\n",
                worlds, WATCH_SEED, seen, attended, failedWorlds);
    // The time per watch rule at the largest picture (the near read is the game's, measured live)
    Generator g(WATCH_SEED);
    std::array<Unit, UNITS_MAX> units{};
    for (std::size_t u = 0; u < UNITS_MAX; ++u)
    {
        units[u] = WatchUnit(100 + u, {g.Range(-50.0f, 50.0f), g.Range(-50.0f, 50.0f)}, g.Range(3.0f, 45.0f));
        units[u].moving = u % 2 == 0;
        units[u].moveAngle = g.Range(0.0f, TWO_PI);
    }
    Watcher bot;
    bot.velocity = {7.0f, 0.0f};
    constexpr int calls = 20000;
    std::size_t sink = 0;
    auto const start = std::chrono::steady_clock::now();
    for (int i = 0; i < calls; ++i)
    {
        bot.x = static_cast<float>(i % 7);
        sink += Attend(bot, units.data(), units.size()).count;
    }
    double const us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / calls;
    std::printf("time per watch rule at %zu units: %.3f us%s\n", UNITS_MAX, us, sink == 12345u ? "." : "");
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
    CaseFleeStates();
    CaseFleeReport();
    CaseFleeBeside();
    CaseFleeCorridors(false);
    CaseFleeCorridors(true);
    CaseFleeTurn();
    CaseMoment(true);
    CaseMoment(false);
    CaseWatchQuiet();
    CaseWatchReach();
    CaseWatchFriend();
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

// A fleeing bot's world from its seed (AS27a): one to five chasers with their homes around the bot, a camp of fresh
// creatures at least 12 yd apart (some wandering, some casting, a few fighting someone else), a corridor, a pocket or
// loose walls, sometimes a pet, a stun; the list a flight states (AS27b): each home, most chasers' reach, the trail
void MakeFleeWorld(World& world, Script& script)
{
    Generator& g = world.rng;
    world.bot.facing = g.Range(0.0f, TWO_PI);
    world.bot.speed = 7.0f;
    world.bot.canMove = true;
    world.bot.petYards = g.Chance(0.2f) ? 4.0f : 0.0f;
    constexpr std::array<float, 3> paces{4.5f, 6.0f, 8.0f};
    int const chasers = g.Int(1, 5);
    for (int i = 0; i < chasers; ++i)
    {
        float const homeAngle = g.Range(0.0f, TWO_PI);
        float const homeYards = g.Range(2.0f, 25.0f);
        float const angle = g.Range(0.0f, TWO_PI);
        float const yards = g.Range(2.0f, 8.0f);
        float const pace = paces[static_cast<std::size_t>(g.Int(0, 2))];
        AddChaser(world, script, 1 + static_cast<std::uint64_t>(i), {std::cos(angle) * yards, std::sin(angle) * yards},
                  {std::cos(homeAngle) * homeYards, std::sin(homeAngle) * homeYards}, pace, g.Chance(0.8f));
    }
    float const spread = g.Range(25.0f, 50.0f);
    int const tries = g.Int(0, 60);
    std::vector<Point> placed;
    for (int t = 0; t < tries && world.bodies.size() < UNITS_MAX; ++t)
    {
        Point const at{g.Range(-spread, spread), g.Range(-spread, spread)};
        float const aggro = g.Range(8.0f, 18.0f);
        bool const casts = g.Chance(0.25f);
        bool const wanders = g.Chance(0.25f);
        float const heading = g.Range(0.0f, TWO_PI);
        bool const busy = g.Chance(0.05f);
        if (Length(at) < aggro + world.bot.petYards + 0.5f)
            continue;  // the bot starts outside every radius
        bool near = false;
        for (Point const& other : placed)
            near = near || Length(Sub(other, at)) < 12.0f;
        if (near)
            continue;
        placed.push_back(at);
        Body body = Fresh(100 + placed.size(), at, aggro, casts,
                          wanders ? Point{std::cos(heading) * 2.5f, std::sin(heading) * 2.5f} : Point{});
        if (wanders)
            body.mover = Mover::Turner;
        else if (busy)
        {
            body.unit.state = UnitState::FightsOther;
            body.unit.homeX = at.x + std::cos(heading) * 15.0f;
            body.unit.homeY = at.y + std::sin(heading) * 15.0f;
            if (Length(Point{body.unit.homeX, body.unit.homeY}) < aggro + world.bot.petYards + 0.5f)
                continue;
        }
        world.bodies.push_back(body);
    }
    float const walls = g.Range(0.0f, 1.0f);
    float const turn = g.Range(0.0f, TWO_PI);
    Point const forward{std::cos(turn), std::sin(turn)};
    Point const side{-forward.y, forward.x};
    if (walls < 0.3f)
    {
        Point const along = Scale(forward, 40.0f);
        Point const across = Scale(side, g.Range(4.0f, 10.0f));
        world.walls.push_back({Sub(across, along), Add(across, along)});
        world.walls.push_back({Sub(Scale(across, -1.0f), along), Add(Scale(across, -1.0f), along)});
    }
    else if (walls < 0.5f)
    {
        float const width = g.Range(4.0f, 8.0f);
        float const depth = g.Range(6.0f, 16.0f);
        Point const back = Scale(forward, -3.0f);
        Point const left = Add(back, Scale(side, width));
        Point const right = Sub(back, Scale(side, width));
        world.walls.push_back({left, right});
        world.walls.push_back({left, Add(left, Scale(forward, depth))});
        world.walls.push_back({right, Add(right, Scale(forward, depth))});
    }
    else if (walls < 0.75f)
        for (int i = g.Int(1, 3); i > 0; --i)
        {
            float const angle = g.Range(0.0f, TWO_PI);
            float const distance = g.Range(5.0f, 25.0f);
            float const tilt = g.Range(0.0f, TWO_PI);
            float const half = g.Range(2.5f, 12.5f);
            Point const centre{std::cos(angle) * distance, std::sin(angle) * distance};
            Point const length{std::cos(tilt) * half, std::sin(tilt) * half};
            Wall const wall{Sub(centre, length), Add(centre, length)};
            if (NearestOnSegment(wall.a, wall.b) > 1.5f)
                world.walls.push_back(wall);
        }
    if (g.Chance(0.5f))
    {
        float const angle = g.Range(0.0f, TWO_PI);
        float const yards = g.Range(8.0f, 20.0f);
        script.walk.push_back(
            PointEntry({std::cos(angle) * yards, std::sin(angle) * yards}, Kind::Within, 3.0f, Rank::FlightTrail));
    }
    if (g.Chance(0.1f))
    {
        script.stunFrom = g.Int(3, 30);
        script.stunTo = script.stunFrom + g.Int(2, 8);
    }
}

// Invariants 1 to 11 and 13 to 18 over fleeing worlds
void SearchFlee(int worlds, bool record)
{
    long steps = 0;
    long moved = 0;
    long noWay = 0;
    long cannotMove = 0;
    for (int i = 0; i < worlds; ++i)
    {
        std::uint32_t const seed = FLEE_SEED + static_cast<std::uint32_t>(i) * 7919u;
        currentSeed = seed;
        currentCase = "flee-search";
        World world(seed);
        Script script;
        MakeFleeWorld(world, script);
        long const failedBefore = tally.failed;
        Play(world, script, FLEE_STEPS,
             [&](int, Output const& out, Run const&)
             {
                 ++steps;
                 moved += out.decision.move == Move::Go ? 1 : 0;
                 noWay += out.report.state == State::NoWay ? 1 : 0;
                 cannotMove += out.report.state == State::CannotMove ? 1 : 0;
             });
        if (record && tally.failed > failedBefore && counterexamples++ < 10)
            std::printf("counterexample: flee seed %u (%ld failing checks)\n", seed, tally.failed - failedBefore);
    }
    currentSeed = 0;
    if (record)
        std::printf(
            "flee search: %d worlds of %d steps from seed %u: %ld steps, %ld moved, %ld no way, %ld cannot "
            "move\n",
            worlds, FLEE_STEPS, FLEE_SEED, steps, moved, noWay, cannotMove);
    if (record)
    {
        std::printf("invariant 18 turns of more than 90 degrees (all cases), by first cause (returns within %d steps):",
                    RETURN_STEPS);
        for (std::size_t c = 0; c < TURN_CAUSES; ++c)
            std::printf("%s %s %ld (%ld)", c ? "," : "", TURN_CAUSE_NAMES[c], turnCause[c], turnReturns[c]);
        std::printf("\n");
    }
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 21> MUTANTS{{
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
    {Mutant::StandingWinsTie, "lets standing win a fleeing bot's tie", 13},
    {Mutant::KeepOutAheadWithMargin, "measures a fleeing bot's keep-outs 3 s ahead with the margin", 14},
    {Mutant::AwayAboveKeepOuts, "ranks the way away above the keep-outs", 14},
    {Mutant::TrailBehind, "lets the trail draw a fleeing bot towards a point behind it", 18},
    {Mutant::WatchRefuses, "refuses raw orders while watching", 20},
    {Mutant::AttentionNearOnly, "gives attention within 30 yd only", 21},
    {Mutant::AttentionStill, "takes the creatures as standing", 21},
    {Mutant::AttentionAnySide, "gives every unit attention", 22},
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
        SearchFlee(FLEE_MUTANT_WORLDS, false);
        SearchWatch(WATCH_MUTANT_WORLDS, false);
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

// The largest allowed counts: every unit an enemy, the list full, the defaults added; open floor, a ring of walls, and
// open floor for a fleeing bot (five homes in the list)
void Timing()
{
    currentCase = "timing";
    constexpr std::array<char const*, 3> passes{"open floor", "every direction refused", "fleeing, open floor"};
    for (int pass = 0; pass < 3; ++pass)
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
        if (pass == 2)
        {
            script.walk.resize(LIST_MAX - 5);
            for (int home = 0; home < 5; ++home)
                script.walk.push_back(
                    PointEntry({-10.0f + static_cast<float>(home), -8.0f + 4.0f * static_cast<float>(home)},
                               Kind::AwayFrom, 0.0f, Rank::FlightHome));
        }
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
            last.prepared.unitCount, last.prepared.entryCount, passes[static_cast<std::size_t>(pass)], us,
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
        bool const flee = argv[2][0] == 'f';  // `trace f<seed>`: a fleeing world
        traceSeed = static_cast<std::uint32_t>(std::strtoul(argv[2] + (flee ? 1 : 0), nullptr, 10));
        traceCase = traceSeed ? nullptr : argv[2];
        tally.quiet = true;
        if (traceCase)
            HandMade();
        else
        {
            currentSeed = traceSeed;
            currentCase = flee ? "flee-search" : "search";
            World world(traceSeed);
            Script script;
            if (flee)
                MakeFleeWorld(world, script);
            else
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
            Play(world, script, flee ? FLEE_STEPS : WORLD_STEPS, NoStep);
        }
        return 0;
    }
    Check(0, FlightRanksHold(),
          "flight: the default keep-out above the home distance, above the strike reach, above the trail, above the "
          "test goals; none of the flight's rows wakes the AI (AS.26, INTERFACE.md §19.1)");
    fingerprinting = true;
    HandMade();
    std::printf("hand-made cases: %ld passed, %ld failed\n", tally.passed, tally.failed);
    Search(SEARCH_WORLDS, true);
    fingerprinting = false;
    std::printf("non-fleeing decisions: fingerprint %016llx, before AS27a %016llx\n",
                static_cast<unsigned long long>(fingerprint), static_cast<unsigned long long>(NON_FLEEING_FINGERPRINT));
    currentCase = "fingerprint";
    Check(19, fingerprint == NON_FLEEING_FINGERPRINT, "a bot that does not flee got other decisions than before AS27a");
    SearchFlee(FLEE_WORLDS, true);
    SearchWatch(WATCH_WORLDS, true);
    std::printf("search: %d worlds of %d steps from seed %u\n", SEARCH_WORLDS, WORLD_STEPS, SEED);
    std::printf(
        "invariant 4 exempted (all cases; search worlds): %ld returns the ground forced (%ld worlds), %ld "
        "sidesteps a kept rank forced (%ld worlds), %ld wobbles getting out of what every option breaks (%ld worlds; "
        "AS.23)\n",
        exempted[0], exemptedWorlds[0], exempted[1], exemptedWorlds[1], exempted[2], exemptedWorlds[2]);
    for (int i = 1; i <= INVARIANTS; ++i)
    {
        if (i == LIVE_INVARIANT)
            continue;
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
