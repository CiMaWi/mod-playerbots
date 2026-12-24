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
// rides, each with its own case. The walk's choice (AS18a, AS.31, AS.33, AS.49 to AS.53, §19.7): invariants 23 to 32
// over generated ways, creatures and walls, the harness's five drawn cases printed, and its wrong rules caught.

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
#include <utility>
#include <vector>

#include "SteeringRanks.h"
#include "SteeringRules.h"
#include "SteeringSourceRules.h"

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
constexpr int INVARIANTS = 62;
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
// Invariant 19: the decisions of the hand-made cases and the search at bf74acc9, before AS27a (none of them flees);
// renewed at AT60, whose rule 1 drops the disc of a creature that fights someone else or runs home (0x87badffee98cb64f
// before it), and at the reach that waits for no enemy that does not come (invariant 60; 0x9740c7259145deac before it)
constexpr std::uint64_t NON_FLEEING_FINGERPRINT = 0xa0bdc814c67bdbdcull;
// The watch (AS16)
constexpr std::uint32_t WATCH_SEED = 20261214;
constexpr int WATCH_WORLDS = 4000;
constexpr int WATCH_MUTANT_WORLDS = 600;
constexpr int WATCH_SAMPLES = 100;  // invariant 21: the next second sampled this often
// Invariant 33: the horizon is sampled WATCH_SAMPLES times; a creature this much beyond the reach at every sample is
// surely not near (a sample's step is at most 3 s / 100 at 28 yd/s closing)
constexpr float RECOVER_NEAR_MARGIN = 0.5f;

constexpr std::uint32_t WALK_SEED = 20261215;
constexpr int WALK_WORLDS = 3000;
constexpr int WALK_MUTANT_WORLDS = 400;
constexpr float WALK_EPS = 0.05f;             // the truth's margin: a case nearer a boundary than this is not judged
constexpr float CLOSE_EPS = 1e-3f;            // float noise in "closes on the point"
constexpr std::uint32_t WALK_LOOK_MS = 2500;  // invariant 26: the looks while the facts hold
// Invariant 39 (AT7, AT.8): each search and flee world played again with a carry of a few steps in its first half
constexpr int CARRIED_WORLDS = 400;
// AT60 (§3.13): the walk past a creature the bot can take, played step by step
constexpr std::uint32_t PAST_SEED = 20261217;
constexpr int PAST_WORLDS = 800;
constexpr int PAST_MUTANT_WORLDS = 200;
constexpr std::uint32_t PAST_STEPS_MAX = 400;  // 80 s
constexpr std::uint32_t PAST_LOOK_MS = 2000;   // invariant 42: the time a detour may take over its price and margin
constexpr std::uint32_t PAST_STAND_MS = 2000;  // invariant 43: the longest the bot may stand
// Invariant 45: the walk's answers for the free creatures the bot cannot take at 8d46a5f9a, before AT60
constexpr std::uint64_t FREE_ANSWERS_FINGERPRINT = 0x189d45c4ab164db0ull;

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
                                                           "watch-friend",
                                                           "walk-off",
                                                           "walk-target",
                                                           "walk-take",
                                                           "walk-wait",
                                                           "walk-stayer",
                                                           "walk-pure",
                                                           "walk-round",
                                                           "walk-corridor",
                                                           "walk-end",
                                                           "walk-source",
                                                           "recover-near",
                                                           "threat-band",
                                                           "threat-sight",
                                                           "threat-floor",
                                                           "threat-order",
                                                           "sight-memory",
                                                           "carried",
                                                           "past-answers",
                                                           "past-way",
                                                           "past-time",
                                                           "past-still",
                                                           "past-once",
                                                           "past-unchanged",
                                                           "busy",
                                                           "past-aim",
                                                           "chosen-open",
                                                           "chosen-keep",
                                                           "chosen-one",
                                                           "past-beyond",
                                                           "past-clear",
                                                           "past-piece",
                                                           "past-wide",
                                                           "order-end",
                                                           "past-closed",
                                                           "walk-goal",
                                                           "close-way",
                                                           "stand-ranks",
                                                           "comes-now",
                                                           "ground-again",
                                                           "chased-late"};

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
bool carriedStep = false;  // invariant 39: a spell's movement carries the bot in this step (AT.8)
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
// creature that would not attack never has attention. The walk's choice (AS18a): 23 a creature off the way that does
// not approach gets nothing, and one on the way is never left (the order's target and a creature fighting the bot
// aside); 24 the order's target is never gone round, is attacked when takeable, and its keep-out is dropped from the
// walk's entries; 25 nothing whose judgement is not a take is attacked, unknown included; 26 every wait ends: a wait
// only while its own clock has run less than the net, and with the facts held it ends in danger; 27 only a creature
// that wanders, patrols or is unknown is waited for, and one that stays put with no way round raises danger at once;
// 28 the same inputs give the same answers, and neither the creatures' order nor the time alone changes one; 29 every
// "go round" has a probe move that keeps every keep-out over the horizon, closes on the point 25 yd ahead and passes
// the ground; 30 where no heading does all three, nothing is gone round; 31 only the end of a fresh way is the walk's
// own: one inside a keep-out is no way round, any other end decides nothing while the probe gains, and "again" comes
// only on a way that is not fresh; 32 the way is cut at 90 yd, and the walk source withdraws when no creature with
// attention touches the rest of its way and runs dry at an end inside a keep-out or where the bot stands. Recovery's
// (AS15, AS.56): 33 a creature is near exactly when it would attack and its keep-out disc covers the standing bot now
// or within the horizon, the 30 yd circle alone making none near; every creature near has attention. Who is a threat
// (AT1a, AT.5), over worlds with floors over each other and walls: 34 a creature that does not fight the bot and is
// outside the engine's height band, or out of sight for SIGHT_LAPSE_SECONDS, has no keep-out, no attention, is not
// near and is on no way, and one that fights the bot keeps what it had; 35 one the engine could let start on the bot
// (inside its band and in sight, or out of sight for less than the lapse) keeps its keep-out, and where the bot stands
// in its reach that keep-out covers the bot, gives attention and is near, the band measured where the bot stands or
// its way runs within the keep-out's radius (HeightToWay, AT2a3); 36 with one floor and no wall every answer
// is the one the new inputs' defaults give, and those answer as before AT1a; 37 no answer depends on the units' order.
// The near fill's sight (AT1b): 38 a unit whose sight matters (SightMatters) and that it does not ask of the engine
// (SightDecides) gains or loses no attention and no nearness by its sight, and one it asks has either in sight; an
// unknown sight counts the unit, a sight lost lapses SIGHT_LAPSE_SECONDS after the last one seen, one never seen at
// once, and no older answer replaces a newer. A close within (VP14a):
// 58 the bot comes to rest inside its range wherever the ground leads straight there, and its own way leaves no rank
// above it worse off
// The stand's rows (positioning VP14a): 59 beside each row they can meet, the upper one's decision wins
// 60 a reach waits only for an enemy that comes to the bot now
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
    int carriedFrom = -1;  // AT7: a spell's movement carries the bot in these steps
    int carriedTo = -1;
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
        if (unit.side != Side::Enemy || unit.aggroReach <= 0.0f || unit.targetsBot || unit.state != UnitState::Free)
            continue;  // AT60: one that fights the bot, someone else or runs home keeps no radius
        UnitTrack(unit, bot.data(), track.data());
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
        Check(13, d.move == Move::None && state == (carriedStep ? State::Carried : State::CannotMove),
              "a fleeing bot that cannot move got an order");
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
    carriedStep = world.bot.carried;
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
    // AT.8: a carried step is no move of the layer; the history stays as it was before it
    if (!carriedStep)
    {
        // The layer's wobble row (AS5c) asks the header's test in every world: the same A, B, A, the same return forced
        Check(4,
              Wobbles(AsMove(run.previous[0]), AsMove(run.previous[1]), AsMove(value), run.previousRefused,
                      refusedNow) == (alternates && !forced),
              "the wobble row's test differs from invariant 4's");
        if (isStatic)
        {
            bool const sidestep =
                alternates && !forced && ((IsDirection(run.previous[1]) && lastForcedOff) || run.previousForcedOff);
            bool const inside =
                alternates && !forced && !sidestep && insideNow && run.previousInside && !run.insideWobbled;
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
    }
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
    // 39 (AT.8): while a spell's movement carries the bot, no order and no stop for any decision, no ground tested
    if (carriedStep && run.list.count)
        Check(39, d.move == Move::None && out.report.state == State::Carried && log.calls == 0,
              "a carried bot got an order or a stop");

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
        world.bot.carried = step >= script.carriedFrom && step < script.carriedTo;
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

// §4: the default disc at a free creature's place; none for one that runs home or fights someone else (AT60)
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
        Check(46, closest < 1.0f && run.reached, "default-home: a creature running home keeps a disc at its home");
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
    bool const shape = count == 2 && made[0].unitId == 10 && made[0].anchor == Anchor::Unit &&
                       made[0].rank == RankOf(Rank::DefaultKeepOut) && made[0].range == 13.0f && made[1].unitId == 17 &&
                       made[1].anchor == Anchor::Unit && made[1].rank == RankOf(Rank::TestKeepOut) &&
                       made[1].kind == Kind::FartherThan;
    Check(0, shape, "defaults: place while free, none while running home, fighting another or else; overrides");

    // AS.24: with a pet out the margin grows by the distance the pet follows at, on every default
    currentCase = "default-pet";
    std::size_t const withPet = AddDefaults(units.data(), units.size(), overrides.data(), overrides.size(),
                                            RankOf(Rank::DefaultKeepOut), 4.0f, false, made.data(), made.size());
    bool petShape = withPet == 2;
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
    bool fleeShape = fleeing == 2 && made[0].whole;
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

// Invariant 60: a bot that wants to be near an enemy that targets it walks there while the enemy stands (a caster, or
// another fighter that waits for the bot) or runs from it, and stands only for one that comes now
void CaseComesNow()
{
    currentCase = "comes-now";
    auto const first = [](bool moving, float angle, bool place = false)
    {
        World world = OpenWorld({0.0f, 0.0f});
        Body enemy = Enemy(1, {7.0f, 0.0f});
        enemy.unit.closesTo = 2.5f;
        enemy.unit.targetsBot = true;
        enemy.unit.state = UnitState::FightsBot;
        enemy.unit.moving = moving;
        enemy.unit.moveAngle = angle;
        world.bodies.push_back(enemy);
        Script script;
        Entry entry = UnitEntry(1, Kind::Within, 3.0f, Rank::FightReach);
        if (place)
        {
            entry.anchor = Anchor::Offset;
            entry.x = -1.0f;
        }
        script.walk.push_back(entry);
        Output out;
        Play(world, script, 1, [&](int, Output const& step, Run const&) { out = step; });
        return out.decision.move;
    };
    Check(60, first(false, 0.0f) == Move::Go, "the bot waits for an enemy that targets it and stands");
    Check(60, first(true, 0.0f) == Move::Go, "the bot waits for an enemy that targets it and runs from it");
    Check(60, first(true, 0.25f * TWO_PI) == Move::Go, "the bot waits for an enemy that targets it and walks past it");
    Check(60, first(false, 0.0f, true) == Move::Go, "the bot waits for the enemy at whose side its place is");
    Check(60, first(true, 0.5f * TWO_PI, true) == Move::Stand, "the bot walks to its place at an enemy that comes");
    Check(60, first(true, 0.5f * TWO_PI) == Move::Stand, "the bot walks into an enemy that comes to it");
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
// VP14a: a close within of a point. Drawn starts, a wall close behind the point; then a cast's hold and a keep-out of
// a higher rank
void CaseCloseWay()
{
    currentCase = "close-way";
    Generator gen(SEED);
    for (int i = 0; i < 400; ++i)
    {
        int const kind = i % 4;  // 0, 1 open or a wall behind, 2 the bot's cast holds it, 3 a keep-out beside the way
        World world = OpenWorld({0.0f, 0.0f});
        float const turn = gen.Range(0.0f, TWO_PI);
        float const yards = gen.Range(0.6f, 14.0f);
        Point const to{std::cos(turn), std::sin(turn)};
        Point const point = Scale(to, yards);
        Point const side{-to.y, to.x};
        if (kind == 1)
            world.walls.push_back({Add(Add(point, Scale(to, CLEARANCE_YARDS + 0.1f)), Scale(side, 6.0f)),
                                   Add(Add(point, Scale(to, CLEARANCE_YARDS + 0.1f)), Scale(side, -6.0f))});
        std::vector<Entry> entries{PointEntry(point, Kind::Within, 0.5f, Rank::TestPlace)};
        entries[0].close = true;
        Point const centre = Add(point, Scale(side, 4.0f));
        if (kind == 2)
            entries.push_back(PointEntry({0.0f, 0.0f}, Kind::Within, 0.0f, Rank::FightHold));
        if (kind == 3)
            entries.push_back(PointEntry(centre, Kind::FartherThan, 4.2f, Rank::TestKeepOut));
        Input in;
        in.bot = world.bot;
        in.entries = entries.data();
        in.entryCount = entries.size();
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        for (int step = 0; step < 40; ++step)
        {
            in.nowMs = 1000 + STEP_MS * static_cast<std::uint32_t>(step);
            Output const out = Decide(
                in, [&](float angle, float length) { return GroundOf(world, {in.bot.x, in.bot.y}, angle, length); });
            in.memory = out.memory;
            if (out.decision.move != Move::Go)
                continue;
            float const go = std::min(out.decision.yards, in.bot.speed * STEP_SECONDS);
            in.bot.x += std::cos(out.decision.angle) * go;
            in.bot.y += std::sin(out.decision.angle) * go;
            Check(58, kind != 3 || Length(Sub(Point{in.bot.x, in.bot.y}, centre)) > 4.2f - RANK_TOLERANCE_YARDS,
                  "close-way: into a keep-out of a higher rank");
        }
        float const apart = Length(Sub(Point{in.bot.x, in.bot.y}, point));
        if (kind < 2)
            Check(58, apart <= 0.5f + EPS, "close-way: the bot rests short of the point");
        if (kind == 2)
            Check(58, in.bot.x == 0.0f && in.bot.y == 0.0f, "close-way: the bot leaves its cast");
    }
}

// VP28: the unit the bot chases as it was a moment ago serves the entry marked late alone
void CaseChasedLate()
{
    currentCase = "chased-late";
    Unit runner;
    runner.id = 7;
    runner.x = 20.0f;
    Unit seen = runner;
    seen.x = 0.0f;
    seen.y = 20.0f;
    Entry reach = UnitEntry(7, Kind::Within, 5.0f, Rank::TestBand);
    reach.source = SOURCE_WALK;
    reach.endsAtMs = 5000;
    Input in;
    in.bot.speed = 7.0f;
    in.units = &runner;
    in.unitCount = 1;
    in.entries = &reach;
    in.entryCount = 1;
    in.defaultRank = RankOf(Rank::DefaultKeepOut);
    in.nowMs = 1000;
    World const world(SEED);
    auto const ground = [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); };
    auto const heads = [&](float x, float y)
    {
        Decision const go = Decide(in, ground).decision;
        return go.move == Move::Go && std::cos(go.angle) * x + std::sin(go.angle) * y > 0.9f;
    };
    Check(62, heads(1.0f, 0.0f), "chased-late: with no late place the bot runs to the unit");
    in.chased = &seen;
    Check(62, heads(1.0f, 0.0f), "chased-late: an entry not marked keeps the unit where it is");
    reach.late = true;
    Check(62, heads(0.0f, 1.0f), "chased-late: a marked one runs to where it was");
    seen.id = 8;
    Check(62, heads(1.0f, 0.0f), "chased-late: another unit's late place counts for nothing");
    seen.id = 7;
    // A keep-out of the same unit, now beside the bot: it leaves the true place, not the seen one
    reach = UnitEntry(7, Kind::FartherThan, 30.0f, Rank::TestKeepOut);
    reach.source = SOURCE_WALK;
    reach.endsAtMs = 5000;
    runner.x = 3.0f;
    seen.x = -3.0f;
    seen.y = 0.0f;
    Check(62, heads(-1.0f, 0.0f), "chased-late: a keep-out holds from where the unit is");
}

// A walk that goes nowhere from an edge two polygons share is asked again (GroundAgain). The floor here: open to the
// west, and its answer comes from the wrong polygon, whose edge the place lies on, while `wrong` says so
void CaseGroundAgain()
{
    currentCase = "ground-again";
    constexpr float FLOOR_Z = 2.0f;
    int asked = 0;
    auto const open = [&asked](auto const& wrong)
    {
        return [&asked, wrong](float x, float y, float z, float angle, float yards)
        {
            ++asked;
            GroundAnswer answer;
            answer.status = Ground::Floor;
            answer.reached = wrong(x, z) ? 0.0f : yards;
            answer.endX = x + std::cos(angle) * answer.reached;
            answer.endY = y + std::sin(angle) * answer.reached;
            answer.endZ = FLOOR_Z;
            return answer;
        };
    };
    float const west = TWO_PI / 2.0f;
    auto const tilted = open([](float, float z) { return std::fabs(z - FLOOR_Z) > 0.05f; });
    GroundAnswer answer = GroundAgain(0.0f, 0.0f, FLOOR_Z + 0.2f, west, 3.0f, tilted);
    Check(61, Passes(answer, 3.0f) && asked == 3, "ground-again: at the floor's height the walk is found");
    auto const near = open([](float x, float) { return x > -0.07f; });
    answer = GroundAgain(0.0f, 0.0f, FLOOR_Z, west, 3.0f, near);
    Check(61, Passes(answer, 3.0f) && std::fabs(answer.endX + 3.0f) < EPS,
          "ground-again: from a little ahead it ends where the whole walk does");
    asked = 0;
    answer = GroundAgain(0.0f, 0.0f, FLOOR_Z, west, 3.0f, open([](float, float) { return true; }));
    Check(61, answer.status == Ground::Floor && answer.reached == 0.0f && asked == 4,
          "ground-again: before a real edge it goes nowhere");
    asked = 0;
    answer = GroundAgain(0.0f, 0.0f, FLOOR_Z, west, 3.0f, open([](float, float) { return false; }));
    Check(61, Passes(answer, 3.0f) && asked == 1, "ground-again: a walk that goes on is asked once");
    asked = 0;
    answer = GroundAgain(0.0f, 0.0f, FLOOR_Z, west, 3.0f,
                         [&asked](float, float, float, float, float)
                         {
                             ++asked;
                             GroundAnswer none;
                             none.status = Ground::NoFloor;
                             return none;
                         });
    Check(61, answer.status == Ground::NoFloor && asked == 1, "ground-again: a bot on no floor is asked once");
    // A real edge at x = 0 with more floor `gap` beyond it, `drop` lower: from a little ahead the walk begins there
    auto const beyond = [](float gap, float drop)
    {
        return [gap, drop](float x, float y, float, float angle, float yards)
        {
            bool const far = x < -gap + EPS;
            float const step = std::cos(angle) * yards;
            GroundAnswer walk;
            walk.status = Ground::Floor;
            walk.endX = far ? std::min(x + step, -gap) : std::max(x + step, 0.0f);
            walk.endY = y;
            walk.endZ = far ? FLOOR_Z - drop : FLOOR_Z;
            walk.reached = std::fabs(walk.endX - x);
            return walk;
        };
    };
    answer = GroundAgain(0.0f, 0.0f, FLOOR_Z, west, 3.0f, beyond(0.08f, 0.0f));
    Check(61, answer.reached == 0.0f, "ground-again: a walk from beyond a gap does not count");
    answer = GroundAgain(0.0f, 0.0f, FLOOR_Z, west, 3.0f, beyond(0.03f, 2.0f));
    Check(61, answer.reached == 0.0f, "ground-again: a walk from the foot of a ledge does not count");
}

// Positioning §1.7: the stand's two rows beside each row they can meet; both want the bot, in opposite directions, and
// the upper one gets it
void CaseStandRanks()
{
    currentCase = "stand-ranks";
    auto const rankOf = [](Rank rank)
    {
        if (mutant == Mutant::HideUnderReach && (rank == Rank::StandHide || rank == Rank::FightReach))
            rank = rank == Rank::StandHide ? Rank::FightReach : Rank::StandHide;
        return RankOf(rank);
    };
    auto const wins = [&rankOf](Rank upper, Rank lower)
    {
        for (float const side : {1.0f, -1.0f})
            for (bool const first : {true, false})
            {
                std::array<Entry, 2> entries{PointEntry({10.0f * side, 0.0f}, Kind::Within, 0.5f, upper),
                                             PointEntry({-10.0f * side, 0.0f}, Kind::Within, 0.5f, lower)};
                entries[0].rank = rankOf(upper);
                entries[1].rank = rankOf(lower);
                for (std::size_t i = 0; i < entries.size(); ++i)
                {
                    Rank const rank = i ? lower : upper;
                    entries[i].close = rank == Rank::StandHide || rank == Rank::StandNear;
                }
                if (!first)
                    std::swap(entries[0], entries[1]);
                World world = OpenWorld({0.0f, 0.0f});
                Input in;
                in.bot = world.bot;
                in.entries = entries.data();
                in.entryCount = entries.size();
                in.defaultRank = RankOf(Rank::DefaultKeepOut);
                in.nowMs = 1000;
                Output const out =
                    Decide(in, [&](float angle, float yards) { return GroundOf(world, {}, angle, yards); });
                Check(59, out.decision.move == Move::Go && std::cos(out.decision.angle) * side > 0.9f,
                      "a row of the stand goes before one above it, or behind one under it");
            }
    };
    for (Rank const above : {Rank::TestKeepOut, Rank::TestHoldStill, Rank::FightDanger, Rank::FightHold,
                             Rank::DefaultKeepOut, Rank::FightShift})
        wins(above, Rank::StandHide);
    for (Rank const under : {Rank::FightReach, Rank::FightKeepLow, Rank::FightPlace, Rank::FightBack, Rank::Walk})
        wins(Rank::StandHide, under);
    for (Rank const above :
         {Rank::TestKeepOut, Rank::TestHoldStill, Rank::FightDanger, Rank::FightHold, Rank::DefaultKeepOut,
          Rank::Recover, Rank::FightShift, Rank::FightReach, Rank::FightKeepLow, Rank::FightPlace, Rank::FightBack})
        wins(above, Rank::StandNear);
    for (Rank const under : {Rank::TestBand, Rank::TestPlace, Rank::Walk})
        wins(Rank::StandNear, under);
    Check(59, RankOf(Rank::StandHide) > RankOf(Steering::WAKE_RANK), "a broken row of the stand wakes the AI");
}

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
             [&](int, Output const& out, Run const&) {
                 none = none && out.decision.move == Move::None && out.report.state == State::CannotMove &&
                        out.groundTests == 0;
             });
        Check(13, none, "flee-states: a stunned fleeing bot gets no order and tests no ground");
    }
}

// World PvP WP63: a flight from a unit runs from where the near picture has it, not from where its source saw it last;
// from a unit out of the picture, from there
void CaseFleeUnit()
{
    currentCase = "flee-unit";
    for (bool const seen : {true, false})
    {
        World world = OpenWorld({0.0f, 0.0f});
        world.isStatic = true;
        if (seen)
            world.bodies.push_back(Enemy(1, {5.0f, 0.0f}));
        Script script;
        script.walk.push_back(UnitEntry(1, Kind::AwayFrom, 0.0f, Rank::FlightHome));
        script.walk.back().x = -5.0f;
        bool right = true;
        Play(world, script, 5,
             [&](int, Output const& out, Run const&)
             {
                 right = right && out.report.flees && out.decision.move == Move::Go &&
                         (std::cos(out.decision.angle) < 0.0f) == seen;
             });
        Check(18, right,
              seen ? "flee-unit: the bot runs from where the unit is now"
                   : "flee-unit: a unit out of the picture is where its source saw it");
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
// with an aggro reach against the bot; its reach plus the margin and the pet's distance is measured from its place,
// whatever it does (AT60), and it walks straight on at its velocity. A busy one (it fights someone else or runs home)
// is near no resting bot
bool TruthAttacks(Unit const& u) { return u.side == Side::Enemy && u.aggroReach > 0.0f; }

bool TruthBusy(Unit const& u) { return u.state == UnitState::RunsHome || u.state == UnitState::FightsOther; }

Point TruthAnchor(Unit const& u, float seconds)
{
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
        // Invariant 33: recovery's near, the bot standing, over the whole horizon; a margin for the sampling
        float nearest = Length(Sub(TruthAnchor(unit, 0.0f), Point{bot.x, bot.y}));
        for (int k = 1; k <= WATCH_SAMPLES; ++k)
            nearest = std::min(
                nearest, Length(Sub(TruthAnchor(unit, ATTENTION_SECONDS * k / WATCH_SAMPLES), Point{bot.x, bot.y})));
        bool const near = RecoveryNear(bot, unit);
        if (TruthBusy(unit))
            Check(33, !near, "a creature that fights someone else or runs home is near (AT60)");
        else if (nearest < reach - EPS)
            Check(33, near, "a creature whose keep-out covers the standing bot within the horizon is not near");
        if (nearest >= reach + RECOVER_NEAR_MARGIN)
            Check(33, !near, "a creature whose keep-out never covers the standing bot is near");
        if (near && bot.velocity.x == 0.0f && bot.velocity.y == 0.0f)
            Check(33, listed, "a creature near the standing recovering bot has no attention");
    }
    for (std::size_t u = 0; u < unitCount; ++u)
        if (!TruthAttacks(units[u]))
            Check(33, !RecoveryNear(bot, units[u]), "a creature that would not attack is near");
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
        {
            Check(20, RefusesRaw(active != 0, armed != 0) == (active != 0),
                  "a raw order is refused without entries, or let through with them");
            // CF13c (FP3): the fight's entries alone refuse nothing; beside another source's they refuse as before
            Check(20, !RefusesRaw(active != 0, armed != 0, true), "the fight's entries alone refused a raw order");
        }
    {
        constexpr std::uint8_t fight = static_cast<std::uint8_t>(Steering::Source::Fight);
        constexpr std::uint8_t shift = static_cast<std::uint8_t>(Steering::Source::Shift);
        constexpr std::uint8_t stand = static_cast<std::uint8_t>(Steering::Source::Stand);
        constexpr std::uint8_t walk = static_cast<std::uint8_t>(Steering::Source::Walk);
        constexpr std::uint8_t flight = static_cast<std::uint8_t>(Steering::Source::Flight);
        Check(20, Steering::OnlyFightSources(List{}), "an empty list held another source's entries");
        Entry entry;
        // The fight's rows, the shift's and the stand's, each alone and together; alone and beside a flight or a walk
        for (int held = 1; held < 8; ++held)
            for (std::uint8_t const other : {fight, flight, walk})
            {
                List list;
                if (held & 1)
                    Replace(list, fight, &entry, 1, 0, 1000);
                if (held & 2)
                    Replace(list, shift, &entry, 1, 0, 1000);
                if (held & 4)
                    Replace(list, stand, &entry, 1, 0, 1000);
                bool const alone = other == fight;
                if (!alone)
                    Replace(list, other, &entry, 1, 0, 1000);
                bool const only = Steering::OnlyFightSources(list);
                Check(20, only == alone, "the fight's own sources alone, or beside another, read wrong");
                Check(20, RefusesRaw(Active(list), false, only) == !alone,
                      "a raw order refused by the fight's own entries, or let through beside another source's");
            }
        // Positioning §1.8's table: each kind in each stance, alone and beside another source
        using Steering::Raw;
        for (int stance = 0; stance < 3; ++stance)
            for (std::uint8_t const other : {fight, flight, walk})
                for (Raw const raw : {Raw::Move, Raw::Turn, Raw::Own, Raw::Order})
                {
                    List list;
                    Replace(list, other, &entry, 1, 0, 1000);
                    Entry place;
                    place.rank = RankOf(stance == 2 ? Rank::StandHide : Rank::StandNear);
                    if (stance)
                        Replace(list, stand, &place, 1, 0, 1000);
                    bool const refused = other != fight || (stance == 2 && raw != Raw::Order);
                    Check(20, Steering::RefusesRaw(list, false, raw) == refused,
                          "a raw order's kind and the stance refuse it, or let it through, against the table");
                }
        // Behind cover with its place shut: no entry says so, and the walk back into sight is refused all the same
        for (bool const fightRow : {false, true})
            for (Raw const raw : {Raw::Move, Raw::Turn, Raw::Own, Raw::Order})
            {
                List list;
                if (fightRow)
                    Replace(list, fight, &entry, 1, 0, 1000);
                Check(20, Steering::RefusesRaw(list, false, raw, true) == (raw != Raw::Order),
                      "a bot behind cover without an entry lets a walk through, or keeps an order");
            }
        for (Raw const raw : {Raw::Move, Raw::Own, Raw::Order})
            Check(20, Steering::IsWalk(raw), "a walk that does not count as one");
        Check(20, !Steering::IsWalk(Raw::Turn), "a turn counts as a walk");
    }
    for (int bits = 0; bits < 128; ++bits)
    {
        WatchIn in;
        in.moves = (bits & 1) != 0;
        in.inFight = (bits & 2) != 0;
        in.ghost = (bits & 4) != 0;
        in.aboard = (bits & 8) != 0;
        in.inFlight = (bits & 16) != 0;
        in.resting = (bits & 32) != 0;
        in.sick = (bits & 64) != 0;
        bool const afoot = (bits & 28) == 0;
        // AS15 (AS.56): a resting bot is watched standing and through the combat flag; a sick one with the flag down
        bool const expected = afoot && (in.resting || (!in.inFight && (in.moves || in.sick)));
        Check(20, Watches(in) == expected,
              "the watch arms other than on a move outside a fight or for a recovering bot, alive, afoot");
        if ((bits & 96) == 0)
            Check(20, Watches(in) == (bits == 1), "the watch arms other than on a move outside a fight, alive, afoot");
    }
}

// Invariant 33 (AS15, AS.56): the bot stands resting. A creature 25 yd off with a 10 yd reach has attention and is not
// near; one 12 yd off is; one walking at it from 16 yd is; a creature running home is near only by its home; the
// bot's own move counts nothing; a friend beside it is never near
void CaseRecoverNear()
{
    currentCase = "recover-near";
    Watcher bot;
    std::array<Unit, 6> units{WatchUnit(1, {25.0f, 0.0f}, 10.0f),  WatchUnit(2, {0.0f, 12.0f}, 10.0f),
                              WatchUnit(3, {-16.0f, 0.0f}, 10.0f), WatchUnit(4, {2.0f, 2.0f}, 10.0f),
                              WatchUnit(5, {0.0f, -14.0f}, 10.0f), WatchUnit(6, {1.0f, 0.0f}, 20.0f)};
    units[2].moving = true;
    units[2].moveAngle = 0.0f;  // towards the bot at 7 yd/s
    units[3].state = UnitState::RunsHome;
    units[3].homeX = 60.0f;
    units[3].homeY = 0.0f;
    units[5].side = Side::Ally;
    CheckWatch(bot, units.data(), units.size());
    Check(33, HasAttention(bot, units[0]) && !RecoveryNear(bot, units[0]),
          "recover-near: a creature 25 yd off with a 10 yd reach is near (the 30 yd circle counted)");
    Check(33, RecoveryNear(bot, units[1]), "recover-near: a creature 12 yd off with a 10 yd reach is not near");
    Check(33, RecoveryNear(bot, units[2]), "recover-near: a creature walking at the bot from 16 yd is not near");
    Check(33, !RecoveryNear(bot, units[3]), "recover-near: a creature running home is near by its place");
    units[3].x = -5.0f;
    Check(33, !RecoveryNear(bot, units[3]) && HasAttention(bot, units[3]),
          "recover-near: a creature running home 5 yd off is near, or lost its attention (AT60)");
    Check(33, !RecoveryNear(bot, units[4]), "recover-near: a creature 14 yd off with a 10 yd reach is near");
    Watcher stepping = bot;
    stepping.velocity = {0.0f, -7.0f};  // the layer steps it towards the creature 14 yd off
    Check(33, HasAttention(stepping, units[4]) && !RecoveryNear(stepping, units[4]),
          "recover-near: the bot's own step makes a creature near");
    Check(33, !RecoveryNear(bot, units[5]), "recover-near: a friend beside the bot is near");
    Check(33, AnyRecoveryNear(bot, units.data(), units.size()) && !AnyRecoveryNear(bot, units.data(), 1),
          "recover-near: the picture's answer is not any creature's");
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
    // A creature that runs home is watched at its place (AT60)
    Unit home = WatchUnit(6, {0.0f, 2.0f}, 10.0f);
    home.state = UnitState::RunsHome;
    home.homeX = 70.0f;
    home.homeY = 30.0f;
    bot.petYards = 0.0f;
    Check(0, Attend(bot, &home, 1).count == 1, "watch-reach: a creature running home is watched at its home");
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
        // two draws in one call are made last argument first, as MSVC evaluates them: the same worlds everywhere
        float const reach = g.Range(3.0f, 45.0f);
        units[u] = WatchUnit(100 + u, {g.Range(-50.0f, 50.0f), g.Range(-50.0f, 50.0f)}, reach);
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

// The walk's choice (AS18a; AS.31, AS.33, AS.49 to AS.53; INTERFACE.md §19.7): a way from the bot, the creatures with
// its attention as the awareness picture describes them, the rest of the near picture, and walls for the probe's
// ground. The truth below is the test's own geometry, written apart from the rule
struct WalkWorld
{
    explicit WalkWorld(std::uint32_t seed) : ground(seed) {}

    World ground;             // the bot, and the walls the probe's ground answers from
    std::vector<Point> path;  // the spline's points after the bot
    bool fresh = false;
    bool piece = false;  // AT61b: the spline is a piece of its order's way, which ends at orderEnd
    Point orderEnd;
    std::vector<Unit> units;  // the near picture: the creatures with attention first, in their order
    std::vector<Met> met;
    std::uint32_t nowMs = 100000;
    float fightSeconds = FIGHT_SECONDS;
};

constexpr std::array<char const*, 3> JUDGED_WORDS{"take", "leave", "unknown"};

WalkIn InOf(WalkWorld const& w)
{
    WalkIn in;
    in.bot = w.ground.bot;
    in.way = WayOf(Point{in.bot.x, in.bot.y}, w.path.data(), w.path.size(), w.fresh);
    in.way.piece = w.piece;
    in.way.orderEnd = w.orderEnd;
    in.units = w.units.data();
    in.unitCount = w.units.size();
    in.met = w.met.data();
    in.metCount = w.met.size();
    in.defaultRank = RankOf(Rank::DefaultKeepOut);
    in.walkRank = RankOf(Rank::Walk);
    in.walkSource = Steering::SourceValue(Steering::Source::Walk);
    in.nowMs = w.nowMs;
    in.fightSeconds = w.fightSeconds;
    return in;
}

// The ground from the bot's place, or from where an earlier answer ended (a way past's second piece)
WalkOut ChooseOf(WalkWorld const& w, WalkIn const& in)
{
    Point const from{in.bot.x, in.bot.y};
    return Choose(in, [&](GroundAnswer const* after, float angle, float yards)
                  { return GroundOf(w.ground, after ? Point{after->endX, after->endY} : from, angle, yards); });
}

float TruthFromPiece(Point p, Point a, Point b)
{
    float const dx = b.x - a.x;
    float const dy = b.y - a.y;
    float const length2 = dx * dx + dy * dy;
    float t = length2 > 0.0f ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / length2 : 0.0f;
    t = std::fmin(1.0f, std::fmax(0.0f, t));
    return std::hypot(p.x - (a.x + t * dx), p.y - (a.y + t * dy));
}

// The nearest two pieces come: none when they cross, else an end's distance from the other piece
float TruthPieces(Point a, Point b, Point c, Point d)
{
    auto const side = [](Point o, Point p, Point q) { return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x); };
    float const s1 = side(c, d, a);
    float const s2 = side(c, d, b);
    float const s3 = side(a, b, c);
    float const s4 = side(a, b, d);
    if (((s1 > 0.0f && s2 < 0.0f) || (s1 < 0.0f && s2 > 0.0f)) &&
        ((s3 > 0.0f && s4 < 0.0f) || (s3 < 0.0f && s4 > 0.0f)))
        return 0.0f;
    return std::fmin(std::fmin(TruthFromPiece(a, c, d), TruthFromPiece(b, c, d)),
                     std::fmin(TruthFromPiece(c, a, b), TruthFromPiece(d, a, b)));
}

// The nearest a point that moves straight from a to b comes to the way
float TruthFromWay(Way const& way, Point a, Point b)
{
    if (way.count == 1)
        return TruthFromPiece(way.points[0], a, b);
    float best = std::numeric_limits<float>::max();
    for (std::size_t i = 1; i < way.count; ++i)
        best = std::fmin(best, TruthPieces(a, b, way.points[i - 1], way.points[i]));
    return best;
}

float TruthLength(Way const& way)
{
    float length = 0.0f;
    for (std::size_t i = 1; i < way.count; ++i)
        length += std::hypot(way.points[i].x - way.points[i - 1].x, way.points[i].y - way.points[i - 1].y);
    return length;
}

Point TruthAhead(Way const& way, float yards)
{
    for (std::size_t i = 1; i < way.count; ++i)
    {
        Point const a = way.points[i - 1];
        Point const b = way.points[i];
        float const piece = std::hypot(b.x - a.x, b.y - a.y);
        if (piece > 0.0f && yards <= piece)
            return {a.x + (b.x - a.x) * yards / piece, a.y + (b.y - a.y) * yards / piece};
        yards -= piece;
    }
    return way.points[way.count - 1];
}

bool TruthFights(Unit const& u) { return u.targetsBot || u.state == UnitState::FightsBot; }

// A creature's keep-out: a free enemy with an aggro reach that neither targets nor fights the bot (AT60: one that
// fights someone else or runs home starts no fight); its reach plus the margin and the pet's distance, at its place
// and moving with it
bool TruthKeepOut(Unit const& u, float pet, Point& centre, float& radius, Point& velocity)
{
    if (u.side != Side::Enemy || u.aggroReach <= 0.0f || TruthFights(u) || u.state != UnitState::Free)
        return false;
    centre = Point{u.x, u.y};
    velocity = u.moving && u.allowedSpeed > 0.0f
                   ? Point{std::cos(u.moveAngle) * u.allowedSpeed, std::sin(u.moveAngle) * u.allowedSpeed}
                   : Point{};
    radius = u.aggroReach + AGGRO_MARGIN_YARDS + std::max(0.0f, pet);
    return true;
}

bool TruthWanted(WalkWorld const& w, std::uint64_t id)
{
    for (Met const& m : w.met)
        if (m.wanted && m.unit.id == id)
            return true;
    return false;
}

// The walk's point (AS18b): the first place 25 yd plus whole steps on along the way outside every keep-out of the
// picture (the order's targets' dropped), else the way's end. False: a place nearer a keep-out's edge than WALK_EPS
bool TruthWalkPoint(WalkWorld const& w, Way const& way, float pet, Point& point)
{
    float const length = TruthLength(way);
    for (float yards = WAY_AHEAD_YARDS; yards < length; yards += WAY_POINT_STEP)
    {
        point = TruthAhead(way, yards);
        bool inside = false;
        for (Unit const& u : w.units)
        {
            Point centre;
            Point velocity;
            float radius = 0.0f;
            if (TruthWanted(w, u.id) || !TruthKeepOut(u, pet, centre, radius, velocity))
                continue;
            float const d = std::hypot(point.x - centre.x, point.y - centre.y);
            if (std::fabs(d - radius) < WALK_EPS)
                return false;
            inside = inside || d < radius;
        }
        if (!inside)
            return true;
    }
    point = way.points[way.count - 1];
    return true;
}

// A heading that keeps every keep-out over the horizon (the order's target's dropped), closes on the point over the
// order's stretch and whose stretch the ground passes; lenient by float noise, so that invariants 29 and 30 agree
bool TruthGood(WalkWorld const& w, WalkIn const& in, std::size_t candidate, Point point)
{
    float const angle = static_cast<float>(candidate) * TWO_PI / static_cast<float>(DIRECTIONS);
    Point const bot{in.bot.x, in.bot.y};
    Point const v{std::cos(angle) * in.bot.speed, std::sin(angle) * in.bot.speed};
    for (Unit const& u : w.units)
    {
        Point centre;
        Point velocity;
        float radius = 0.0f;
        if (TruthWanted(w, u.id) || !TruthKeepOut(u, in.bot.petYards, centre, radius, velocity))
            continue;
        Point const from{centre.x - bot.x, centre.y - bot.y};
        Point const to{from.x + (velocity.x - v.x) * HORIZON_SECONDS, from.y + (velocity.y - v.y) * HORIZON_SECONDS};
        if (TruthFromPiece(Point{}, from, to) < radius - 0.01f)
            return false;
    }
    float const before = std::max(0.0f, std::hypot(point.x - bot.x, point.y - bot.y) - WAY_POINT_YARDS);
    Point const after{bot.x + v.x * ORDER_SECONDS, bot.y + v.y * ORDER_SECONDS};
    float const then = std::max(0.0f, std::hypot(point.x - after.x, point.y - after.y) - WAY_POINT_YARDS);
    return then < before + CLOSE_EPS && Walkable(w.ground, bot, candidate, in.bot.speed * ORDER_SECONDS);
}

// AT61b: the way on to the walk's end, by the test: a piece's points and then its order's point, cut at 90 yd (WayOf,
// invariant 32); any other way as it is
Way TruthLeg(Way const& way)
{
    if (!way.piece || way.cut)
        return way;
    std::vector<Point> path(way.points.begin() + 1, way.points.begin() + static_cast<std::ptrdiff_t>(way.count));
    path.push_back(way.orderEnd);
    return WayOf(way.points[0], path.data(), path.size(), way.fresh);
}

// Invariant 51 (AT.27, §3.13 rule 2): a way past ends at a point of the way beyond the creature: on the way, farther
// along it than where the way comes nearest the creature, and outside its keep-out swept over the horizon. The way is
// the one on to the walk's end (AT61b)
void CheckPastEnd(WalkIn const& in, Unit const& creature, Point to)
{
    Point centre;
    Point velocity;
    float radius = 0.0f;
    if (!TruthKeepOut(creature, in.bot.petYards, centre, radius, velocity))
        return;
    Way const way = TruthLeg(in.way);
    float nearest = std::numeric_limits<float>::max();
    float nearestAlong = 0.0f;
    float off = std::numeric_limits<float>::max();
    float toAlong = 0.0f;
    float along = 0.0f;
    for (std::size_t i = 1; i < way.count; ++i)
    {
        Point const a = way.points[i - 1];
        Point const b = way.points[i];
        float const piece = std::hypot(b.x - a.x, b.y - a.y);
        auto const project = [&](Point p, float& distance)
        {
            float t = piece > 0.0f ? ((p.x - a.x) * (b.x - a.x) + (p.y - a.y) * (b.y - a.y)) / (piece * piece) : 0.0f;
            t = std::clamp(t, 0.0f, 1.0f);
            distance = std::hypot(p.x - (a.x + (b.x - a.x) * t), p.y - (a.y + (b.y - a.y) * t));
            return along + t * piece;
        };
        float distance = 0.0f;
        float const c = project(centre, distance);
        if (distance < nearest)
        {
            nearest = distance;
            nearestAlong = c;
        }
        float const e = project(to, distance);
        if (distance < off)
        {
            off = distance;
            toAlong = e;
        }
        along += piece;
    }
    Point const later{centre.x + velocity.x * ATTENTION_SECONDS, centre.y + velocity.y * ATTENTION_SECONDS};
    Check(
        51,
        off < WALK_EPS && toAlong + WALK_EPS >= nearestAlong && TruthPieces(to, to, centre, later) >= radius - WALK_EPS,
        "a way past ends short of the creature, off the way or inside its keep-out");
}

// Invariant 54 (AT61b, §3.13 rule 2): a way past is priced to the point of the way beyond the creature that makes its
// side cheapest. No point on the rule's grid (51's way on to the walk's end, from 25 yd or the creature's nearest in
// 2 yd steps, and its end) gives a two-piece way on the same side, clear of every keep-out of the picture, that costs
// clearly less (the rule keeps WAY_PAST_SLACK_YARDS outside the reach, the truth none). The truth's corner: walked out
// along the bot's tangent to the creature's keep-out until the second piece clears it, the creature on the same hand
void CheckPastCheapest(WalkIn const& in, Unit const& creature, PastWay const& past)
{
    Point centre;
    Point velocity;
    float radius = 0.0f;
    if (!past.found || !TruthKeepOut(creature, in.bot.petYards, centre, radius, velocity))
        return;
    Point const bot{in.bot.x, in.bot.y};
    auto const length = [](Point a, Point b) { return std::hypot(b.x - a.x, b.y - a.y); };
    float const chosen = length(bot, past.side) + length(past.side, past.to) - length(bot, past.to);
    float const fromBot = length(bot, centre);
    float const turn = (centre.x - bot.x) * (past.side.y - bot.y) - (centre.y - bot.y) * (past.side.x - bot.x);
    if (chosen < 1.0f || fromBot <= radius || std::fabs(turn) < 1e-3f)
        return;
    Point const later{centre.x + velocity.x * ATTENTION_SECONDS, centre.y + velocity.y * ATTENTION_SECONDS};
    float const angle = std::atan2(centre.y - bot.y, centre.x - bot.x) +
                        (turn > 0.0f ? 1.0f : -1.0f) * std::asin(std::min(1.0f, radius / fromBot));
    Point const u{std::cos(angle), std::sin(angle)};
    auto const clearOfAll = [&](Point a, Point b)
    {
        for (std::size_t n = 0; n < in.unitCount; ++n)
        {
            Unit const& unit = in.units[n];
            bool wanted = false;
            for (std::size_t i = 0; i < in.metCount; ++i)
                wanted = wanted || (in.met[i].wanted && in.met[i].unit.id == unit.id);
            Point c;
            Point v;
            float r = 0.0f;
            if (wanted || !TruthKeepOut(unit, in.bot.petYards, c, r, v))
                continue;
            if (TruthPieces(a, b, c, Point{c.x + v.x * ATTENTION_SECONDS, c.y + v.y * ATTENTION_SECONDS}) < r)
                return false;
        }
        return true;
    };
    Way const way = TruthLeg(in.way);
    std::vector<Point> points;
    std::vector<float> starts;
    float total = 0.0f;
    float nearest = std::numeric_limits<float>::max();
    float nearestAlong = 0.0f;
    for (std::size_t i = 1; i < way.count; ++i)
    {
        Point const a = way.points[i - 1];
        Point const b = way.points[i];
        float const piece = length(a, b);
        float t =
            piece > 0.0f ? ((centre.x - a.x) * (b.x - a.x) + (centre.y - a.y) * (b.y - a.y)) / (piece * piece) : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        float const off = length(centre, Point{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t});
        if (off < nearest)
        {
            nearest = off;
            nearestAlong = total + t * piece;
        }
        total += piece;
    }
    auto const at = [&](float yards)
    {
        for (std::size_t i = 1; i < way.count; ++i)
        {
            Point const a = way.points[i - 1];
            Point const b = way.points[i];
            float const piece = length(a, b);
            if (yards <= piece || i + 1 == way.count)
            {
                float const t = piece > 0.0f ? std::min(1.0f, yards / piece) : 0.0f;
                return Point{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
            }
            yards -= piece;
        }
        return way.points[way.count - 1];
    };
    for (float yards = std::max(WAY_AHEAD_YARDS, nearestAlong); yards < total; yards += WAY_POINT_STEP)
        points.push_back(at(yards));
    points.push_back(way.points[way.count - 1]);
    float best = std::numeric_limits<float>::max();
    for (Point const p : points)
    {
        if (TruthPieces(p, p, centre, later) < radius)
            continue;
        for (float t = 0.25f; t <= 200.0f; t += 0.25f)
        {
            Point const corner{bot.x + u.x * t, bot.y + u.y * t};
            float const hand = (p.x - corner.x) * (centre.y - corner.y) - (p.y - corner.y) * (centre.x - corner.x);
            if (TruthPieces(corner, p, centre, later) < radius || (turn > 0.0f) == (hand > 0.0f))
                continue;
            if (clearOfAll(bot, corner) && clearOfAll(corner, p))
                best = std::min(best, t + length(corner, p) - length(bot, p));
            break;
        }
    }
    if (best == std::numeric_limits<float>::max())
        return;
    bool const cheapest = chosen <= best * 1.25f + 1.5f;
    if (!cheapest && !tally.quiet)
        std::printf(
            "invariant 54: bot (%.1f, %.1f), creature (%.1f, %.1f) reach %.1f, priced %.1f yd to (%.1f, %.1f) "
            "by (%.1f, %.1f), the truth %.1f yd\n",
            bot.x, bot.y, centre.x, centre.y, radius, chosen, past.to.x, past.to.y, past.side.x, past.side.y, best);
    Check(54, cheapest, "a way past is priced to a point beyond the creature dearer than another");
}

// Invariant 41 (AT60, §3.13 rule 2): a creature the bot can take is gone round only along a way past: two pieces, from
// the bot to the side point and on to its point of the way beyond the creature (51), that the ground passes (the
// second from where the first ends), that stay outside every keep-out of the picture (the order's targets' dropped; a
// free creature's disc swept over the horizon) and that cost less time than the fight
template <typename PiecePasses>
void CheckPastWay(WalkIn const& in, Unit const& creature, WalkChoice const& c, float botZ, PiecePasses&& passes)
{
    if (!c.past.found || c.why != WalkWhy::Cheaper)
    {
        Check(41, false, "a creature the bot can take is gone round without a way past");
        return;
    }
    Point const bot{in.bot.x, in.bot.y};
    Point const side = c.past.side;
    Point const point = c.past.to;
    CheckPastEnd(in, creature, point);
    float z = botZ;
    bool const first = passes(bot, side, z);
    Check(41, first && passes(side, point, z), "a way past is refused by the ground");
    for (std::size_t u = 0; u < in.unitCount; ++u)
    {
        Unit const& unit = in.units[u];
        bool wanted = false;
        for (std::size_t i = 0; i < in.metCount; ++i)
            wanted = wanted || (in.met[i].wanted && in.met[i].unit.id == unit.id);
        Point centre;
        Point velocity;
        float radius = 0.0f;
        if (wanted || !TruthKeepOut(unit, in.bot.petYards, centre, radius, velocity))
            continue;
        Point const later{centre.x + velocity.x * ATTENTION_SECONDS, centre.y + velocity.y * ATTENTION_SECONDS};
        Check(41,
              TruthPieces(bot, side, centre, later) >= radius - WALK_EPS &&
                  TruthPieces(side, point, centre, later) >= radius - WALK_EPS,
              "a way past crosses a keep-out");
    }
    float const extra = (std::hypot(side.x - bot.x, side.y - bot.y) + std::hypot(point.x - side.x, point.y - side.y) -
                         std::hypot(point.x - bot.x, point.y - bot.y)) /
                        in.bot.speed;
    Check(41, extra < in.fightSeconds + 1e-3f, "a way past costs more time than the fight");
}

// Invariants 40, 41 and 44 for one look: a creature the bot can take, not the order's target and not in a fight with
// it, is gone round (along a way past) or attacked, never waited for, raised as danger or ordered again; one gone
// round already is not gone round again
template <typename PiecePasses>
void CheckPastLook(WalkIn const& in, WalkOut const& out, float botZ, PiecePasses&& passes)
{
    for (std::size_t i = 0; i < out.count && i < in.metCount; ++i)
    {
        Met const& m = in.met[i];
        WalkChoice const& c = out.each[i];
        if (m.judged != Judged::Take || m.wanted || TruthFights(m.unit))
            continue;
        Check(40, c.answer != WalkAnswer::Wait && c.answer != WalkAnswer::Danger && c.answer != WalkAnswer::Again,
              "a creature the bot can take is waited for, raises danger or has the walk order again");
        if (c.answer == WalkAnswer::Round)
            CheckPastWay(in, m.unit, c, botZ, passes);
        if (c.past.found)
            CheckPastCheapest(in, m.unit, c.past);
        if (m.wentRound)
            Check(44, c.answer != WalkAnswer::Round, "a creature gone round already is gone round again");
    }
}

// A straight piece on the walk worlds' ground
bool WalkPasses(WalkWorld const& w, Point from, Point to)
{
    float const length = std::hypot(to.x - from.x, to.y - from.y);
    if (length < WAY_PAST_PIECE_YARDS)
        return true;
    GroundAnswer const answer = GroundOf(w.ground, from, std::atan2(to.y - from.y, to.x - from.x), length);
    return answer.status == Ground::Floor && answer.reached + 0.02f >= length;
}

// Invariant 46 (AT60, §3.13 rule 1): a creature that fights someone else or runs home changes no answer: without the
// busy units every other creature gets the same answer and the walk's point stays; a busy one gets nothing of its own
// (its order's target is attacked when takeable, as any target)
void CheckBusy(WalkWorld const& w, WalkOut const& out)
{
    WalkWorld calm = w;
    calm.units.clear();
    calm.met.clear();
    for (std::size_t i = 0; i < w.met.size(); ++i)
        if (!TruthBusy(w.met[i].unit))
        {
            calm.units.push_back(w.units[i]);
            calm.met.push_back(w.met[i]);
        }
    for (std::size_t u = w.met.size(); u < w.units.size(); ++u)
        if (!TruthBusy(w.units[u]))
            calm.units.push_back(w.units[u]);
    WalkOut const without = ChooseOf(calm, InOf(calm));
    std::size_t j = 0;
    for (std::size_t i = 0; i < out.count && i < w.met.size(); ++i)
    {
        Met const& m = w.met[i];
        WalkChoice const& c = out.each[i];
        if (TruthBusy(m.unit))
        {
            WalkAnswer const own = m.wanted && m.judged == Judged::Take ? WalkAnswer::Attack : WalkAnswer::Nothing;
            Check(46, c.answer == own, "a creature that fights someone else or runs home gets an answer of its own");
            continue;
        }
        Check(46, j < without.count && without.each[j].answer == c.answer && without.each[j].why == c.why,
              "a creature that fights someone else or runs home changed another creature's answer");
        ++j;
    }
    Check(46, std::hypot(out.point.x - without.point.x, out.point.y - without.point.y) < 1e-4f,
          "a creature that fights someone else or runs home moved the walk's point");
}

// Invariants 23 to 25, 27 and 29 to 31 for one look
void CheckWalk(WalkWorld const& w, WalkIn const& in, WalkOut const& out)
{
    Way const& way = in.way;
    float const pet = in.bot.petYards;
    bool const ownEnd = way.fresh && !way.cut;
    Point const end = way.points[way.count - 1];
    Way const leg = TruthLeg(way);  // AT61b: a creature the bot can take is judged on the way on to the walk's end
    bool const legOwnEnd = leg.fresh && !leg.cut;
    Point const legEnd = leg.points[leg.count - 1];
    Point point;
    bool const sure = TruthWalkPoint(w, way, pet, point);
    float const over = TruthLength(way) - WAY_AHEAD_YARDS;
    bool const edge =
        over > -WALK_EPS && std::fabs(over - WAY_POINT_STEP * std::round(over / WAY_POINT_STEP)) < WALK_EPS;
    std::array<bool, DIRECTIONS> good{};
    bool anyGood = false;
    for (std::size_t c = 0; c < DIRECTIONS; ++c)
    {
        good[c] = TruthGood(w, in, c, point);
        anyGood = anyGood || good[c];
    }
    Check(28, out.count == in.metCount, "the choice has another count of creatures than it was given");
    CheckPastLook(in, out, 0.0f, [&w](Point from, Point to, float&) { return WalkPasses(w, from, to); });
    for (std::size_t i = 0; i < out.count && i < in.metCount; ++i)
    {
        Met const& m = in.met[i];
        WalkChoice const& c = out.each[i];
        Check(28, c.id == m.unit.id, "a choice names another creature than its place");
        bool const take = m.judged == Judged::Take;
        if (m.wanted)
        {
            Check(24, c.answer != WalkAnswer::Round, "the order's target is gone round");
            if (take)
                Check(24, c.answer == WalkAnswer::Attack, "the order's target, takeable, is not attacked");
        }
        if (!take)
            Check(25, c.answer != WalkAnswer::Attack, "a creature whose judgement is not a take is attacked");
        if (m.wanted || TruthFights(m.unit))
            continue;
        Point centre;
        Point velocity;
        float radius = 0.0f;
        bool const has = TruthKeepOut(m.unit, pet, centre, radius, velocity);
        float const off = has ? TruthFromWay(way, centre,
                                             Point{centre.x + velocity.x * ATTENTION_SECONDS,
                                                   centre.y + velocity.y * ATTENTION_SECONDS})
                              : std::numeric_limits<float>::max();
        bool const clearlyOff = off >= radius + WALK_EPS;
        bool const clearlyOn = has && off <= radius - WALK_EPS;
        if (clearlyOff)
            Check(23, c.answer == WalkAnswer::Nothing, "a creature off the way that does not approach gets an answer");
        if (clearlyOn)
            Check(23, c.answer != WalkAnswer::Nothing, "a creature on the way is left");
        if (c.answer == WalkAnswer::Wait)
        {
            Check(27, m.moves || m.judged == Judged::Unknown, "a creature that stays put is waited for");
            Check(26, !m.wait.on || in.nowMs - m.wait.sinceMs < WAY_WAIT_MS, "a wait runs past its net");
        }
        if (clearlyOn && m.judged == Judged::Leave && !m.moves && c.answer != WalkAnswer::Round &&
            c.answer != WalkAnswer::Again)
            Check(27, c.answer == WalkAnswer::Danger,
                  "a creature that stays put on the way with no way round raises no danger at once");
        if (c.answer == WalkAnswer::Round && sure && !take)
        {
            bool const moved = out.probe.move == Move::Go && out.probe.candidate < DIRECTIONS;
            Check(29, moved && good[out.probe.candidate],
                  "a go round whose probe move breaks a keep-out, does not close on the point or is refused by the "
                  "ground");
            Check(29, std::hypot(out.point.x - point.x, out.point.y - point.y) < 0.01f,
                  "the walk's point is not the first place from 25 yd on along the way outside the keep-outs, or "
                  "passes its end");
        }
        if (!anyGood && sure && !take)
            Check(30, c.answer != WalkAnswer::Round,
                  "a creature is gone round where no heading keeps every keep-out, closes on the point and passes "
                  "the ground");
        bool const covers = has && std::hypot(end.x - centre.x, end.y - centre.y) < radius - WALK_EPS;
        bool const legCovers = has && std::hypot(legEnd.x - centre.x, legEnd.y - centre.y) < radius - WALK_EPS;
        // Invariant 53 (AT61b): the end of a piece of the order's way is not the walk's end for a creature the bot
        // can take; the order's own end is
        if (take && covers && !legCovers && way.piece && ownEnd)
            Check(53, !c.destination, "the end of a piece of the order's way is taken for the walk's end");
        if (take && legOwnEnd && legCovers)
            Check(53, c.destination, "the walk's own end inside the keep-out of a creature the bot can take is not");
        if ((take ? legOwnEnd && legCovers : ownEnd && covers))
            Check(31, c.answer != WalkAnswer::Round && c.answer != WalkAnswer::Nothing && c.answer != WalkAnswer::Again,
                  "the walk's own end inside a creature's keep-out is gone round or left");
        if (!ownEnd && clearlyOn && out.gains && !take)
            Check(31, c.answer == WalkAnswer::Round,
                  "the end of a way that is not fresh decides while the probe gains ground");
        // AS18c: the point at the way's end (no place from 25 yd on outside every keep-out), whatever the length
        if (c.answer == WalkAnswer::Again)
            Check(31, !ownEnd && (!sure || edge || std::hypot(point.x - end.x, point.y - end.y) < 1e-3f),
                  "the walk orders again on a fresh way, or with its point short of the way's end");
    }
}

bool SameWalk(WalkOut const& a, WalkOut const& b)
{
    if (a.count != b.count || a.answer != b.answer || a.lead != b.lead || a.probed != b.probed || a.gains != b.gains ||
        a.probe.move != b.probe.move || a.probe.candidate != b.probe.candidate)
        return false;
    for (std::size_t i = 0; i < a.count; ++i)
        if (a.each[i].id != b.each[i].id || a.each[i].answer != b.each[i].answer || a.each[i].why != b.each[i].why ||
            a.each[i].onWay != b.each[i].onWay || a.each[i].destination != b.each[i].destination)
            return false;
    return true;
}

// Invariant 28: the same inputs give the same answers; the creatures' order and the time alone change none
void CheckWalkPure(WalkWorld const& w, WalkOut const& out)
{
    Check(28, SameWalk(out, ChooseOf(w, InOf(w))), "the same inputs gave other answers");
    WalkWorld turned = w;
    std::reverse(turned.met.begin(), turned.met.end());
    WalkOut const back = ChooseOf(turned, InOf(turned));
    bool same = back.answer == out.answer && back.lead == out.lead && back.count == out.count;
    for (std::size_t i = 0; i < out.count && same; ++i)
    {
        WalkChoice const& a = out.each[i];
        WalkChoice const& b = back.each[out.count - 1 - i];
        same = a.id == b.id && a.answer == b.answer && a.why == b.why;
    }
    Check(28, same, "the creatures' order changed an answer");
    bool clocks = false;
    for (Met const& m : w.met)
        clocks = clocks || m.wait.on;
    if (clocks)
        return;
    WalkWorld later = w;
    later.nowMs += 7000;
    Check(28, SameWalk(out, ChooseOf(later, InOf(later))), "the time alone changed an answer");
}

// Invariant 26: with the facts held, every wait ends within its net and a look, and it ends in danger
void CheckWaitEnds(WalkWorld w)
{
    std::vector<WalkAnswer> last(w.met.size(), WalkAnswer::Nothing);
    int const looks = static_cast<int>(WAY_WAIT_MS / WALK_LOOK_MS) + 2;
    for (int look = 0; look <= looks; ++look)
    {
        WalkOut const out = ChooseOf(w, InOf(w));
        bool waits = false;
        for (std::size_t i = 0; i < w.met.size(); ++i)
        {
            WalkAnswer const now = out.each[i].answer;
            if (last[i] == WalkAnswer::Wait && now != WalkAnswer::Wait)
                Check(26, now == WalkAnswer::Danger && out.each[i].why == WalkWhy::WaitedOut,
                      "a wait ended with the facts held other than in the danger of its net");
            waits = waits || now == WalkAnswer::Wait;
            last[i] = now;
            w.met[i].wait = NextWait(w.met[i].wait, now, w.nowMs);
        }
        if (!waits)
            return;
        w.nowMs += WALK_LOOK_MS;
    }
    Check(26, false, "a wait outlasted its net");
}

// Invariant 32: over the rest of a kept way from where the bot stands, the walk source withdraws when no creature with
// attention touches it and runs dry when its point sits at the rest's end and that end lies in a keep-out or where the
// bot stands (AS.49)
void CheckSource(WalkWorld const& w, Way const& kept, Point at)
{
    float const pet = w.ground.bot.petYards;
    Way const rest = Rest(kept, at);
    Point const keptEnd = kept.points[kept.count - 1];
    Point const end = rest.points[rest.count - 1];
    Check(32,
          std::hypot(rest.points[0].x - at.x, rest.points[0].y - at.y) < 1e-4f &&
              std::hypot(end.x - keptEnd.x, end.y - keptEnd.y) < 1e-4f,
          "the rest does not run from the bot to the kept way's end");
    bool allOff = true;
    bool anyOn = false;
    for (Met const& m : w.met)
    {
        Point centre;
        Point velocity;
        float radius = 0.0f;
        if (m.wanted || !TruthKeepOut(m.unit, pet, centre, radius, velocity))
            continue;
        float const off = TruthFromWay(
            rest, centre, Point{centre.x + velocity.x * ATTENTION_SECONDS, centre.y + velocity.y * ATTENTION_SECONDS});
        allOff = allOff && off >= radius + WALK_EPS;
        anyOn = anyOn || off <= radius - WALK_EPS;
    }
    bool const withdraws = Withdraws(rest, w.met.data(), w.met.size(), pet);
    if (allOff)
        Check(32, withdraws, "the walk source stays while no creature with attention touches the rest of its way");
    if (anyOn)
        Check(32, !withdraws, "the walk source withdraws while a creature with attention is on the rest of its way");
    bool inside = false;
    bool outside = true;
    for (Unit const& u : w.units)
    {
        Point centre;
        Point velocity;
        float radius = 0.0f;
        if (TruthWanted(w, u.id) || !TruthKeepOut(u, pet, centre, radius, velocity))
            continue;
        float const d = std::hypot(end.x - centre.x, end.y - centre.y);
        inside = inside || d < radius - WALK_EPS;
        outside = outside && d > radius + WALK_EPS;
    }
    // the walk's point at the rest's end (AS18c): the rest no longer than 25 yd, or no place from there on outside
    // every keep-out; a rest whose length lies within float noise of a sample place is left out
    float const over = TruthLength(rest) - WAY_AHEAD_YARDS;
    bool const edge =
        over > -WALK_EPS && std::fabs(over - WAY_POINT_STEP * std::round(over / WAY_POINT_STEP)) < WALK_EPS;
    Point point;
    if (edge || !TruthWalkPoint(w, rest, pet, point))
        return;
    bool const atEnd = std::hypot(point.x - end.x, point.y - end.y) < 1e-3f;
    float const fromBot = std::hypot(end.x - at.x, end.y - at.y);
    bool const dry = RunsDry(rest, w.units.data(), w.units.size(), w.met.data(), w.met.size(), pet);
    if (!atEnd)
        Check(32, !dry, "the walk source runs dry with its point short of the rest's end");
    else if (inside || fromBot < WAY_POINT_YARDS - WALK_EPS)
        Check(32, dry, "the walk source does not run dry at an end inside a keep-out or where the bot stands");
    else if (outside && fromBot > WAY_POINT_YARDS + WALK_EPS)
        Check(32, !dry, "the walk source runs dry at an open end the bot has not reached");
}

void PrintWalk(char const* name, WalkIn const& in, WalkOut const& out)
{
    std::printf("walk case \"%s\": way %.1f yd, %s; point (%.1f, %.1f)", name, TruthLength(in.way),
                in.way.fresh && !in.way.cut ? "fresh (its end the walk's own)" : "not fresh (its end only the order's)",
                out.point.x, out.point.y);
    if (out.probed && out.gains)
        std::printf("; probe: go %d deg, gains ground\n", static_cast<int>(out.probe.candidate) * 15);
    else if (out.probed)
        std::printf("; probe: no heading gains ground\n");
    else
        std::printf("; no probe\n");
    for (std::size_t i = 0; i < out.count; ++i)
    {
        Met const& m = in.met[i];
        std::printf("  creature %llu at (%.1f, %.1f) reach %.1f, %s, %s%s: %s (%s)\n",
                    static_cast<unsigned long long>(m.unit.id), m.unit.x, m.unit.y, m.unit.aggroReach,
                    JUDGED_WORDS[static_cast<std::size_t>(m.judged)], m.moves ? "moves" : "stays put",
                    m.wanted ? ", wanted" : "", WordOf(out.each[i].answer), WordOf(out.each[i].why));
    }
    std::printf("  the bot: %s (creature %llu)\n", WordOf(out.answer), static_cast<unsigned long long>(out.lead));
}

// One look with its checks, printed under a name in the run that is not a mutant's
WalkOut LookWalk(char const* name, WalkWorld const& w)
{
    WalkIn const in = InOf(w);
    WalkOut const out = ChooseOf(w, in);
    CheckWalk(w, in, out);
    if (name && !tally.quiet)
        PrintWalk(name, in, out);
    return out;
}

// A bot at the origin running at 7 yd/s along a path, between walls 2 x halfWidth apart along the x axis when given
WalkWorld HandWalk(Point to, bool fresh, float halfWidth)
{
    WalkWorld w(1);
    w.ground.bot.speed = 7.0f;
    w.path.push_back(to);
    w.fresh = fresh;
    if (halfWidth > 0.0f)
    {
        w.ground.walls.push_back(Wall{{-10.0f, halfWidth}, {100.0f, halfWidth}});
        w.ground.walls.push_back(Wall{{-10.0f, -halfWidth}, {100.0f, -halfWidth}});
    }
    return w;
}

void AddMet(WalkWorld& w, std::uint64_t id, Point at, float reach, Judged judged, bool moves)
{
    Unit const unit = WatchUnit(id, at, reach);
    w.units.insert(w.units.begin() + static_cast<std::ptrdiff_t>(w.met.size()), unit);
    Met met;
    met.unit = unit;
    met.judged = judged;
    met.moves = moves;
    w.met.push_back(met);
}

void Moving(WalkWorld& w, std::size_t i, float angle, float speed)
{
    for (Unit* unit : {&w.units[i], &w.met[i].unit})
    {
        unit->moving = true;
        unit->moveAngle = angle;
        unit->allowedSpeed = speed;
    }
}

// Invariant 31 and the harness's road past a camp: a trip's way that is not fresh ends inside the camp beside the road;
// the bot goes round by the road. The same way fresh: its end is the walk's own and guarded
void CaseWalkCamp()
{
    currentCase = "walk-end";
    for (int fresh = 0; fresh < 2; ++fresh)
    {
        // AS18c: the bot 60 yd short of the end, so that the walk's point (25 yd on) lies before the camp; from 30 yd
        // short every place past 25 yd lay in the camp's keep-outs, a way that runs dry (ordered again)
        WalkWorld w = HandWalk({60.0f, 0.0f}, fresh != 0, 0.0f);
        AddMet(w, 1, {45.0f, 9.0f}, 10.0f, Judged::Leave, false);
        AddMet(w, 2, {60.0f, 6.0f}, 10.0f, Judged::Leave, false);
        AddMet(w, 3, {55.0f, 25.0f}, 10.0f, Judged::Leave, false);
        WalkOut const out = LookWalk(fresh ? "road past a camp, the way fresh" : "road past a camp, a trip's way", w);
        Check(0, out.each[0].answer == WalkAnswer::Round, "walk-end: the creature by the road is not gone round");
        Check(0, out.each[1].answer == (fresh ? WalkAnswer::Danger : WalkAnswer::Round),
              "walk-end: the creature at the way's end is not gone round on a stale way, or is on a fresh one");
        Check(0, out.each[2].answer == WalkAnswer::Nothing, "walk-end: the creature off the road gets an answer");
    }
}

// Invariant 30 and the harness's corridor: a way 2 yd wide between walls and a creature standing in it; no heading
// keeps its keep-out, closes on the point and passes the ground. Takeable: attacked; not, standing: danger; wandering:
// a wait
void CaseWalkCorridor()
{
    currentCase = "walk-corridor";
    struct Row
    {
        Judged judged;
        bool moves;
        WalkAnswer answer;
        char const* name;
    };
    std::array<Row, 3> const rows{{{Judged::Take, false, WalkAnswer::Attack, "corridor, the creature takeable"},
                                   {Judged::Leave, false, WalkAnswer::Danger, "corridor, not takeable, stays put"},
                                   {Judged::Leave, true, WalkAnswer::Wait, "corridor, not takeable, wanders"}}};
    for (Row const& row : rows)
    {
        WalkWorld w = HandWalk({60.0f, 0.0f}, false, 1.0f);
        AddMet(w, 1, {20.0f, 0.0f}, 8.5f, row.judged, row.moves);  // the walk's point on no keep-out's edge
        Check(0, LookWalk(row.name, w).each[0].answer == row.answer, "walk-corridor: another answer than the table's");
    }
}

// Invariants 29 and 26 and the harness's wanderer across the road: on open ground it is gone round; between walls the
// bot waits on its own clock, and 30 s after the first wait the net raises danger
void CaseWalkWanderer()
{
    currentCase = "walk-round";
    WalkWorld open = HandWalk({80.0f, 0.0f}, false, 0.0f);
    AddMet(open, 1, {20.0f, -14.0f}, 6.0f, Judged::Leave, true);
    Moving(open, 0, TWO_PI / 4.0f, 2.5f);
    Check(0, LookWalk("a wanderer across the road", open).each[0].answer == WalkAnswer::Round,
          "walk-round: the wanderer crossing the road on open ground is not gone round");
    currentCase = "walk-wait";
    WalkWorld narrow = HandWalk({80.0f, 0.0f}, false, 1.0f);
    AddMet(narrow, 1, {20.0f, -14.0f}, 6.0f, Judged::Leave, true);
    Moving(narrow, 0, TWO_PI / 4.0f, 2.5f);
    CheckWaitEnds(narrow);
    WalkOut const first = LookWalk("a wanderer across the road, between walls", narrow);
    Check(0, first.each[0].answer == WalkAnswer::Wait, "walk-wait: the bot does not wait for the wanderer");
    narrow.met[0].wait = NextWait(narrow.met[0].wait, first.each[0].answer, narrow.nowMs);
    Check(26, narrow.met[0].wait.on && narrow.met[0].wait.sinceMs == narrow.nowMs,
          "the walk's wait clock does not start at the first wait");
    narrow.nowMs += WAY_WAIT_MS - WATCH_MS;
    Check(26, LookWalk(nullptr, narrow).each[0].answer == WalkAnswer::Wait, "the walk's wait ends before its net");
    narrow.nowMs += WATCH_MS;
    WalkOut const late = LookWalk("the same wanderer 30 s after the first wait", narrow);
    Check(26, late.each[0].answer == WalkAnswer::Danger && late.each[0].why == WalkWhy::WaitedOut,
          "the walk's wait does not end in danger at its net");
    Check(26,
          !NextWait(WayWait{true, 5}, WalkAnswer::Round, 9).on &&
              NextWait(WayWait{true, 5}, WalkAnswer::Danger, 9).sinceMs == 5,
          "the walk's wait clock outlives a look that does not wait, or restarts at its danger");
}

// Invariant 25 and the harness's guarded chest: a fresh way to a chest inside its guard's keep-out. Takeable: the guard
// is attacked; not, standing: danger; an unknown judgement is never attacked and is waited for
void CaseWalkChest()
{
    currentCase = "walk-take";
    struct Row
    {
        Judged judged;
        WalkAnswer answer;
        char const* name;
    };
    std::array<Row, 3> const rows{
        {{Judged::Take, WalkAnswer::Attack, "guarded chest, the guard takeable"},
         {Judged::Leave, WalkAnswer::Danger, "guarded chest, the guard not takeable"},
         {Judged::Unknown, WalkAnswer::Wait, "guarded chest, the guard's judgement unknown"}}};
    for (Row const& row : rows)
    {
        WalkWorld w = HandWalk({20.0f, 0.0f}, true, 0.0f);
        AddMet(w, 1, {24.0f, 3.0f}, 8.0f, row.judged, false);
        WalkOut const out = LookWalk(row.name, w);
        Check(0, out.each[0].answer == row.answer && out.each[0].destination,
              "walk-take: the guard of the walk's own end gets another answer than the table's");
    }
}

// Invariant 23 and the harness's creature far below the bot: its 5 yd reach 9 yd off the road leaves it out; on the
// road it is gone round
void CaseWalkFarBelow()
{
    currentCase = "walk-off";
    WalkWorld w = HandWalk({80.0f, 0.0f}, false, 0.0f);
    AddMet(w, 1, {25.0f, 9.0f}, 5.0f, Judged::Take, false);
    AddMet(w, 2, {25.0f, 1.0f}, 5.0f, Judged::Take, false);
    WalkOut const out = LookWalk("creatures far below the bot, beside and on the road", w);
    Check(0, out.each[0].answer == WalkAnswer::Nothing && out.each[0].why == WalkWhy::OffWay,
          "walk-off: the low creature beside the road gets an answer");
    Check(0, out.each[1].answer == WalkAnswer::Round, "walk-off: the low creature on the road is not gone round");
}

// Invariant 24: the order's target on the road is attacked when takeable, left to the executor when not, and the walk's
// entries drop its keep-out
void CaseWalkTarget()
{
    currentCase = "walk-target";
    for (int take = 0; take < 2; ++take)
    {
        WalkWorld w = HandWalk({60.0f, 0.0f}, false, 0.0f);
        AddMet(w, 1, {20.0f, 1.0f}, 8.0f, take ? Judged::Take : Judged::Leave, false);
        w.met[0].wanted = true;
        WalkOut const out = LookWalk(nullptr, w);
        Check(0, out.each[0].answer == (take ? WalkAnswer::Attack : WalkAnswer::Nothing),
              "walk-target: the order's target gets another answer than the executor's");
        std::array<Entry, LIST_MAX> entries{};
        std::size_t const count =
            WalkEntries({25.0f, 0.0f}, w.met.data(), w.met.size(), RankOf(Rank::Walk), entries.data(), entries.size());
        bool dropped = false;
        for (std::size_t e = 1; e < count; ++e)
            dropped = dropped || (entries[e].kind == Kind::DefaultDrop && entries[e].anchor == Anchor::Unit &&
                                  entries[e].unitId == 1);
        Check(24, count >= 1 && entries[0].kind == Kind::Within && dropped,
              "the walk's entries keep the default keep-out of the order's target");
    }
}

// Invariant 27: between walls, a creature known to stay put raises danger at once; one that wanders, or whose
// judgement is unknown, is waited for
void CaseWalkStayer()
{
    currentCase = "walk-stayer";
    struct Row
    {
        Judged judged;
        bool moves;
        WalkAnswer answer;
    };
    std::array<Row, 3> const rows{{{Judged::Leave, false, WalkAnswer::Danger},
                                   {Judged::Leave, true, WalkAnswer::Wait},
                                   {Judged::Unknown, false, WalkAnswer::Wait}}};
    for (Row const& row : rows)
    {
        WalkWorld w = HandWalk({60.0f, 0.0f}, false, 1.0f);
        AddMet(w, 1, {20.0f, 0.0f}, 8.5f, row.judged, row.moves);  // the walk's point on no keep-out's edge
        Check(0, LookWalk(nullptr, w).each[0].answer == row.answer,
              "walk-stayer: a creature that stays put is waited for, or one that moves is not");
    }
}

// Invariant 28 between walls: a wanderer, a takeable creature and an unknown one, with a wait running and without
void CaseWalkPure()
{
    currentCase = "walk-pure";
    for (int clock = 0; clock < 2; ++clock)
    {
        WalkWorld w = HandWalk({60.0f, 0.0f}, false, 1.0f);
        AddMet(w, 1, {20.0f, -14.0f}, 6.0f, Judged::Leave, true);
        AddMet(w, 2, {45.0f, 9.0f}, 10.0f, Judged::Take, false);
        AddMet(w, 3, {30.0f, 4.0f}, 6.0f, Judged::Unknown, false);
        Moving(w, 0, TWO_PI / 4.0f, 2.5f);
        if (clock)
            w.met[0].wait = WayWait{true, w.nowMs - 12000};
        CheckWalkPure(w, LookWalk(nullptr, w));
    }
}

// Invariant 32: the way's cut and freshness, the rest from a bot off its way, the withdraw and the run-dry end, and the
// walk ordering again on a stale way that runs dry in a keep-out (the same way fresh: the walk's own end, guarded)
// AS18c: the walk's holds. Every hold ends: a fight ends it at once, a wait's hold at its bound past the wait's own net
// (which raises danger first), a danger's hold at BLOCKED_HOLD_MS; a wait asks the choice again at the executor's look
// pace and not between; a danger's hold never looks
void CaseWalkHold()
{
    currentCase = "walk-hold";
    Check(26,
          KeepHold(WalkHold::Wait, true, 0, SteeringRules::WALK_LOOK_MS) == HoldKeep::Fight &&
              KeepHold(WalkHold::Blocked, true, 0, 0) == HoldKeep::Fight,
          "a fight ends every hold");
    Check(26,
          KeepHold(WalkHold::Wait, false, 500, 500) == HoldKeep::Renew &&
              KeepHold(WalkHold::Wait, false, SteeringRules::WALK_LOOK_MS, SteeringRules::WALK_LOOK_MS) ==
                  HoldKeep::Look &&
              KeepHold(WalkHold::Wait, false, WAY_WAIT_MS, SteeringRules::WALK_LOOK_MS - 1) == HoldKeep::Renew,
          "a wait looks again at the look pace, and renews between");
    Check(26, WAIT_HOLD_MS > WAY_WAIT_MS && KeepHold(WalkHold::Wait, false, WAIT_HOLD_MS, 0) == HoldKeep::Net,
          "a wait's hold ends past the wait's own net");
    Check(26,
          KeepHold(WalkHold::Blocked, false, BLOCKED_HOLD_MS - 1, SteeringRules::WALK_LOOK_MS * 4) == HoldKeep::Renew &&
              KeepHold(WalkHold::Blocked, false, BLOCKED_HOLD_MS, 0) == HoldKeep::Net,
          "a danger's hold never looks and ends at its bound");
    bool ends = true;
    for (std::uint32_t held = 0; held <= WAIT_HOLD_MS + 1000; held += 250)
        for (WalkHold const hold : {WalkHold::Wait, WalkHold::Blocked})
        {
            HoldKeep const keep = KeepHold(hold, false, held, held % (SteeringRules::WALK_LOOK_MS + 500));
            bool const due = held >= (hold == WalkHold::Wait ? WAIT_HOLD_MS : BLOCKED_HOLD_MS);
            ends = ends && (keep == HoldKeep::Net) == due;
        }
    Check(26, ends, "every hold ends at its bound and not before");
}

void CaseWalkSource()
{
    currentCase = "walk-source";
    std::array<Point, 2> const bend{{{50.0f, 0.0f}, {50.0f, 60.0f}}};
    Way const cut = WayOf({0.0f, 0.0f}, bend.data(), bend.size(), true);
    Check(32, cut.cut && cut.count == 3 && std::hypot(cut.points[2].x - 50.0f, cut.points[2].y - 40.0f) < 0.01f,
          "a way of 110 yd is not cut at 90 yd");
    Way const whole = WayOf({0.0f, 0.0f}, bend.data(), 1, true);
    Check(32, !whole.cut && whole.count == 2, "a way of 50 yd is cut");
    Check(32, SplineFresh(WATCH_MS + 100) && SplineFresh(FRESH_WAY_MS) && !SplineFresh(FRESH_WAY_MS + 1),
          "a reorder read at the next watch step is not fresh, or a way is fresh past two intervals");
    Check(31, !EndIsFinal(cut) && EndIsFinal(whole),
          "a cut way's end is the walk's own, or a fresh whole one's is not");

    WalkWorld w = HandWalk({60.0f, 0.0f}, false, 0.0f);
    Way const kept = InOf(w).way;
    Check(32, std::fabs(TruthLength(Rest(kept, {20.0f, 4.0f})) - 44.0f) < 0.01f,
          "the rest from 4 yd off the way at 20 yd is not 44 yd long");
    AddMet(w, 1, {40.0f, 20.0f}, 5.0f, Judged::Leave, false);
    CheckSource(w, kept, {20.0f, 4.0f});
    Check(0, Withdraws(Rest(kept, {20.0f, 4.0f}), w.met.data(), w.met.size(), 0.0f),
          "walk-source: the source stays for a creature off its way");
    AddMet(w, 2, {40.0f, 5.0f}, 5.0f, Judged::Leave, false);
    CheckSource(w, kept, {20.0f, 4.0f});

    struct Dry
    {
        Point to;
        bool guard;
        bool dry;
    };
    std::array<Dry, 4> const dries{{{{20.0f, 0.0f}, true, true},
                                    {{20.0f, 0.0f}, false, false},
                                    {{2.0f, 0.0f}, false, true},
                                    {{40.0f, 0.0f}, true, false}}};
    for (Dry const& row : dries)
    {
        WalkWorld d = HandWalk(row.to, false, 0.0f);
        if (row.guard)
            AddMet(d, 1, {row.to.x + 2.0f, 2.0f}, 5.0f, Judged::Leave, false);
        Way const way = InOf(d).way;
        CheckSource(d, way, {0.0f, 0.0f});
        Check(0, RunsDry(way, d.units.data(), d.units.size(), d.met.data(), d.met.size(), 0.0f) == row.dry,
              "walk-source: the run-dry end is not where its point sits at a guarded end or where the bot stands");
    }

    for (int fresh = 0; fresh < 2; ++fresh)
    {
        WalkWorld g = HandWalk({10.0f, 0.0f}, fresh != 0, 0.0f);
        AddMet(g, 1, {12.0f, 0.0f}, 6.0f, Judged::Leave, false);
        WalkOut const out = LookWalk(fresh ? nullptr : "a stale way of 10 yd ending in a keep-out", g);
        Check(0, out.each[0].answer == (fresh ? WalkAnswer::Danger : WalkAnswer::Again),
              "walk-source: a stale way running dry in a keep-out is not ordered again, or a fresh one is");
    }
    // AS18c, lab10's guarded chest: a stale way of 40 yd (longer than the point ahead) whose end lies 3 yd from a
    // creature of reach 30; every place from 25 yd on lies in its keep-out, so the way runs dry and is ordered again
    // (its fresh twin is the destination: no way round)
    for (int fresh = 0; fresh < 2; ++fresh)
    {
        WalkWorld g = HandWalk({40.0f, 0.0f}, fresh != 0, 0.0f);
        AddMet(g, 1, {43.0f, 0.0f}, 30.0f, Judged::Leave, false);
        Way const way = InOf(g).way;
        CheckSource(g, way, {0.0f, 0.0f});
        Check(32, RunsDry(way, g.units.data(), g.units.size(), g.met.data(), g.met.size(), 0.0f),
              "walk-source: a way of 40 yd whose every place past 25 yd lies in a keep-out does not run dry");
        WalkOut const out = LookWalk(fresh ? nullptr : "a stale way of 40 yd ending in a reach of 30 yd", g);
        Check(0, out.each[0].answer == (fresh ? WalkAnswer::Danger : WalkAnswer::Again),
              "walk-source: a stale way of 40 yd ending in a wide keep-out is not ordered again, or a fresh one is");
    }

    // AS18b: the source at a step (KeepWalk): a fight ends the detour first, then the way clear, the rest run dry, its
    // net; else its entry moves on. Holds names the source that has entries
    Way const rest = Rest(kept, {20.0f, 4.0f});
    auto const keep = [&](std::vector<Met> const& met, bool fight, std::uint32_t steeredMs)
    { return KeepWalk(rest, w.units.data(), w.units.size(), met.data(), met.size(), 0.0f, fight, steeredMs); };
    std::vector<Met> const offOnly(w.met.begin(), w.met.begin() + 1);
    Check(0, keep(w.met, true, 0) == WalkKeep::Fight, "walk-source: a fight does not end the detour first");
    Check(0, keep(w.met, false, 0) == WalkKeep::Renew, "walk-source: a creature on the rest does not keep the detour");
    Check(0, keep(w.met, false, WALK_NET_MS) == WalkKeep::Net, "walk-source: the detour's net does not end it");
    Check(0, keep(offOnly, false, WALK_NET_MS) == WalkKeep::Clear, "walk-source: a clear way does not end the detour");
    WalkWorld guarded = HandWalk({20.0f, 0.0f}, false, 0.0f);
    AddMet(guarded, 1, {22.0f, 2.0f}, 5.0f, Judged::Leave, false);
    Way const dryWay = InOf(guarded).way;
    Check(0,
          KeepWalk(dryWay, guarded.units.data(), guarded.units.size(), guarded.met.data(), guarded.met.size(), 0.0f,
                   false, 0) == WalkKeep::Dry,
          "walk-source: a rest that runs dry in a keep-out does not end the detour");
    // AS18b, lab10's pet case: a keep-out wider than 25 yd on the way; the point 25 yd on lies inside it, where the
    // bot stood at the keep-out's edge; the walk's point moves on to the first place past it
    WalkWorld wide = HandWalk({60.0f, 0.0f}, false, 0.0f);
    AddMet(wide, 1, {30.0f, 0.0f}, 25.5f, Judged::Leave, false);
    Way const wideWay = InOf(wide).way;
    Point const widePoint =
        WalkPoint(wideWay, wide.units.data(), wide.units.size(), wide.met.data(), wide.met.size(), 0.0f);
    Check(29,
          InKeepOut(Ahead(wideWay, WAY_AHEAD_YARDS), wide.units.data(), wide.units.size(), wide.met.data(),
                    wide.met.size(), 0.0f) &&
              std::hypot(widePoint.x - 59.0f, widePoint.y) < 0.01f,
          "walk-source: the walk's point stays inside a keep-out wider than 25 yd");
    WalkOut const wideOut = LookWalk("a keep-out wider than the point ahead", wide);
    Check(29, std::hypot(wideOut.point.x - 59.0f, wideOut.point.y) < 0.01f,
          "walk-source: the choice's point stays inside a keep-out wider than 25 yd");

    // AS18b, the flap on lab10: a creature 35 yd off with a reach of 18 yd has attention only while the bot walks
    // towards it; the layer's move round turns the bot's heading, so the withdraw reads the bot walking its rest
    // (AS18c: the kept way runs on past the keep-out, so the rest does not run dry with its point at an end inside it)
    {
        Way const along = Rest(InOf(HandWalk({100.0f, 0.0f}, false, 0.0f)).way, {20.0f, 4.0f});
        std::array<Unit, 1> const far{WatchUnit(7, {55.0f, 0.0f}, 18.0f)};
        Watcher side;
        side.x = 20.0f;
        side.y = 4.0f;
        side.velocity = {0.0f, 7.0f};
        AttentionList const lost = Attend(side, far.data(), far.size());
        AttentionList const walking = Attend(AlongWay(side, along, 7.0f), far.data(), far.size());
        Check(0, lost.count == 0 && walking.count == 1,
              "walk-source: the withdraw's attention follows the move round, not the bot walking its rest");
        Met farMet;
        farMet.unit = far[0];
        Check(0, KeepWalk(along, far.data(), far.size(), &farMet, 1, 0.0f, false, 0) == WalkKeep::Renew,
              "walk-source: a creature on the rest with attention by the rest does not keep the detour");
    }

    List list;
    Entry entry;
    entry.anchor = Anchor::Point;
    entry.kind = Kind::Within;
    entry.range = WAY_POINT_YARDS;
    Replace(list, 2, &entry, 1, 0, 1000);
    Check(0, Holds(list, 2) && !Holds(list, 1), "walk-source: Holds does not name the source with entries alone");
}

// A walk world from its seed: a path of 1 to 10 legs from the bot, fresh or not; a corridor along its first leg, loose
// walls or open ground; 1 to 6 creatures with attention near the way, at its end or by the bot, of every state,
// standing or moving, wanted or not, with each judgement, moving or staying, some with a wait running; up to 8 other
// units
void MakeWalkWorld(WalkWorld& w)
{
    Generator& g = w.ground.rng;
    Bot& bot = w.ground.bot;
    bot.x = g.Range(-50.0f, 50.0f);
    bot.y = g.Range(-50.0f, 50.0f);
    constexpr std::array<float, 3> SPEEDS{2.5f, 7.0f, 14.0f};
    bot.speed = SPEEDS[static_cast<std::size_t>(g.Int(0, 2))];
    float heading = g.Range(0.0f, TWO_PI);
    bot.facing = heading;
    bot.petYards = g.Chance(0.3f) ? g.Range(2.0f, 6.0f) : 0.0f;
    Point const start{bot.x, bot.y};
    Point const dir{std::cos(heading), std::sin(heading)};
    Point const normal{-dir.y, dir.x};
    Point at = start;
    int const legs = g.Int(1, 10);
    for (int i = 0; i < legs; ++i)
    {
        if (i)
            heading += g.Range(-1.0f, 1.0f);
        at = Add(at, Scale(Point{std::cos(heading), std::sin(heading)}, g.Range(2.0f, 25.0f)));
        w.path.push_back(at);
    }
    w.fresh = g.Chance(0.5f);
    int const kind = g.Int(0, 9);
    if (kind < 4)
    {
        float const half = g.Range(1.0f, 4.0f);
        for (float side : {-1.0f, 1.0f})
        {
            Point const base = Add(start, Scale(normal, half * side));
            w.ground.walls.push_back(Wall{Add(base, Scale(dir, -10.0f)), Add(base, Scale(dir, 40.0f))});
        }
    }
    else if (kind < 6)
    {
        int const walls = g.Int(1, 3);
        for (int i = 0; i < walls; ++i)
        {
            // the sideways draw first, as MSVC evaluates the two arguments: FREE_ANSWERS_FINGERPRINT holds everywhere
            float const aside = g.Range(-8.0f, 8.0f);
            float const ahead = g.Range(3.0f, 20.0f);
            Point const centre = Add(Add(start, Scale(dir, ahead)), Scale(normal, aside));
            float const angle = g.Range(0.0f, TWO_PI);
            Point const half = Scale(Point{std::cos(angle), std::sin(angle)}, g.Range(2.0f, 8.0f));
            w.ground.walls.push_back(Wall{Sub(centre, half), Add(centre, half)});
        }
    }
    int const metCount = g.Int(1, 6);
    for (int i = 0; i < metCount; ++i)
    {
        Point base = start;
        float const where = g.Range(0.0f, 1.0f);
        if (where < 0.25f)
            base = w.path.back();
        else if (where >= 0.35f)
        {
            std::size_t const leg = static_cast<std::size_t>(g.Int(0, static_cast<int>(w.path.size()) - 1));
            Point const from = leg ? w.path[leg - 1] : start;
            base = Add(from, Scale(Sub(w.path[leg], from), g.Range(0.0f, 1.0f)));
        }
        float const angle = g.Range(0.0f, TWO_PI);
        Point const place = Add(base, Scale(Point{std::cos(angle), std::sin(angle)}, g.Range(0.0f, 30.0f)));
        Unit unit = WatchUnit(100 + static_cast<std::uint64_t>(i), place, g.Range(4.0f, 25.0f));
        unit.state = g.Chance(0.85f) ? UnitState::Free : static_cast<UnitState>(g.Int(0, 3));
        unit.targetsBot = g.Chance(0.05f);
        unit.moving = g.Chance(0.3f);
        unit.moveAngle = g.Range(0.0f, TWO_PI);
        unit.allowedSpeed = g.Range(1.0f, 7.0f);
        unit.homeX = unit.x + g.Range(-15.0f, 15.0f);
        unit.homeY = unit.y + g.Range(-15.0f, 15.0f);
        Met met;
        met.unit = unit;
        met.wanted = g.Chance(0.15f);
        met.judged = static_cast<Judged>(g.Int(0, 2));
        met.moves = g.Chance(0.5f);
        if (g.Chance(0.3f))
            met.wait = WayWait{true, w.nowMs - static_cast<std::uint32_t>(g.Int(0, 40000))};
        w.units.push_back(unit);
        w.met.push_back(met);
    }
    int const others = g.Int(0, 8);
    for (int i = 0; i < others; ++i)
    {
        float const angle = g.Range(0.0f, TWO_PI);
        Point const place = Add(start, Scale(Point{std::cos(angle), std::sin(angle)}, g.Range(0.0f, 50.0f)));
        Unit unit = WatchUnit(200 + static_cast<std::uint64_t>(i), place, g.Chance(0.2f) ? 0.0f : g.Range(3.0f, 25.0f));
        unit.side = g.Chance(0.15f) ? Side::Ally : Side::Enemy;
        unit.state = static_cast<UnitState>(g.Int(0, 3));
        unit.moving = g.Chance(0.3f);
        unit.moveAngle = g.Range(0.0f, TWO_PI);
        unit.allowedSpeed = g.Range(1.0f, 7.0f);
        unit.homeX = unit.x + g.Range(-15.0f, 15.0f);
        unit.homeY = unit.y + g.Range(-15.0f, 15.0f);
        w.units.push_back(unit);
    }
}

// Invariants 23 to 32 over generated walk worlds; in the recorded run the answers counted and the time per choice
void SearchWalk(int worlds, bool record)
{
    long failedWorlds = 0;
    long creatures = 0;
    std::array<long, 6> answers{};
    long probes = 0;
    long gains = 0;
    double us = 0.0;
    double probedUs = 0.0;
    for (int n = 0; n < worlds; ++n)
    {
        std::uint32_t const seed = WALK_SEED + static_cast<std::uint32_t>(n) * 7919u;
        currentSeed = seed;
        currentCase = "walk-search";
        WalkWorld w(seed);
        MakeWalkWorld(w);
        for (std::size_t i = 0; i < w.met.size(); ++i)
            w.met[i].wentRound = (seed / 7u + i) % 5 == 0;  // AT60: gone round already, outside the generator
        long const failedBefore = tally.failed;
        WalkIn const in = InOf(w);
        auto const start = std::chrono::steady_clock::now();
        WalkOut const out = ChooseOf(w, in);
        double const took = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        CheckWalk(w, in, out);
        CheckWalkPure(w, out);
        CheckWaitEnds(w);
        CheckBusy(w, out);
        Point const near = in.way.points[in.way.count / 2];
        CheckSource(w, in.way,
                    Point{near.x + w.ground.rng.Range(-4.0f, 4.0f), near.y + w.ground.rng.Range(-4.0f, 4.0f)});
        creatures += static_cast<long>(out.count);
        for (std::size_t i = 0; i < out.count; ++i)
            ++answers[static_cast<std::size_t>(out.each[i].answer)];
        probes += out.probed ? 1 : 0;
        gains += out.gains ? 1 : 0;
        us += took;
        probedUs += out.probed ? took : 0.0;
        if (tally.failed != failedBefore)
        {
            ++failedWorlds;
            if (record && counterexamples++ < 10)
                std::printf("counterexample: walk world seed %u (%zu creatures)\n", seed, w.met.size());
        }
    }
    if (!record)
        return;
    std::printf(
        "walk search: %d worlds from seed %u, %ld creatures with attention: %ld nothing, %ld round, %ld attack, "
        "%ld wait, %ld danger, %ld again; %ld probes, %ld gained ground; %ld worlds failed\n",
        worlds, WALK_SEED, creatures, answers[0], answers[1], answers[2], answers[3], answers[4], answers[5], probes,
        gains, failedWorlds);
    std::printf("time per choice: %.2f us mean, %.2f us with its probe\n", us / std::max(1, worlds),
                probes ? probedUs / static_cast<double>(probes) : 0.0);
}

// Invariant 45 (AT60): the walk's answers for the free creatures the bot cannot take, over the walk search's worlds
// with every unit made free, folded in order
std::uint64_t FreeAnswersFingerprint(int worlds)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (int n = 0; n < worlds; ++n)
    {
        WalkWorld w(WALK_SEED + static_cast<std::uint32_t>(n) * 7919u);
        MakeWalkWorld(w);
        for (Unit& unit : w.units)
            unit.state = UnitState::Free;
        for (Met& met : w.met)
            met.unit.state = UnitState::Free;
        WalkOut const out = ChooseOf(w, InOf(w));
        for (std::size_t i = 0; i < out.count; ++i)
        {
            if (w.met[i].judged == Judged::Take)
                continue;
            std::uint64_t const value = out.each[i].id | static_cast<std::uint64_t>(out.each[i].answer) << 32 |
                                        static_cast<std::uint64_t>(out.each[i].why) << 40;
            hash = (hash ^ value) * 1099511628211ull;
        }
    }
    return hash;
}

// AT60 (§3.13 rules 2 and 3): a creature the bot can take, the walk past it played step by step. The ground has
// walls, steep slopes no floor climbs, and decks: floors over the open ground, walked at their own height inside their
// box and ending at its edge, with the open ground running on under them. The truth is the test's own geometry
struct Box
{
    Point low;
    Point high;
};

bool InBox(Box const& box, Point p)
{
    return p.x >= box.low.x && p.x <= box.high.x && p.y >= box.low.y && p.y <= box.high.y;
}

struct PastGround
{
    std::vector<Wall> walls;
    std::vector<Box> steep;
    std::vector<Box> decks;
};

constexpr float DECK_Z = 6.0f;
constexpr float MARCH_YARDS = 0.25f;

// The floor walked straight from a place at its height: a walker on a deck stays on the decks; one below meets the
// walls and the steep slopes and walks on under the decks
GroundAnswer PastWalk(PastGround const& ground, Point from, float z, float angle, float yards)
{
    bool const high = z > DECK_Z * 0.5f;
    Point const dir{std::cos(angle), std::sin(angle)};
    float reach = yards;
    for (Wall const& wall : ground.walls)
    {
        float const hit = RayHit(from, dir, wall);
        if (hit >= 0.0f)
            reach = std::min(reach, hit - CLEARANCE_YARDS);
    }
    reach = std::max(0.0f, reach);
    auto const floorAt = [&ground, high](Point p)
    {
        bool deck = false;
        for (Box const& box : ground.decks)
            deck = deck || InBox(box, p);
        bool steep = false;
        for (Box const& box : ground.steep)
            steep = steep || InBox(box, p);
        return high ? deck : !steep;
    };
    float reached = 0.0f;
    if (floorAt(from))
        for (float at = std::min(MARCH_YARDS, reach);; at = std::min(at + MARCH_YARDS, reach))
        {
            if (!floorAt(Add(from, Scale(dir, at))))
                break;
            reached = at;
            if (at >= reach)
                break;
        }
    GroundAnswer answer;
    answer.status = Ground::Floor;
    answer.reached = reached;
    Point const end = Add(from, Scale(dir, reached));
    answer.endX = end.x;
    answer.endY = end.y;
    answer.endZ = high ? DECK_Z : 0.0f;
    return answer;
}

// A world of the walk past: the bot at the origin walking its way along x (bent on open ground), the creature it can
// take on the way and within attention, creatures it leaves standing beside the way, and busy ones anywhere
struct PastWorld
{
    explicit PastWorld(std::uint32_t seed) : rng(seed) {}

    Generator rng;
    int kind = 0;  // open, tunnel, slope, deck, under a deck
    Bot bot;
    float botZ = 0.0f;
    bool fresh = false;
    std::vector<Point> path;
    PastGround ground;
    std::vector<Unit> units;  // the creature the bot can take first (id 1)
    std::vector<Unit> later;  // AT.31: creatures that come into the picture laterMs into the walk
    std::uint32_t laterMs = 0;
};

constexpr std::array<char const*, 5> PAST_KINDS{"open", "tunnel", "slope", "deck", "under a deck"};

void MakePastWorld(PastWorld& w)
{
    Generator& g = w.rng;
    w.kind = g.Int(0, 4);
    constexpr std::array<float, 3> SPEEDS{2.5f, 7.0f, 14.0f};
    w.bot.speed = SPEEDS[static_cast<std::size_t>(g.Int(0, 2))];
    w.bot.petYards = g.Chance(0.3f) ? g.Range(2.0f, 6.0f) : 0.0f;
    w.fresh = g.Chance(0.5f);
    float const reach = g.Range(3.0f, 14.0f);
    float const keep = reach + AGGRO_MARGIN_YARDS + w.bot.petYards;
    // AT.27: two in five creatures stand up to 50 yd on, beyond the walk's point ahead
    float const farthest = g.Chance(0.4f) ? 50.0f : 29.0f;
    Point const at{g.Range(keep + 1.5f, std::max(keep + 1.5f, farthest)), g.Range(-5.0f, 5.0f)};
    float const length = at.x + keep + g.Range(30.0f, 50.0f);
    if (w.kind == 0 && g.Chance(0.5f))
    {
        float const bend = g.Range(-0.8f, 0.8f);
        Point const corner{at.x + keep + g.Range(5.0f, 15.0f), 0.0f};
        w.path.push_back(corner);
        w.path.push_back(Add(corner, Scale(Point{std::cos(bend), std::sin(bend)}, length - corner.x)));
    }
    else
        w.path.push_back(Point{length, 0.0f});
    w.units.push_back(WatchUnit(1, at, reach));
    float const side = g.Chance(0.5f) ? 1.0f : -1.0f;
    if (w.kind == 1)
    {
        float const half = g.Range(2.0f, 9.0f);
        for (float s : {-1.0f, 1.0f})
            w.ground.walls.push_back(Wall{{-10.0f, s * half}, {at.x + keep + 10.0f, s * half}});
    }
    else if (w.kind == 2)
    {
        float const near = g.Range(2.0f, keep + 2.0f);
        Box box{{at.x - g.Range(3.0f, 15.0f), 0.0f}, {at.x + g.Range(3.0f, 15.0f), 0.0f}};
        box.low.y = side > 0.0f ? near : -40.0f;
        box.high.y = side > 0.0f ? 40.0f : -near;
        w.ground.steep.push_back(box);
    }
    else if (w.kind == 3)
    {
        w.botZ = DECK_Z;
        float const half = g.Range(3.0f, 25.0f);
        w.ground.decks.push_back(Box{{-5.0f, -half}, {length + 5.0f, half}});
        if (g.Chance(0.5f))
        {
            float const wide = g.Range(10.0f, 30.0f);
            w.ground.decks.push_back(Box{{at.x - g.Range(3.0f, 12.0f), side > 0.0f ? 0.0f : -wide},
                                         {at.x + g.Range(3.0f, 12.0f), side > 0.0f ? wide : 0.0f}});
        }
    }
    else if (w.kind == 4)
        w.ground.decks.push_back(Box{{at.x - 15.0f, -30.0f}, {at.x + 15.0f, 30.0f}});
    if (w.kind != 1 && g.Chance(0.5f))
    {
        int const walls = g.Int(1, 2);
        for (int i = 0; i < walls; ++i)
        {
            Point const centre = Add(at, Point{g.Range(-8.0f, 8.0f), g.Range(-keep - 6.0f, keep + 6.0f)});
            float const angle = g.Range(0.0f, TWO_PI);
            Point const half = Scale(Point{std::cos(angle), std::sin(angle)}, g.Range(2.0f, 6.0f));
            Wall const wall{Sub(centre, half), Add(centre, half)};
            if (!Crosses(Point{}, w.path[0], wall))
                w.ground.walls.push_back(wall);
        }
    }
    Way const way = WayOf(Point{}, w.path.data(), w.path.size(), w.fresh);
    int const others = g.Int(0, 2);
    for (int i = 0; i < others; ++i)
    {
        float const reach2 = g.Range(3.0f, 10.0f);
        float const keep2 = reach2 + AGGRO_MARGIN_YARDS + w.bot.petYards;
        float const s = g.Chance(0.5f) ? 1.0f : -1.0f;
        Point const place{at.x + g.Range(-12.0f, 12.0f), s * (keep2 + g.Range(0.5f, 12.0f))};
        if (TruthFromWay(way, place, place) >= keep2 + 0.5f)
            w.units.push_back(WatchUnit(200 + static_cast<std::uint64_t>(i), place, reach2));
    }
    int const busy = g.Int(0, 2);
    for (int i = 0; i < busy; ++i)
    {
        float const reach = g.Range(5.0f, 15.0f);
        Unit unit = WatchUnit(300 + static_cast<std::uint64_t>(i),
                              Add(at, Point{g.Range(-15.0f, 15.0f), g.Range(-8.0f, 8.0f)}), reach);
        unit.state = g.Chance(0.5f) ? UnitState::RunsHome : UnitState::FightsOther;
        unit.homeX = g.Range(0.0f, length);
        unit.homeY = g.Range(-4.0f, 4.0f);
        unit.moving = g.Chance(0.5f);
        unit.moveAngle = g.Range(0.0f, TWO_PI);
        unit.allowedSpeed = g.Range(2.0f, 7.0f);
        w.units.push_back(unit);
    }
}

// A world by hand: open ground, the bot at 7 yd/s along x to 80 yd, the creature it can take
PastWorld HandPast(Point at, float reach)
{
    PastWorld w(1);
    w.bot.speed = 7.0f;
    w.path.push_back({80.0f, 0.0f});
    w.units.push_back(WatchUnit(1, at, reach));
    return w;
}

struct PastRun
{
    bool attention = false;  // the creature had attention at the first look
    bool rounded = false;
    bool left = false;    // the creature left behind
    bool spent = false;   // the detour's own time ran out
    bool fought = false;  // the creature attacked: at a look, at spent, or the bot came into its reach
    bool ended = false;
    std::uint32_t endMs = 0;  // from the first look
    float price = 0.0f;
    std::uint32_t longestStandMs = 0;
    bool stillMoving = false;    // AT61: spent through the still clause while the bot moved (it steered off its way)
    bool lostAhead = false;      // AT61b: a step had the creature on the rest of the way but out of attention
    bool clearAhead = false;     // AT61b: the detour ended clear with the creature on the rest of the way
    bool closed = false;         // AT.31: a creature seen on the way closed the way past
    int replans = 0;             // AT.31: ways past planned again and gone round
    std::uint32_t pricedMs = 0;  // AT.31: when the detour walked last was priced, from the first look
};

struct PastLook
{
    bool met = false;
    WalkAnswer answer = WalkAnswer::Nothing;
    PastWay past;
    Point point;  // AT61: the walk's point ahead the way past was priced to
};

// The walk past one creature: the first look, then the detour step by step as the live walk runs it (KeepWalk on the
// rest of the kept way, the walk's entries renewed, the layer's own step on the ground), until the creature is left
// behind or attacked. Invariants 40, 41 and 44 at every look; 42 and 43 by the caller
PastRun PlayPast(PastWorld const& w)
{
    PastRun run;
    Bot bot = w.bot;
    float z = w.botZ;
    Way const kept = WayOf(Point{bot.x, bot.y}, w.path.data(), w.path.size(), w.fresh);
    std::uint32_t const start = 100000;
    std::uint32_t now = start;
    std::uint32_t pricedAt = start;
    std::vector<Unit> units = w.units;  // the picture: the world's creatures, and the later ones once they come
    auto const pieces = [&w, &bot, &z](GroundAnswer const* after, float angle, float yards)
    {
        return after ? PastWalk(w.ground, Point{after->endX, after->endY}, after->endZ, angle, yards)
                     : PastWalk(w.ground, Point{bot.x, bot.y}, z, angle, yards);
    };
    auto const passes = [&w](Point from, Point to, float& atZ)
    {
        float const length = std::hypot(to.x - from.x, to.y - from.y);
        if (length < WAY_PAST_PIECE_YARDS)
            return true;
        GroundAnswer const answer = PastWalk(w.ground, from, atZ, std::atan2(to.y - from.y, to.x - from.x), length);
        atZ = answer.endZ;
        return answer.reached + 0.02f >= length;
    };
    auto const metOf = [&units, &bot](Way const& way, bool wentRound)
    {
        Watcher const watcher = AlongWay(Watcher{bot.x, bot.y, Point{}, bot.petYards}, way, bot.speed);
        AttentionList const list = Attend(watcher, units.data(), units.size());
        std::vector<Met> met;
        for (std::size_t i = 0; i < list.count; ++i)
        {
            Met m;
            m.unit = units[list.unit[i]];
            m.judged = m.unit.id == 1 ? Judged::Take : Judged::Leave;
            m.wentRound = m.unit.id == 1 && wentRound;
            met.push_back(m);
        }
        return met;
    };
    auto const look = [&](Way const& way, bool wentRound)
    {
        std::vector<Met> const met = metOf(way, wentRound);
        WalkIn in;
        in.bot = bot;
        in.way = way;
        in.units = units.data();
        in.unitCount = units.size();
        in.met = met.data();
        in.metCount = met.size();
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        in.walkRank = RankOf(Rank::Walk);
        in.walkSource = Steering::SourceValue(Steering::Source::Walk);
        in.nowMs = now;
        WalkOut const out = Choose(in, pieces);
        CheckPastLook(in, out, z, passes);
        PastLook seen;
        for (std::size_t i = 0; i < out.count; ++i)
            if (met[i].unit.id == 1)
                seen = PastLook{true, out.each[i].answer, out.each[i].past, out.point};
        return seen;
    };
    auto const end = [&run, &now](bool fought)
    {
        run.ended = true;
        run.fought = fought;
        run.left = !fought;
        run.endMs = now - start;
    };
    PastLook const first = look(kept, false);
    run.attention = first.met;
    if (!first.met || first.answer != WalkAnswer::Round)
    {
        end(first.answer == WalkAnswer::Attack);
        return run;
    }
    run.rounded = true;
    run.price = first.past.seconds;
    // AT61: the way past walked as priced, its side point first (PastAim)
    WalkPast past{true, run.price, 0, Point{bot.x, bot.y}, first.past.side, first.past.to, 0, 1};
    bool movedLast = false;
    Memory memory;
    std::uint32_t stillMs = 0;
    std::uint32_t standMs = 0;
    Unit const& creature = w.units[0];
    for (std::uint32_t step = 1; step <= PAST_STEPS_MAX && !run.ended; ++step)
    {
        now += STEP_MS;
        if (!w.later.empty() && units.size() == w.units.size() && now - start >= w.laterMs)
            units.insert(units.end(), w.later.begin(), w.later.end());
        Way const rest = Rest(kept, Point{bot.x, bot.y});
        std::vector<Met> const met = metOf(rest, true);
        bool const ahead = OnWay(creature, bot.petYards, rest);
        bool attended = false;
        for (Met const& m : met)
            attended = attended || m.unit.id == creature.id;
        run.lostAhead = run.lostAhead || (ahead && !attended);
        past.stillMs = stillMs;
        WalkKeep const keep = KeepWalk(rest, units.data(), units.size(), met.data(), met.size(), bot.petYards, false,
                                       now - pricedAt, past);
        if (keep == WalkKeep::Clear)
        {
            run.clearAhead = ahead;
            end(false);
            break;
        }
        if (keep == WalkKeep::Spent)
        {
            run.spent = true;
            run.stillMoving = stillMs >= WAY_PAST_STILL_MS && movedLast;
            end(true);
            break;
        }
        if (keep == WalkKeep::Closed)
        {
            // AT.31: the walk's next look judges the creature anew from where the bot stands, its mark cleared
            run.closed = true;
            PastLook const replanned = look(rest, false);
            if (replanned.answer != WalkAnswer::Round)
            {
                end(replanned.answer == WalkAnswer::Attack);
                break;
            }
            ++run.replans;
            run.price = replanned.past.seconds;
            run.pricedMs = now - start;
            pricedAt = now;
            past =
                WalkPast{true, run.price, 0, Point{bot.x, bot.y}, replanned.past.side, replanned.past.to, 0, 1, true};
            stillMs = 0;
        }
        else if (keep != WalkKeep::Renew || step % 5 == 0)
        {
            // the walk asks again (its rest ran dry, its net ran out, or a later look): gone round once at most
            PastLook const again = look(rest, true);
            Check(44, again.answer != WalkAnswer::Round, "a creature gone round already is gone round again");
            if (keep != WalkKeep::Renew)
            {
                end(again.answer == WalkAnswer::Attack);
                break;
            }
        }
        std::array<Entry, LIST_MAX> entries{};
        Point const aim = PastAim(past, Point{bot.x, bot.y},
                                  WalkPoint(rest, units.data(), units.size(), met.data(), met.size(), bot.petYards));
        std::size_t const count =
            WalkEntries(aim, met.data(), met.size(), RankOf(Rank::Walk), entries.data(), entries.size());
        for (std::size_t e = 0; e < count; ++e)
            entries[e].source = Steering::SourceValue(Steering::Source::Walk);
        Input in;
        in.bot = bot;
        in.units = units.data();
        in.unitCount = units.size();
        in.entries = entries.data();
        in.entryCount = count;
        in.defaultRank = RankOf(Rank::DefaultKeepOut);
        in.memory = memory;
        in.nowMs = now;
        Output const out = Decide(
            in, [&](float angle, float yards) { return PastWalk(w.ground, Point{bot.x, bot.y}, z, angle, yards); });
        memory = out.memory;
        bool moved = false;
        if (out.decision.move == Move::Go)
        {
            GroundAnswer const moveOn = PastWalk(w.ground, Point{bot.x, bot.y}, z, out.decision.angle,
                                                 bot.speed * static_cast<float>(STEP_MS) / 1000.0f);
            moved = moveOn.reached > 0.01f;
            bot.x = moveOn.endX;
            bot.y = moveOn.endY;
            bot.facing = out.decision.angle;
            z = moveOn.endZ;
        }
        movedLast = moved;
        State const state = out.report.state;
        stillMs = !moved || state == State::Blocked || state == State::NoProgress ? stillMs + STEP_MS : 0;
        standMs = moved ? 0 : standMs + STEP_MS;
        run.longestStandMs = std::max(run.longestStandMs, standMs);
        if (std::hypot(bot.x - creature.x, bot.y - creature.y) < creature.aggroReach)
            end(true);  // in its reach: the fight begins
    }
    if (!run.ended)
        run.endMs = now - start;
    return run;
}

// Invariants 42 and 43 for one walk past: a detour round the creature ends in the fight or with the creature left
// behind within its price, the margin and 2 s; the bot never stands longer than 2 s
void CheckPastRun(PastRun const& run)
{
    if (!run.attention)
        return;
    if (run.rounded)
        Check(
            42,
            run.ended && run.endMs - run.pricedMs <=
                             static_cast<std::uint32_t>((run.price + WAY_PAST_MARGIN_SECONDS) * 1000.0f) + PAST_LOOK_MS,
            "a detour round a creature the bot can take outlasts its price, the margin and 2 s");
    Check(43, run.longestStandMs <= PAST_STAND_MS, "the bot stands longer than 2 s past a creature it can take");
    // Invariant 47 (AT61): the detour walks its way past as priced, so the bot that moves makes progress: a detour is
    // never spent by the still clause while the bot moves
    Check(47, !run.stillMoving,
          "a detour round a creature the bot can take ends spent without progress while the bot moves");
    // Invariant 52 (AT61b, AT.27): the detour ends clear only once the creature it goes round is off the rest of the
    // way, whether it has the bot's attention or not
    if (run.rounded)
        Check(52, !run.clearAhead,
              "a detour round a creature the bot can take ends clear while the creature lies on the rest of the way");
}

// Invariants 40 to 44 over generated past worlds; in the recorded run the outcomes counted
void SearchPast(int worlds, bool record)
{
    std::array<long, 5> kinds{};
    long attended = 0;
    long rounded = 0;
    long left = 0;
    long spent = 0;
    long spentStill = 0;
    long spentMoving = 0;
    long fought = 0;
    long failedWorlds = 0;
    std::uint32_t longest = 0;
    float slowest = 0.0f;  // the longest detour over its price, in seconds
    for (int n = 0; n < worlds; ++n)
    {
        std::uint32_t const seed = PAST_SEED + static_cast<std::uint32_t>(n) * 7919u;
        currentSeed = seed;
        currentCase = "past-search";
        PastWorld w(seed);
        MakePastWorld(w);
        long const failedBefore = tally.failed;
        PastRun const run = PlayPast(w);
        CheckPastRun(run);
        ++kinds[static_cast<std::size_t>(w.kind)];
        attended += run.attention ? 1 : 0;
        rounded += run.rounded ? 1 : 0;
        left += run.rounded && run.left ? 1 : 0;
        spent += run.spent ? 1 : 0;
        spentStill +=
            run.spent && run.endMs < static_cast<std::uint32_t>((run.price + WAY_PAST_MARGIN_SECONDS) * 1000.0f) ? 1
                                                                                                                 : 0;
        spentMoving += run.stillMoving ? 1 : 0;
        fought += run.fought ? 1 : 0;
        longest = std::max(longest, run.longestStandMs);
        if (run.rounded)
            slowest = std::max(slowest, static_cast<float>(run.endMs) / 1000.0f - run.price);
        if (tally.failed != failedBefore)
        {
            ++failedWorlds;
            if (record && counterexamples++ < 10)
                std::printf("counterexample: past world seed %u (%s)\n", seed,
                            PAST_KINDS[static_cast<std::size_t>(w.kind)]);
        }
    }
    currentSeed = 0;
    if (!record)
        return;
    std::printf(
        "past search: %d worlds from seed %u (open %ld, tunnel %ld, slope %ld, deck %ld, under a deck %ld): %ld with "
        "attention, %ld gone round (%ld left behind, %ld spent: %ld before their time, %ld of them moving), %ld "
        "fought; "
        "longest stand %u ms, longest detour %.1f s over its price; %ld worlds failed\n",
        worlds, PAST_SEED, kinds[0], kinds[1], kinds[2], kinds[3], kinds[4], attended, rounded, left, spent, spentStill,
        spentMoving, fought, longest, static_cast<double>(slowest), failedWorlds);
}

// Invariants 40 to 46 by hand
void CasePast()
{
    // Invariant 40: a creature the bot can take in a tunnel, standing or moving, and one at a stale way's end where
    // the way runs dry: attacked, never waited for, raised as danger or ordered again
    currentCase = "past-answers";
    for (int moves = 0; moves < 2; ++moves)
    {
        WalkWorld tunnel = HandWalk({80.0f, 0.0f}, true, 3.0f);
        AddMet(tunnel, 1, {20.0f, 0.0f}, 6.0f, Judged::Take, moves != 0);
        if (moves)
            Moving(tunnel, 0, TWO_PI / 4.0f, 2.5f);
        Check(40, LookWalk("a creature the bot can take in a tunnel", tunnel).each[0].answer == WalkAnswer::Attack,
              "past-answers: a creature the bot can take in a tunnel is not attacked");
    }
    WalkWorld guarded = HandWalk({40.0f, 0.0f}, false, 0.0f);
    AddMet(guarded, 1, {43.0f, 0.0f}, 30.0f, Judged::Take, false);
    Check(40,
          LookWalk("a creature the bot can take where a stale way runs dry", guarded).each[0].answer ==
              WalkAnswer::Attack,
          "past-answers: a creature the bot can take where a stale way runs dry is not attacked");

    // Invariant 41: on open ground a creature of short reach on the way is gone round, cheaper than the fight; with a
    // fight shorter than the way past, with walls across the left way's second piece and the right way's first, or
    // with another creature beside the left way and the wall across the right one, it is attacked
    currentCase = "past-way";
    WalkWorld open = HandWalk({60.0f, 0.0f}, false, 0.0f);
    AddMet(open, 1, {20.0f, 0.0f}, 5.0f, Judged::Take, false);
    WalkOut const round = LookWalk("a creature the bot can take on open ground", open);
    Check(41, round.each[0].answer == WalkAnswer::Round && round.each[0].why == WalkWhy::Cheaper,
          "past-way: a creature of short reach on open ground is not gone round");
    WalkWorld quick = open;
    quick.fightSeconds = 0.1f;
    Check(41, LookWalk(nullptr, quick).each[0].answer == WalkAnswer::Attack,
          "past-way: a way past dearer than the fight is gone round");
    WalkWorld walled = open;
    walled.ground.walls.push_back(Wall{{21.0f, 3.0f}, {62.0f, 3.0f}});
    walled.ground.walls.push_back(Wall{{8.0f, -6.0f}, {45.0f, -6.0f}});
    Check(41,
          LookWalk("a creature the bot can take, a wall across each way past", walled).each[0].answer ==
              WalkAnswer::Attack,
          "past-way: a way past through a wall is gone round");
    WalkWorld crowded = open;
    crowded.ground.walls.push_back(Wall{{8.0f, -6.0f}, {45.0f, -6.0f}});
    AddMet(crowded, 2, {20.0f, 13.0f}, 3.0f, Judged::Leave, false);
    Check(41,
          LookWalk("a creature the bot can take, another beside the way past", crowded).each[0].answer ==
              WalkAnswer::Attack,
          "past-way: a way past through another keep-out is gone round");

    // Invariants 42 and 43: the detour's own time, priced at 3 s, ends with spent 1.5 s later or after a second
    // without progress; the walk past a creature of short reach on open ground leaves it behind in time
    Way const rest = InOf(open).way;
    auto const keepPast = [&](std::uint32_t steeredMs, std::uint32_t stillMs)
    {
        return KeepWalk(rest, open.units.data(), open.units.size(), open.met.data(), open.met.size(), 0.0f, false,
                        steeredMs, WalkPast{true, 3.0f, stillMs, Point{}, Point{}, Point{}, 0});
    };
    currentCase = "past-time";
    Check(42, keepPast(4400, 0) == WalkKeep::Renew && keepPast(4500, 0) == WalkKeep::Spent,
          "past-time: a detour priced at 3 s does not end 1.5 s after it");
    PastRun const walked = PlayPast(HandPast({22.0f, 1.0f}, 5.0f));
    CheckPastRun(walked);
    Check(42, walked.rounded && walked.left, "past-time: the bot does not leave a creature of short reach behind");
    currentCase = "past-still";
    Check(43,
          keepPast(0, WAY_PAST_STILL_MS - 1) == WalkKeep::Renew && keepPast(0, WAY_PAST_STILL_MS) == WalkKeep::Spent,
          "past-still: a detour does not end after a second without progress");
    CheckPastRun(PlayPast(HandPast({22.0f, -2.0f}, 8.0f)));

    // Invariant 47 (AT61): the way past is walked as priced: the side point until the bot is near it or past it along
    // the first piece, then the point it was priced to, then the walk's point ahead for the rest of the detour; a
    // creature of wide reach close to the way is left behind, never spent while the bot moves
    currentCase = "past-aim";
    WalkPast aim{true, 3.0f, 0, Point{0.0f, 0.0f}, Point{20.0f, 9.0f}, Point{40.0f, 0.0f}, 0};
    Point const ahead{50.0f, 0.0f};
    Point const first = PastAim(aim, Point{5.0f, 2.0f}, ahead);
    Point const second = PastAim(aim, Point{18.5f, 8.0f}, ahead);
    Point const back = PastAim(aim, Point{10.0f, 4.0f}, ahead);
    Point const done = PastAim(aim, Point{38.0f, 1.0f}, ahead);
    WalkPast overshot{true, 3.0f, 0, Point{0.0f, 0.0f}, Point{20.0f, 9.0f}, Point{40.0f, 0.0f}, 0};
    Point const beyond = PastAim(overshot, Point{26.0f, 15.0f}, ahead);
    Check(47,
          first.x == 20.0f && first.y == 9.0f && second.x == 40.0f && back.x == 40.0f && done.x == ahead.x &&
              beyond.x == 40.0f && PastAim(aim, Point{}, ahead).x == ahead.x,
          "past-aim: the detour does not walk its side point, then the point it was priced to, then the point ahead");
    PastRun const wide = PlayPast(HandPast({24.0f, 1.0f}, 9.0f));
    CheckPastRun(wide);
    Check(47, wide.rounded && wide.left, "past-aim: the bot does not leave a creature of wide reach behind");

    // Invariant 51 (AT.27): a creature of short reach 45 yd on, beyond the walk's point ahead, is gone round along a
    // way past that ends beyond it (51 at each look), and the bot leaves it behind before its price runs out (at 14
    // yd/s, so the creature has attention 45 yd on: a horizon of 3 s and its reach)
    currentCase = "past-beyond";
    WalkWorld beyondWalk = HandWalk({90.0f, 0.0f}, false, 0.0f);
    AddMet(beyondWalk, 1, {45.0f, 1.0f}, 5.0f, Judged::Take, false);
    WalkOut const farRound = LookWalk("a creature the bot can take beyond the walk's point", beyondWalk);
    Check(51, farRound.each[0].answer == WalkAnswer::Round && farRound.each[0].past.to.x > 45.0f,
          "past-beyond: a creature beyond the walk's point is not gone round to a point beyond it");
    PastWorld farPast = HandPast({45.0f, 1.0f}, 5.0f);
    farPast.path[0] = Point{90.0f, 0.0f};
    farPast.bot.speed = 14.0f;
    PastRun const farRun = PlayPast(farPast);
    CheckPastRun(farRun);
    Check(51, farRun.rounded && farRun.left && !farRun.spent,
          "past-beyond: the bot does not leave a creature beyond the walk's point behind within its price");

    // Invariant 52 (AT61b): beside a creature farther off than ATTENTION_YARDS the bot's heading turns off it and its
    // attention lapses while it still lies ahead on the way (lab10's open-cheap: a clear handback, then the walk's look
    // attacked the creature gone round already). Creatures of wide reach 34 to 46 yd on, at a foot bot's 7 yd/s: some
    // detour loses attention ahead, and none ends clear before the creature is off the rest of the way
    currentCase = "past-clear";
    bool lost = false;
    for (float on = 34.0f; on <= 46.0f; on += 4.0f)
        for (float reach = 12.0f; reach <= 24.0f; reach += 3.0f)
        {
            PastWorld clearPast = HandPast({on, 1.0f}, reach);
            clearPast.path[0] = Point{100.0f, 0.0f};
            PastRun const clearRun = PlayPast(clearPast);
            CheckPastRun(clearRun);
            lost = lost || (clearRun.rounded && clearRun.lostAhead);
        }
    Check(52, lost, "past-clear: no detour loses attention to a creature ahead, so the case proves nothing");

    // Invariant 53 (AT61b): the core orders a long way in pieces; a fresh piece that ends in the keep-out of a creature
    // the bot can take, its order going on 50 yd beyond (lab10's open-cheap lane 2), is priced and gone round along a
    // way past beyond the creature, not attacked as the walk's end. The same spline as the whole order is attacked, and
    // so is the creature where the order's own end lies in its keep-out
    currentCase = "past-piece";
    WalkWorld pieceWalk = HandWalk({40.0f, 0.0f}, true, 0.0f);
    AddMet(pieceWalk, 1, {38.0f, 1.0f}, 5.0f, Judged::Take, false);
    pieceWalk.piece = true;
    pieceWalk.orderEnd = Point{90.0f, 0.0f};
    WalkOut const pieceRound = LookWalk("a piece ending in a creature the bot can take", pieceWalk);
    Check(53,
          pieceRound.each[0].answer == WalkAnswer::Round && !pieceRound.each[0].destination &&
              pieceRound.each[0].past.to.x > 38.0f,
          "past-piece: a piece's end in the keep-out is taken for the walk's end");
    WalkWorld wholeWalk = pieceWalk;
    wholeWalk.piece = false;
    WalkOut const wholeAttack = LookWalk("the whole order ending in a creature the bot can take", wholeWalk);
    WalkWorld endWalk = pieceWalk;
    endWalk.orderEnd = Point{38.5f, 2.0f};
    WalkOut const endAttack = LookWalk("a piece whose order ends in a creature the bot can take", endWalk);
    Check(53,
          wholeAttack.each[0].answer == WalkAnswer::Attack && wholeAttack.each[0].destination &&
              endAttack.each[0].answer == WalkAnswer::Attack && endAttack.each[0].destination,
          "past-piece: the walk's own end in the keep-out of a creature the bot can take is gone round");

    // Invariant 54 (AT61b): lab10's open-cheap lane 1: a creature of wide reach 8 yd beside a straight way 45 yd on,
    // the near side walled off. The far side's first point beyond lies just outside the keep-out, where the two
    // tangents run nearly parallel (about 16 s of detour); a point farther on costs about 3 s, so the creature is gone
    // round
    currentCase = "past-wide";
    WalkWorld wideWalk = HandWalk({90.0f, 0.0f}, true, 0.0f);
    AddMet(wideWalk, 1, {45.0f, 8.0f}, 13.0f, Judged::Take, false);
    wideWalk.ground.walls.push_back(Wall{{5.0f, -4.0f}, {85.0f, -4.0f}});
    WalkOut const wideRound = LookWalk("a creature of wide reach beside the way, the near side walled", wideWalk);
    Check(54,
          wideRound.each[0].answer == WalkAnswer::Round && wideRound.each[0].past.side.y > 8.0f &&
              wideRound.each[0].past.extraSeconds < 5.0f,
          "past-wide: the way past round the far side is priced to the first point beyond the creature");

    // Invariant 55 (AT61b): the end the bot's point order walks to (OrderEndOf). lab10's open-cheap lanes 2 and 3: the
    // travel walk ordered its carried path's end 35 yd short of its own end, inside the keep-out of a creature the bot
    // can take; that spline is a piece of the way on to the walk's own end, and the creature is gone round, not
    // attacked as the walk's end. A core packet piece keeps its order's point, a noted walk's end reaches no other
    // order, and a carried end near the walk's own end is the end
    currentCase = "order-end";
    WalkEnd const noted{{56.0f, 0.0f}, {91.0f, 0.0f}, true};
    Way carried;
    OrderEndOf(carried, {56.0f, 0.0f}, {56.0f, 0.0f}, noted);
    Way packet;
    OrderEndOf(packet, {30.0f, 0.0f}, {56.0f, 0.0f}, WalkEnd{});
    Way packetOfCarried;
    OrderEndOf(packetOfCarried, {30.0f, 0.0f}, {56.0f, 0.0f}, noted);
    Way other;
    OrderEndOf(other, {20.0f, 5.0f}, {20.0f, 5.0f}, noted);
    Way nearEnd;
    OrderEndOf(nearEnd, {88.0f, 0.0f}, {88.0f, 0.0f}, WalkEnd{{88.0f, 0.0f}, {91.0f, 0.0f}, true});
    Check(55,
          carried.piece && carried.orderEnd.x == 91.0f && packet.piece && packet.orderEnd.x == 56.0f &&
              packetOfCarried.piece && packetOfCarried.orderEnd.x == 91.0f && !other.piece &&
              other.orderEnd.x == 20.0f && !nearEnd.piece,
          "order-end: the end a point order walks to is not the noted walk's own end, or a piece's is taken for it");
    WalkWorld carriedWalk = HandWalk({56.0f, 0.0f}, true, 0.0f);
    AddMet(carriedWalk, 1, {54.0f, 1.0f}, 5.0f, Judged::Take, false);
    carriedWalk.piece = carried.piece;
    carriedWalk.orderEnd = carried.orderEnd;
    WalkOut const carriedRound = LookWalk("a walk's carried end in a creature the bot can take", carriedWalk);
    Check(55,
          carriedRound.each[0].answer == WalkAnswer::Round && !carriedRound.each[0].destination &&
              carriedRound.each[0].past.to.x > 54.0f,
          "order-end: a walk's carried end in the keep-out of a creature the bot can take is taken for the walk's end");

    // Invariant 56 (AT.31): a way past reaches farther than the bot sees; a creature that comes into the picture 1 s
    // into the detour stands on its side point (lab10's open-cheap lane 2). The detour ends closed and the walk plans
    // again from where the bot stands: round the other side where that is still cheaper than the fight, and the
    // creature is left behind without a fight; where a wall closes the other side, attacked at once, not after the
    // detour's time. A way past planned again that is closed again is spent: every detour ends
    currentCase = "past-closed";
    PastWorld closedPast = HandPast({22.0f, 1.0f}, 5.0f);
    closedPast.later.push_back(WatchUnit(2, {22.0f, -12.0f}, 5.0f));
    closedPast.laterMs = 1000;
    PastRun const otherSide = PlayPast(closedPast);
    CheckPastRun(otherSide);
    Check(56, otherSide.closed && otherSide.replans == 1 && otherSide.left && !otherSide.fought && !otherSide.spent,
          "past-closed: a way past closed by a creature seen on the way is not planned again round the other side");
    PastWorld walledPast = closedPast;
    walledPast.ground.walls.push_back(Wall{{5.0f, 5.0f}, {45.0f, 5.0f}});
    PastRun const noSide = PlayPast(walledPast);
    CheckPastRun(noSide);
    Check(56,
          noSide.closed && noSide.replans == 0 && noSide.fought && !noSide.spent &&
              noSide.endMs <= closedPast.laterMs + 2 * STEP_MS,
          "past-closed: a way past closed with no other way is not ended by the attack at once");
    Way const closedRest = WayOf(Point{}, closedPast.path.data(), closedPast.path.size(), false);
    std::array<Unit, 2> const closedUnits{closedPast.units[0], closedPast.later[0]};
    auto const keepClosed = [&](bool again, std::size_t unitCount)
    {
        return KeepWalk(closedRest, closedUnits.data(), unitCount, nullptr, 0, 0.0f, false, 0,
                        WalkPast{true, 5.0f, 0, Point{}, Point{22.0f, -8.5f}, Point{45.0f, 0.0f}, 0, 1, again});
    };
    Check(56,
          keepClosed(false, 1) == WalkKeep::Renew && keepClosed(false, 2) == WalkKeep::Closed &&
              keepClosed(true, 2) == WalkKeep::Spent,
          "past-closed: a closed way past is not planned again once, then spent");

    // Invariant 44: a creature gone round already is attacked, not gone round again
    currentCase = "past-once";
    WalkWorld again = open;
    again.met[0].wentRound = true;
    Check(44, LookWalk("a creature gone round already", again).each[0].answer == WalkAnswer::Attack,
          "past-once: a creature gone round already is not attacked");

    // Invariant 45: every answer for a free creature the bot cannot take is as before AT60
    currentCase = "past-unchanged";
    Check(45, FreeAnswersFingerprint(WALK_WORLDS) == FREE_ANSWERS_FINGERPRINT,
          "past-unchanged: a free creature the bot cannot take got another answer than before AT60");

    // Invariant 46: a creature running home across the way, its home on it, changes no answer and gets none; it keeps
    // no one out and is near no resting bot
    currentCase = "busy";
    WalkWorld busy = HandWalk({60.0f, 0.0f}, false, 0.0f);
    AddMet(busy, 1, {20.0f, 6.0f}, 8.0f, Judged::Take, false);
    AddMet(busy, 2, {45.0f, 0.0f}, 5.0f, Judged::Leave, false);
    for (Unit* unit : {&busy.units[0], &busy.met[0].unit})
    {
        unit->state = UnitState::RunsHome;
        unit->homeX = 20.0f;
        unit->homeY = 0.0f;
    }
    WalkOut const withBusy = LookWalk("a creature running home onto the way", busy);
    CheckBusy(busy, withBusy);
    Watcher resting;
    resting.x = 20.0f;
    Point centre;
    float radius = 0.0f;
    Check(46,
          withBusy.each[0].answer == WalkAnswer::Nothing && !KeepOutOf(busy.units[0], 0.0f, centre, radius) &&
              !RecoveryNear(resting, busy.units[0]),
          "busy: a creature running home onto the way gets an answer, keeps the bot out or is near");
}

// Invariants 48 to 50 (AT62, §3.13 rule 4): the attack begins
void CaseChosen()
{
    // Invariant 48: the fight opens exactly within OPEN_YARDS and in sight; a creature out of either is chosen; a
    // chosen creature the bot can take on the way is attacked, even where a way past is cheaper, and the walk's
    // entries drop its keep-out
    currentCase = "chosen-open";
    for (float const yards : {0.0f, 12.0f, OPEN_YARDS - 0.1f, OPEN_YARDS, OPEN_YARDS + 0.1f, 45.0f})
        for (int sight = 0; sight < 2; ++sight)
        {
            bool const opens = Opens(yards, sight != 0);
            Check(48, opens == (sight != 0 && yards <= OPEN_YARDS),
                  "chosen-open: the fight opens out of sight or out of reach, or not within reach in sight");
            Check(48, opens || OpenerOf(opens, false, false) == Opener::Chosen,
                  "chosen-open: a creature the fight cannot open on is not chosen");
        }
    WalkWorld chosen = HandWalk({60.0f, 0.0f}, false, 0.0f);
    AddMet(chosen, 1, {20.0f, 0.0f}, 5.0f, Judged::Take, false);
    chosen.met[0].wanted = true;
    WalkOut const kept = LookWalk("a chosen creature the bot can take on open ground", chosen);
    std::array<Entry, LIST_MAX> entries{};
    std::size_t const count =
        WalkEntries(kept.point, chosen.met.data(), chosen.met.size(), RankOf(Rank::Walk), entries.data(), LIST_MAX);
    bool dropped = false;
    for (std::size_t i = 1; i < count; ++i)
        dropped = dropped || (entries[i].unitId == 1 && entries[i].kind == Kind::DefaultDrop);
    Check(48, kept.each[0].answer == WalkAnswer::Attack && kept.each[0].why == WalkWhy::Wanted && dropped,
          "chosen-open: a chosen creature is gone round or keeps its keep-out");

    // Invariant 49: the mark ends with the fight, the creature's death or another's tap, when it is off the way, no
    // longer taken, or at its bound; it holds otherwise, across the clock's wrap; a creature chosen again keeps its
    // time
    currentCase = "chosen-keep";
    WalkChosen mark;
    Check(49, MarkChosen(mark, 7, 0xFFFFF000u) && !MarkChosen(mark, 7, 5000) && mark.sinceMs == 0xFFFFF000u,
          "chosen-keep: a creature chosen again restarts its time, or a new one is not marked");
    ChosenFacts const holds{false, false, true, true};
    Check(49, KeepChosen(mark, holds, 0xFFFFF000u + CHOSEN_MS - 1) == ChosenEnd::Kept,
          "chosen-keep: the mark ends while every fact holds");
    Check(49, KeepChosen(mark, holds, 0xFFFFF000u + CHOSEN_MS) == ChosenEnd::Bound,
          "chosen-keep: the mark outlasts its bound");
    std::array<std::pair<ChosenFacts, ChosenEnd>, 4> const ends{{{{true, false, true, true}, ChosenEnd::Fight},
                                                                 {{false, true, true, true}, ChosenEnd::Gone},
                                                                 {{false, false, false, true}, ChosenEnd::OffWay},
                                                                 {{false, false, true, false}, ChosenEnd::Untaken}}};
    for (auto const& [facts, end] : ends)
        Check(49, KeepChosen(mark, facts, 0xFFFFF000u + 10) == end, "chosen-keep: a mark outlives its end");

    // Invariant 50: one opener per answer: the order's held target of a kill only through its executor, of other work
    // never; every other creature only through the door; none while the fight cannot open
    currentCase = "chosen-one";
    for (int bits = 0; bits < 8; ++bits)
    {
        bool const opens = bits & 1;
        bool const held = bits & 2;
        bool const kills = bits & 4;
        Opener const opener = OpenerOf(opens, held, kills);
        Opener const own = held && !kills ? Opener::Leave
                           : !opens       ? Opener::Chosen
                           : held         ? Opener::Executor
                                          : Opener::Door;
        Check(50, opener == own, "chosen-one: a creature is attacked by another caller than its own, or unseen");
    }
}

// Invariant 57 (AU1): the walk's named goal. The stamp holds while it is renewed within WALK_GOAL_MS, across the
// clock's wrap, and ends at the bound, at a fight's begin and at the creature's death; a creature the bot cannot take
// that is the goal is not answered (no round, wait or danger), keeps no keep-out and is never opened by the walk
void CaseWalkGoal()
{
    currentCase = "walk-goal";
    WalkGoal const noted{9, 0xFFFFF000u};
    Check(57, WalkGoalHolds(noted, 0xFFFFF000u + 10, false, true), "walk-goal: a stamp just noted does not hold");
    Check(57, WalkGoalHolds(noted, 0xFFFFF000u + WALK_GOAL_MS - 1, false, true),
          "walk-goal: a stamp ends before its bound");
    Check(57, !WalkGoalHolds(noted, 0xFFFFF000u + WALK_GOAL_MS, false, true), "walk-goal: a stamp outlasts its bound");
    Check(57, !WalkGoalHolds(noted, 0xFFFFF000u + 10, true, true), "walk-goal: a stamp holds into a fight");
    Check(57, !WalkGoalHolds(noted, 0xFFFFF000u + 10, false, false), "walk-goal: a stamp holds past the death");
    Check(57, !WalkGoalHolds(WalkGoal{}, 10, false, true), "walk-goal: no stamp holds");

    // PI1: the creatures named beside the goal: each once, until it is gone; past the bound the oldest goes
    WalkBeside beside{};
    for (std::uint64_t id = 1; id <= WALK_BESIDE_MAX; ++id)
        NameBeside(beside, id);
    auto const slots = [&beside](std::uint64_t id) { return std::count(beside.begin(), beside.end(), id); };
    Check(57, slots(0) == 0 && beside.front() == 1 && beside.back() == WALK_BESIDE_MAX,
          "walk-goal: the creatures beside do not fill the slots in order");
    NameBeside(beside, 1);
    NameBeside(beside, 0);
    Check(57, slots(1) == 1 && slots(0) == 0, "walk-goal: a creature beside is not named once");
    beside[3] = 0;  // gone
    NameBeside(beside, 98);
    Check(57, slots(1) == 1 && slots(98) == 1 && slots(0) == 0, "walk-goal: a gone one's slot is not taken first");
    NameBeside(beside, 99);
    Check(57, slots(1) == 0 && slots(2) == 1 && beside.back() == 99, "walk-goal: the oldest beside does not go");

    for (int bits = 0; bits < 8; ++bits)
        Check(57, OpenerOf(bits & 1, bits & 2, bits & 4, true) == Opener::Leave,
              "walk-goal: the walk opens the fight on its named goal");

    WalkWorld goal = HandWalk({60.0f, 0.0f}, false, 0.0f);
    AddMet(goal, 1, {50.0f, 0.0f}, 30.0f, Judged::Leave, false);
    goal.met[0].wanted = true;
    WalkOut const named = LookWalk("a goal the bot cannot take, its place inside its reach", goal);
    std::array<Entry, LIST_MAX> entries{};
    std::size_t const count =
        WalkEntries(named.point, goal.met.data(), goal.met.size(), RankOf(Rank::Walk), entries.data(), LIST_MAX);
    bool dropped = false;
    for (std::size_t i = 1; i < count; ++i)
        dropped = dropped || (entries[i].unitId == 1 && entries[i].kind == Kind::DefaultDrop);
    Check(57,
          named.each[0].answer == WalkAnswer::Nothing && named.each[0].why == WalkWhy::Wanted && dropped &&
              !InKeepOut({60.0f, 0.0f}, goal.units.data(), goal.units.size(), goal.met.data(), goal.met.size(), 0.0f),
          "walk-goal: a named goal is gone round, waited for or held off, or keeps its keep-out");
    goal.met[0].wanted = false;
    WalkOut const unnamed = LookWalk("the same creature not named", goal);
    Check(57, unnamed.each[0].why != WalkWhy::Wanted, "walk-goal: an unnamed creature is wanted");
}

// AS.32: the walk's one entry has the lowest rank, below the default keep-out and the wake's mark
bool WalkRankHolds()
{
    return RankOf(Rank::Walk) + 1 == static_cast<int>(Rank::Count) &&
           RankOf(Rank::Walk) > RankOf(Rank::DefaultKeepOut) &&
           RankOf(Rank::Walk) > Steering::RankValue(Steering::WAKE_RANK);
}

// AT7 (AT.8): a spell's movement carries the bot: no order and no stop while it lasts, the entries keep their lapses
// and the first step after the landing orders; an entry that lapses while the bot is carried is gone
void CaseCarried()
{
    currentCase = "carried";
    {
        World world = OpenWorld({0.0f, 0.0f});
        Script script;
        SetPlace(world, script, {40.0f, 0.0f});
        script.carriedFrom = 2;
        script.carriedTo = 5;
        std::array<Move, 7> moves{};
        std::array<State, 7> states{};
        Play(world, script, 7,
             [&](int step, Output const& out, Run const&)
             {
                 moves[step] = out.decision.move;
                 states[step] = out.report.state;
             });
        Check(39,
              moves[1] == Move::Go && moves[2] == Move::None && moves[4] == Move::None && states[3] == State::Carried &&
                  moves[5] == Move::Go && states[5] != State::Carried,
              "carried: a trip held while carried, ordered at the first step after the landing");
    }
    {
        World world = OpenWorld({0.0f, 0.0f});
        Script script;
        SetPlace(world, script, {40.0f, 0.0f});
        script.stopRenewAt = 1;
        script.carriedFrom = 1;
        script.carriedTo = 30;
        int lastActive = -1;
        Play(world, script, 30,
             [&](int step, Output const&, Run const& run)
             {
                 if (Active(run.list))
                     lastActive = step;
             });
        Check(39, lastActive >= 0 && lastActive < static_cast<int>(RENEW_LAPSE_MS / STEP_MS) + 1,
              "carried: an entry that lapses while the bot is carried ends");
    }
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
    CaseComesNow();
    CaseHoldChaser();
    CaseBlink();
    CaseAllowedSpeed();
    CaseBreaksIn();
    CaseCloseWay();
    CaseGroundAgain();
    CaseChasedLate();
    CaseStandRanks();
    CaseStandWhenHeld();
    CaseBetweenDirections();
    CaseCounts();
    CasePure();
    CaseRankOrder();
    CaseWobbleRow();
    CaseFleeStates();
    CaseFleeUnit();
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
    CaseRecoverNear();
    CaseWalkCamp();
    CaseWalkCorridor();
    CaseWalkWanderer();
    CaseWalkChest();
    CaseWalkFarBelow();
    CaseWalkTarget();
    CaseWalkStayer();
    CaseWalkPure();
    CaseWalkSource();
    CaseWalkHold();
    CasePast();
    CaseChosen();
    CaseWalkGoal();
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

// AT1a (AT.5): who is a threat. The truth is the engine's own test (Creature::CanStartAttack) from raw heights, sizes,
// combat distances and walls; the near picture's units are filled from the same world as the game side will fill them
constexpr int THREAT_WORLDS = 4000;
constexpr int THREAT_MUTANT_WORLDS = 400;
constexpr std::uint32_t THREAT_SEED = 20261215;
constexpr float STOREY_YARDS = 7.0f;             // the height between two floors over each other
constexpr float CREATURE_Z_ATTACK_YARDS = 3.0f;  // the engine's CREATURE_Z_ATTACK_RANGE

// A creature of a threat world: its unit, and what the engine reads of it
struct ThreatBody
{
    Unit unit;
    float z = 0.0f;
    float homeZ = 0.0f;
    float size = 0.0f;    // its object size (GetObjectSize)
    float combat = 0.0f;  // its combat distance
    bool flies = false;
};

struct ThreatWorld
{
    Watcher bot;
    float botZ = 0.0f;
    float botSize = 0.0f;
    bool oneFloor = false;
    std::vector<Wall> walls;
    std::vector<ThreatBody> bodies;
    Way way;
};

struct ThreatCount
{
    long units = 0;
    long outOfBand = 0;
    long lapsed = 0;
    long graced = 0;
    long reached = 0;
    long oneFloor = 0;
};

bool ThreatSees(ThreatWorld const& world, Point from, Point to)
{
    for (Wall const& wall : world.walls)
        if (Crosses(from, to, wall))
            return false;
    return true;
}

// The unit with AT1a's inputs at their defaults: every height and sight
Unit Defaulted(Unit unit)
{
    unit.heightToBot = 0.0f;
    unit.bandYards = NO_BAND_YARDS;
    unit.inSight = true;
    unit.unseenSeconds = 0.0f;
    return unit;
}

// A world of floors over each other (a quarter of them one floor without walls), up to three walls, up to UNITS_MAX
// creatures of every side, state and reach; the way runs from the bot through two turns
ThreatWorld MakeThreatWorld(std::uint32_t seed)
{
    ThreatWorld world;
    Generator g(seed);
    world.oneFloor = g.Chance(0.25f);
    auto height = [&](int floor) { return floor * STOREY_YARDS + g.Range(-1.0f, 1.0f); };
    int const botFloor = world.oneFloor ? 0 : g.Int(-2, 2);
    Watcher& bot = world.bot;
    bot.x = g.Range(-100.0f, 100.0f);
    bot.y = g.Range(-100.0f, 100.0f);
    constexpr std::array<float, 4> SPEEDS{0.0f, 2.5f, 7.0f, 14.0f};
    float const speed = SPEEDS[static_cast<std::size_t>(g.Int(0, 3))];
    float const heading = g.Range(0.0f, TWO_PI);
    bot.velocity = {std::cos(heading) * speed, std::sin(heading) * speed};
    bot.petYards = g.Chance(0.3f) ? g.Range(2.0f, 6.0f) : 0.0f;
    world.botZ = height(botFloor);
    world.botSize = g.Range(0.3f, 1.5f);
    Point at{bot.x, bot.y};
    world.way.points[world.way.count++] = at;
    for (int k = 0; k < 2; ++k)
    {
        float const turn = heading + g.Range(-1.0f, 1.0f);
        at = Add(at, Point{std::cos(turn) * 20.0f, std::sin(turn) * 20.0f});
        world.way.points[world.way.count++] = at;
    }
    int const walls = world.oneFloor ? 0 : g.Int(0, 3);
    for (int k = 0; k < walls; ++k)
    {
        float const angle = g.Range(0.0f, TWO_PI);
        float const distance = g.Range(3.0f, 40.0f);
        Point const a{bot.x + std::cos(angle) * distance, bot.y + std::sin(angle) * distance};
        float const along = g.Range(0.0f, TWO_PI);
        float const length = g.Range(5.0f, 30.0f);
        world.walls.push_back(Wall{a, Add(a, Point{std::cos(along) * length, std::sin(along) * length})});
    }
    std::size_t const count = static_cast<std::size_t>(g.Int(0, static_cast<int>(UNITS_MAX)));
    for (std::size_t u = 0; u < count; ++u)
    {
        ThreatBody body;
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
        int const floor = world.oneFloor ? 0 : (g.Chance(0.5f) ? botFloor : g.Int(-2, 2));
        body.z = height(floor);
        body.homeZ = world.oneFloor || g.Chance(0.8f) ? height(floor) : height(g.Int(-2, 2));
        body.size = g.Range(0.5f, 3.0f);
        body.combat = g.Chance(0.7f) ? 0.0f : g.Range(0.0f, 2.0f);
        body.flies = g.Chance(0.1f);
        // The fill: the height at the keep-out's anchor, the band with both sizes (GetDistanceZ), the bot's sight
        unit.heightToBot = std::fabs(body.z - world.botZ);
        unit.bandYards = body.flies ? NO_BAND_YARDS : CREATURE_Z_ATTACK_YARDS + body.combat + body.size + world.botSize;
        unit.inSight = ThreatSees(world, Point{bot.x, bot.y}, Point{unit.x, unit.y});
        unit.unseenSeconds = unit.inSight ? 0.0f : g.Range(0.0f, 3.0f);
        body.unit = unit;
        world.bodies.push_back(body);
    }
    return world;
}

// The layer's entries for the units in this order, sorted so two orders compare
std::vector<Entry> SortedDefaults(std::vector<Unit> const& units, float petYards)
{
    std::array<Entry, ENTRIES_MAX> out{};
    std::size_t const made =
        AddDefaults(units.data(), units.size(), nullptr, 0, 1, petYards, false, out.data(), out.size());
    std::vector<Entry> entries(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(made));
    std::sort(entries.begin(), entries.end(),
              [](Entry const& a, Entry const& b)
              {
                  if (a.unitId != b.unitId)
                      return a.unitId < b.unitId;
                  if (a.x != b.x)
                      return a.x < b.x;
                  return a.y < b.y;
              });
    return entries;
}

std::vector<std::uint64_t> SortedAttention(Watcher const& bot, std::vector<Unit> const& units)
{
    AttentionList const list = Attend(bot, units.data(), units.size());
    std::vector<std::uint64_t> ids(list.id.begin(), list.id.begin() + static_cast<std::ptrdiff_t>(list.count));
    std::sort(ids.begin(), ids.end());
    return ids;
}

bool SameEntries(std::vector<Entry> const& a, std::vector<Entry> const& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].unitId != b[i].unitId || a[i].anchor != b[i].anchor || a[i].x != b[i].x || a[i].y != b[i].y ||
            a[i].range != b[i].range || a[i].rank != b[i].rank)
            return false;
    return true;
}

// Invariants 34 to 37 over one world; true when every check passed
bool CheckThreat(ThreatWorld const& world, std::uint32_t seed, ThreatCount& count)
{
    long const failedBefore = tally.failed;
    Watcher const& bot = world.bot;
    Point const at{bot.x, bot.y};
    std::vector<Unit> units;
    count.oneFloor += world.oneFloor;
    for (ThreatBody const& body : world.bodies)
    {
        Unit const& unit = body.unit;
        Unit const plain = Defaulted(unit);
        units.push_back(unit);
        ++count.units;
        Point centre;
        float radius = 0.0f;
        bool const kept = KeepOutOf(unit, bot.petYards, centre, radius);
        bool const attention = HasAttention(bot, unit);
        bool const near = RecoveryNear(bot, unit);
        bool const onWay = OnWay(unit, bot.petYards, world.way);
        bool const enemy = unit.side == Side::Enemy && unit.aggroReach > 0.0f;
        // The engine: GetDistanceZ against 3 yd plus the combat distance, unless it flies; a margin for float noise
        float const anchorZ = body.z;
        float const distanceZ = std::max(0.0f, std::fabs(anchorZ - world.botZ) - body.size - world.botSize);
        float const allowed = CREATURE_Z_ATTACK_YARDS + body.combat;
        bool const outOfBand = !body.flies && distanceZ > allowed + EPS;
        bool const inBand = body.flies || distanceZ < allowed - EPS;
        bool const sees = ThreatSees(world, at, Point{unit.x, unit.y});
        bool const lapsed = !sees && unit.unseenSeconds >= SIGHT_LAPSE_SECONDS;
        bool const graced = !sees && unit.unseenSeconds < SIGHT_LAPSE_SECONDS - EPS;
        count.outOfBand += enemy && outOfBand;
        count.lapsed += enemy && lapsed;
        if (Fights(unit))
            Check(
                34,
                attention == HasAttention(bot, plain) && near == RecoveryNear(bot, plain) &&
                    onWay == OnWay(plain, bot.petYards, world.way),
                "a creature that fights the bot gained or lost attention, nearness or the way by its height or sight");
        else if (outOfBand || lapsed)
            Check(34, !kept && !attention && !near && !onWay,
                  "a creature outside its height band, or out of sight for a second, has a keep-out, attention, "
                  "nearness or a place on the way");
        if (!Fights(unit) && unit.state != UnitState::Free)
            Check(46, !kept && !near && !onWay,
                  "a creature that fights someone else or runs home keeps the bot out, is near or on the way");
        if (!Fights(unit) && unit.state == UnitState::Free && enemy && inBand && (sees || graced))
        {
            count.graced += graced;
            Check(35, kept && radius >= unit.aggroReach + AGGRO_MARGIN_YARDS - EPS,
                  "a creature the engine could let start on the bot (band and sight, or the lapse's grace) has no "
                  "keep-out");
            float const reach3 = std::hypot(Length(Sub(Point{unit.x, unit.y}, at)), body.z - world.botZ);
            if (unit.state == UnitState::Free && sees && reach3 < unit.aggroReach - EPS)
            {
                ++count.reached;
                Check(35, kept && Length(Sub(centre, at)) < radius && attention && near,
                      "a creature in whose reach, band and sight the bot stands does not keep it out");
            }
        }
        if (world.oneFloor)
        {
            Point plainCentre;
            float plainRadius = 0.0f;
            bool const plainKept = KeepOutOf(plain, bot.petYards, plainCentre, plainRadius);
            Check(36,
                  kept == plainKept &&
                      (!kept || (centre.x == plainCentre.x && centre.y == plainCentre.y && radius == plainRadius)) &&
                      attention == HasAttention(bot, plain) && near == RecoveryNear(bot, plain) &&
                      onWay == OnWay(plain, bot.petYards, world.way),
                  "one floor, no wall: an answer differs from the defaults'");
        }
        // The defaults answer as before AT1a: a keep-out for every free enemy with a reach (AT60),
        // attention's and nearness's test for every enemy with a reach
        Point plainCentre;
        float plainRadius = 0.0f;
        Check(36,
              KeepOutOf(plain, bot.petYards, plainCentre, plainRadius) ==
                      (enemy && !Fights(plain) && plain.state == UnitState::Free) &&
                  WouldAttack(plain) == enemy,
              "the defaults answer other than before AT1a");
    }
    // Invariant 38: a unit's sight changes attention or nearness only where the near fill asks the engine for it. The
    // fill leaves a unit whose sight does not matter (SightMatters) in sight
    for (ThreatBody const& body : world.bodies)
    {
        if (!SightMatters(body.unit))
            continue;
        Unit seen = body.unit;
        seen.inSight = true;
        seen.unseenSeconds = 0.0f;
        Unit blind = body.unit;
        blind.inSight = false;
        blind.unseenSeconds = SIGHT_LAPSE_SECONDS;
        bool const asked = SightDecides(bot, body.unit);
        if (asked)
            Check(38, HasAttention(bot, seen) || RecoveryNear(bot, seen),
                  "the near fill asks the sight of a unit that has no attention and is not near in sight");
        else
            Check(38,
                  HasAttention(bot, seen) == HasAttention(bot, blind) &&
                      RecoveryNear(bot, seen) == RecoveryNear(bot, blind),
                  "a unit whose sight the near fill does not ask changes attention or nearness by its sight");
    }
    // Invariant 37: the same units in another order
    std::vector<Unit> shuffled = units;
    Generator g(seed ^ 0x5a5a5a5au);
    for (std::size_t i = shuffled.size(); i > 1; --i)
        std::swap(shuffled[i - 1], shuffled[g.Next() % i]);
    Check(
        37,
        SameEntries(SortedDefaults(units, bot.petYards), SortedDefaults(shuffled, bot.petYards)) &&
            SortedAttention(bot, units) == SortedAttention(bot, shuffled) &&
            AnyRecoveryNear(bot, units.data(), units.size()) == AnyRecoveryNear(bot, shuffled.data(), shuffled.size()),
        "the units' order changes an answer");
    return tally.failed == failedBefore;
}

// Invariants 34 to 37 by hand: the bot at height 0 with size 1, a creature 10 yd east with a 12 yd reach, size 1 and
// no combat distance (a band of 5 yd), the way along the x axis through it
Unit ThreatUnit(std::uint64_t id, Point at, float heightToBot)
{
    Unit unit = WatchUnit(id, at, 12.0f);
    unit.heightToBot = heightToBot;
    unit.bandYards = CREATURE_Z_ATTACK_YARDS + 1.0f + 1.0f;
    return unit;
}

Way ThreatWay()
{
    Way way;
    way.points[way.count++] = Point{0.0f, 0.0f};
    way.points[way.count++] = Point{30.0f, 0.0f};
    return way;
}

bool Threatens(Watcher const& bot, Unit const& unit)
{
    Point centre;
    float radius = 0.0f;
    return KeepOutOf(unit, bot.petYards, centre, radius) && HasAttention(bot, unit) && RecoveryNear(bot, unit) &&
           OnWay(unit, bot.petYards, ThreatWay());
}

bool Ignores(Watcher const& bot, Unit const& unit)
{
    Point centre;
    float radius = 0.0f;
    return !KeepOutOf(unit, bot.petYards, centre, radius) && !HasAttention(bot, unit) && !RecoveryNear(bot, unit) &&
           !OnWay(unit, bot.petYards, ThreatWay());
}

void CaseThreatBand()
{
    currentCase = "threat-band";
    Watcher bot;
    Unit const above = ThreatUnit(1, {10.0f, 0.0f}, 8.0f);
    Check(34, Ignores(bot, above), "threat-band: a creature on the floor 8 yd above is a threat");
    Unit flyer = above;
    flyer.bandYards = NO_BAND_YARDS;
    Check(35, Threatens(bot, flyer), "threat-band: a flyer 8 yd above is no threat");
    Check(35, Threatens(bot, ThreatUnit(2, {10.0f, 0.0f}, 4.5f)),
          "threat-band: a creature 4.5 yd above, inside the band its sizes give, is no threat");
    Unit fighter = above;
    fighter.targetsBot = true;
    Check(34, HasAttention(bot, fighter) && RecoveryNear(bot, fighter),
          "threat-band: a creature that targets the bot from 8 yd above lost its attention");
    Unit away = above;
    away.state = UnitState::RunsHome;
    away.homeX = 10.0f;
    away.homeY = 0.0f;
    away.heightToBot = 1.0f;  // its home on the bot's floor
    Check(35, !Threatens(bot, away), "threat-band: a creature running home keeps the bot out (AT60)");
}

void CaseThreatSight()
{
    currentCase = "threat-sight";
    Watcher bot;
    Unit unit = ThreatUnit(1, {10.0f, 0.0f}, 0.0f);
    Check(35, Threatens(bot, unit), "threat-sight: a creature in sight is no threat");
    unit.inSight = false;
    unit.unseenSeconds = 0.5f;
    Check(35, Threatens(bot, unit), "threat-sight: a creature out of sight for half a second lost its keep-out");
    unit.unseenSeconds = 1.0f;
    Check(34, Ignores(bot, unit), "threat-sight: a creature out of sight for a second is a threat");
    unit.unseenSeconds = 2.0f;
    Check(34, Ignores(bot, unit), "threat-sight: a creature out of sight for two seconds is a threat");
}

void CaseThreatFloor()
{
    currentCase = "threat-floor";
    Watcher bot;
    bot.velocity = {7.0f, 0.0f};
    for (float x : {5.0f, 14.0f, 26.0f, 40.0f})
    {
        Unit const unit = ThreatUnit(1, {x, 3.0f}, 0.8f);
        Unit const plain = Defaulted(unit);
        Point centre;
        Point plainCentre;
        float radius = 0.0f;
        float plainRadius = 0.0f;
        Check(36,
              KeepOutOf(unit, 0.0f, centre, radius) == KeepOutOf(plain, 0.0f, plainCentre, plainRadius) &&
                  radius == plainRadius && HasAttention(bot, unit) == HasAttention(bot, plain) &&
                  RecoveryNear(bot, unit) == RecoveryNear(bot, plain) &&
                  OnWay(unit, 0.0f, ThreatWay()) == OnWay(plain, 0.0f, ThreatWay()),
              "threat-floor: a creature on the bot's floor in sight answers other than with the defaults");
    }
}

void CaseThreatOrder()
{
    currentCase = "threat-order";
    Watcher bot;
    std::vector<Unit> units{ThreatUnit(1, {10.0f, 0.0f}, 8.0f), ThreatUnit(2, {12.0f, 4.0f}, 0.0f),
                            ThreatUnit(3, {-8.0f, 2.0f}, 1.0f)};
    units[2].inSight = false;
    units[2].unseenSeconds = 0.4f;
    std::vector<Unit> const reversed(units.rbegin(), units.rend());
    Check(37,
          SameEntries(SortedDefaults(units, 0.0f), SortedDefaults(reversed, 0.0f)) &&
              SortedAttention(bot, units) == SortedAttention(bot, reversed) && SortedDefaults(units, 0.0f).size() == 2,
          "threat-order: the order of three creatures changes the keep-outs or the attention");
}

// Invariant 38 by hand: the near fill's sight memory of one creature 10 yd east (ThreatUnit), read as the near fill
// reads it (SightInto) and as the keep-out takes it (Threatens, Ignores)
void CaseSightMemory()
{
    currentCase = "sight-memory";
    Watcher bot;
    Unit unit = ThreatUnit(1, {10.0f, 0.0f}, 0.0f);
    auto read = [&unit](SightMemo const& memo, std::uint32_t now)
    {
        SightInto(memo, now, unit);
        return unit;
    };
    SightMemo memo;
    memo.id = 1;
    Check(38, Threatens(bot, read(memo, 1000)) && SightStale(memo, 1000),
          "sight-memory: a creature of unknown sight is no threat, or is not asked");
    TakeSight(memo, false, 1000);
    Check(38, Ignores(bot, read(memo, 1000)), "sight-memory: a creature never seen and out of sight is a threat");
    TakeSight(memo, true, 2000);
    TakeSight(memo, false, 2400);
    Check(38, Threatens(bot, read(memo, 2400)) && !SightStale(memo, 2800) && SightStale(memo, 2900),
          "sight-memory: a creature lost 0.4 s after it was seen lost its keep-out, or its answer aged wrongly");
    Check(38, Threatens(bot, read(memo, 2900)), "sight-memory: a creature seen 0.9 s ago lost its keep-out");
    Check(38, Ignores(bot, read(memo, 3000)), "sight-memory: a creature seen a second ago is still a threat");
    TakeSight(memo, true, 2300);  // an older answer (the awareness picture's) after a newer one
    Check(38, Ignores(bot, read(memo, 3000)) && memo.checkedMs == 2400,
          "sight-memory: an older answer replaced a newer one");
    SightMemo wrapped;
    TakeSight(wrapped, true, 0xFFFFFF00u);
    TakeSight(wrapped, false, 0x00000100u);
    Check(38, Threatens(bot, read(wrapped, 0x00000200u)) && Ignores(bot, read(wrapped, 0x00000400u)),
          "sight-memory: the lapse is measured wrongly across the clock's wrap");
    Unit far = ThreatUnit(2, {45.0f, 0.0f}, 0.0f);
    Unit above = ThreatUnit(3, {10.0f, 0.0f}, 8.0f);
    Unit fighter = ThreatUnit(4, {10.0f, 0.0f}, 0.0f);
    fighter.targetsBot = true;
    Unit home = ThreatUnit(5, {10.0f, 0.0f}, 0.0f);
    home.state = UnitState::RunsHome;
    home.homeX = 10.0f;
    Check(38,
          SightDecides(bot, ThreatUnit(1, {10.0f, 0.0f}, 0.0f)) && !SightDecides(bot, far) &&
              !SightDecides(bot, above) && !SightDecides(bot, fighter) && !SightDecides(bot, home),
          "sight-memory: the near fill asks the sight of the wrong creatures");
    Watcher rider;
    rider.velocity = {14.0f, 0.0f};
    Check(38, SightDecides(rider, far), "sight-memory: a rider closing on a keep-out beyond 30 yd is not asked");
}

// AT2a3: a creature out of sight where the bot stands is asked from the point of its way nearest to it
void CaseWaySight()
{
    currentCase = "way-sight";
    Watcher bot;
    Point const way[] = {{0.0f, 0.0f}, {30.0f, 0.0f}, {60.0f, 0.0f}};
    float const wayZ[] = {10.0f, 12.0f, 14.0f};
    Point at;
    float atZ = 0.0f;
    Check(38,
          WaySightPoint({40.0f, 5.0f}, 30.0f, way, wayZ, 3, at, atZ) && std::fabs(at.x - 40.0f) < 0.01f &&
              std::fabs(at.y) < 0.01f && std::fabs(atZ - 12.67f) < 0.01f,
          "way-sight: the way's point nearest to a creature beside it is not where its sight is asked");
    Check(38,
          !WaySightPoint({40.0f, 40.0f}, 30.0f, way, wayZ, 3, at, atZ) &&
              !WaySightPoint({40.0f, 5.0f}, 30.0f, way, wayZ, 1, at, atZ) &&
              !WaySightPoint({-5.0f, 0.0f}, 30.0f, way, wayZ, 3, at, atZ),
          "way-sight: a way that never comes within the reach, or whose nearest point is the bot's place, asks again");
    Unit unit = ThreatUnit(1, {10.0f, 0.0f}, 0.0f);
    auto read = [&unit](SightMemo const& memo, std::uint32_t now)
    {
        SightInto(memo, now, unit);
        return unit;
    };
    SightMemo memo;
    memo.id = 1;
    TakeSight(memo, false, 1000);
    Check(38, Ignores(bot, read(memo, 1000)) && WaySightStale(memo, 1000),
          "way-sight: a creature never seen from the bot's place is a threat before its way is asked");
    TakeWaySight(memo, true, 1000);
    Check(38, Threatens(bot, read(memo, 1000)) && !WaySightStale(memo, 1400) && WaySightStale(memo, 1500),
          "way-sight: a creature in sight of the bot's way is no threat, or its answer aged wrongly");
    TakeSight(memo, false, 1500);
    TakeWaySight(memo, false, 1500);
    Check(38, Threatens(bot, read(memo, 1900)) && Ignores(bot, read(memo, 2000)),
          "way-sight: a way turned away from a creature dropped it at once or kept it past the lapse");
}

// Invariants 34 and 35 on a slope (AT2a3, as-walk/wait's lanes): the bot runs east along the x axis, a creature with a
// 28 yd reach (a keep-out radius of 31 yd) 40 yd ahead and a band of 5.8 yd. Its height is measured where the bot
// stands or its way runs within the radius (HeightToWay), as the engine tests the band when its range passes
void CaseThreatSlope()
{
    currentCase = "threat-slope";
    Watcher bot;
    bot.velocity = {7.0f, 0.0f};
    float constexpr radius = 28.0f + AGGRO_MARGIN_YARDS;
    auto measured = [](Point at, float z, Point const* way, float const* wayZ, std::size_t count)
    {
        Unit unit = WatchUnit(1, at, 28.0f);
        unit.bandYards = 5.8f;
        unit.heightToBot = HeightToWay(at, z, radius, way, wayZ, count);
        return unit;
    };
    auto takes = [&bot](Unit const& unit, Point const* way, std::size_t count)
    {
        Way kept;
        for (std::size_t i = 0; i < count; ++i)
            kept.points[kept.count++] = way[i];
        Point centre;
        float keptRadius = 0.0f;
        return KeepOutOf(unit, 0.0f, centre, keptRadius) && HasAttention(bot, unit) && OnWay(unit, 0.0f, kept);
    };
    // The lane: the bot in a dip 6.4 yd below the creature, the way climbing to it
    Point const slope[] = {{0.0f, 0.0f}, {20.0f, 0.0f}, {40.0f, 0.0f}, {60.0f, 0.0f}};
    float const slopeZ[] = {126.0f, 126.5f, 131.5f, 133.0f};
    Unit const up = measured({40.0f, 0.0f}, 132.4f, slope, slopeZ, 4);
    Check(35, up.heightToBot <= up.bandYards && takes(up, slope, 4),
          "threat-slope: a creature up the slope on the bot's way is no threat while the bot is below its band");
    Unit const standing = measured({40.0f, 0.0f}, 132.4f, slope, slopeZ, 1);
    Check(34, standing.heightToBot > standing.bandYards && !HasAttention(bot, standing),
          "threat-slope: a bot with no way ahead measures the band other than at its place");
    // The mine: the way runs over the hill 20 yd above the creature
    float const hillZ[] = {40.0f, 41.0f, 40.0f, 39.0f};
    Unit const below = measured({40.0f, 0.0f}, 20.0f, slope, hillZ, 4);
    Check(34, below.heightToBot > below.bandYards && !takes(below, slope, 4),
          "threat-slope: a creature 20 yd below the way over a hill is a threat");
    // The way reaches the creature's height only past its radius: it never stands in reach and band at once
    Point const past[] = {{0.0f, 0.0f}, {71.0f, 0.0f}, {100.0f, 0.0f}};
    float const pastZ[] = {120.0f, 120.0f, 132.4f};
    Unit const beyond = measured({40.0f, 0.0f}, 132.4f, past, pastZ, 3);
    Check(34, beyond.heightToBot > beyond.bandYards && !HasAttention(bot, beyond),
          "threat-slope: a height the way reaches outside the creature's reach counts");
}

void ThreatCases()
{
    currentSeed = 0;
    CaseThreatBand();
    CaseThreatSight();
    CaseThreatFloor();
    CaseThreatOrder();
    CaseThreatSlope();
    CaseSightMemory();
    CaseWaySight();
}

void SearchThreat(int worlds, bool record)
{
    ThreatCount count;
    long failedWorlds = 0;
    for (int w = 0; w < worlds; ++w)
    {
        std::uint32_t const seed = THREAT_SEED + static_cast<std::uint32_t>(w) * 7919u;
        currentSeed = seed;
        currentCase = "threat-search";
        ThreatWorld const world = MakeThreatWorld(seed);
        if (!CheckThreat(world, seed, count))
        {
            ++failedWorlds;
            if (record && counterexamples++ < 10)
                std::printf("counterexample: threat world seed %u (%zu units)\n", seed, world.bodies.size());
        }
    }
    if (record)
        std::printf(
            "threat search: %d worlds from seed %u (%ld one floor), %ld units: %ld enemies outside their band, "
            "%ld out of sight past the lapse, %ld kept in the lapse's grace, %ld with the bot in reach; %ld "
            "worlds failed\n",
            worlds, THREAT_SEED, count.oneFloor, count.units, count.outOfBand, count.lapsed, count.graced,
            count.reached, failedWorlds);
}

struct MutantRow
{
    Mutant mutant;
    char const* rule;
    int invariant;
};

constexpr std::array<MutantRow, 74> MUTANTS{{
    {Mutant::NoGround, "takes the best candidate without asking the ground", 1},
    {Mutant::RanksReversed, "compares the ranks in reverse", 2},
    {Mutant::RanksSummed, "sums the ranks", 2},
    {Mutant::LastOverStanding, "prefers the last direction over standing", 3},
    {Mutant::TiesByOrder, "breaks ties by candidate order alone", 4},
    {Mutant::VelocityFromPlaces, "takes a velocity from two places", 5},
    {Mutant::ChaserStraight, "carries a chaser straight on", 6},
    {Mutant::WaitsForAnyChaser, "waits for an enemy that targets the bot and does not come", 60},
    {Mutant::NoLapse, "keeps a list without the lapse", 7},
    {Mutant::NoClock, "reports without the clock", 8},
    {Mutant::LastWorld, "reports from the previous step's world", 9},
    {Mutant::GroundPerCandidate, "tests the ground for every candidate", 10},
    {Mutant::ReadsTime, "reads the time", 11},
    {Mutant::HoldAtKeptRank, "holds the last heading at a rank the best keeps", 2},
    {Mutant::StandingWinsTie, "lets standing win a fleeing bot's tie", 13},
    {Mutant::KeepOutAheadWithMargin, "measures a fleeing bot's keep-outs 3 s ahead with the margin", 14},
    {Mutant::AwayAboveKeepOuts, "ranks the way away above the keep-outs", 14},
    {Mutant::FleesFromOldPlace, "flees from where a unit was", 18},
    {Mutant::TrailBehind, "lets the trail draw a fleeing bot towards a point behind it", 18},
    {Mutant::WatchRefuses, "refuses raw orders while watching", 20},
    {Mutant::AttentionNearOnly, "gives attention within 30 yd only", 21},
    {Mutant::AttentionStill, "takes the creatures as standing", 21},
    {Mutant::AttentionAnySide, "gives every unit attention", 22},
    {Mutant::WalkOffWay, "acts on every creature with attention, on the way or not", 23},
    {Mutant::WalkRoundsTarget, "goes round the order's own target", 24},
    {Mutant::WalkFightsOnWay, "fights whatever is on the way", 25},
    {Mutant::WalkUnknownTakes, "takes an unknown judgement as a take", 25},
    {Mutant::WalkNoNet, "waits without its net", 26},
    {Mutant::WalkWaitsForStayer, "waits for a creature that stays put", 27},
    {Mutant::WalkRoundBlind, "asks no ground before going round", 30},
    {Mutant::WalkAnyEndFinal, "takes the end of any way as the walk's end", 31},
    {Mutant::WalkDryByLength, "runs dry only on a way no longer than the point ahead", 32},
    {Mutant::RecoverCircle, "counts the 30 yd circle as near for a recovering bot", 33},
    {Mutant::ThreatAnyHeight, "keeps out a creature at any height", 34},
    {Mutant::ThreatIgnoresSight, "keeps out a creature however long it is out of sight", 34},
    {Mutant::ThreatBandsFighter, "measures a creature that fights the bot by its band and sight", 34},
    {Mutant::ThreatSightAtOnce, "drops a keep-out as soon as its creature is out of sight", 35},
    {Mutant::SightAskedNearOnly, "asks the engine's sight only within 30 yd", 38},
    {Mutant::SightNeverSeenGraced, "graces a creature never seen as one lost from sight", 38},
    {Mutant::ThreatBandHere, "measures the band at the bot's place alone", 35},
    {Mutant::SightAtPlaceAlone, "asks the sight at the bot's place alone, not along its way", 38},
    {Mutant::BusyKeepsHome, "keeps a disc at the home of a creature that runs home or fights another", 46},
    {Mutant::WalkTakeableProbe, "answers a creature the bot can take by the probe", 41},
    {Mutant::WalkTakeableWaits, "waits for a creature the bot can take that moves", 40},
    {Mutant::WalkPastNoGround, "asks no ground for the way past", 41},
    {Mutant::WalkPastFromBot, "asks the way past's second piece from the bot's place", 41},
    {Mutant::WalkPastThroughKeepOuts, "lets the way past cross other keep-outs", 41},
    {Mutant::WalkPastAnyCost, "goes round whatever the way past costs", 41},
    {Mutant::WalkPastForAll, "prices a way past for creatures the bot cannot take", 45},
    {Mutant::WalkPastNoSpent, "lets a detour round a creature the bot can take outrun its price", 42},
    {Mutant::WalkPastNoStill, "lets a detour round a creature the bot can take stand", 43},
    {Mutant::WalkRoundsAgain, "goes round the same creature again", 44},
    {Mutant::WalkPastAimsAhead,
     "steers a detour round a creature the bot can take at the point ahead, not its way past", 47},
    {Mutant::WalkPastToAhead, "ends the way past at the walk's point ahead, short of a creature farther on", 51},
    {Mutant::WalkPastClearsAhead,
     "hands a detour back as clear while the creature it goes round lies ahead out of attention", 52},
    {Mutant::WalkOpensUnseen, "opens the fight on a creature out of sight", 48},
    {Mutant::WalkChosenUnbound, "keeps a creature chosen past its bound", 49},
    {Mutant::WalkDoorForHeld, "attacks the order's held target through the door", 50},
    {Mutant::WalkPieceFinal, "takes the end of a piece of the order's way for the walk's end", 53},
    {Mutant::WalkPastFirstPoint, "prices the way past to the first point of the way beyond the creature alone", 54},
    {Mutant::WalkOrderEndOnly, "takes the end of a walk's carried piece for the walk's end", 55},
    {Mutant::WalkPastNoReplan, "runs a detour whose way past another creature closed on to its time", 56},
    {Mutant::WalkPastReplansAgain, "plans a closed way past again without end", 56},
    {Mutant::WalkGoalOpens, "opens the fight on the walk's named goal", 57},
    {Mutant::WalkGoalNoLapse, "keeps the walk's named goal past its bound", 57},
    {Mutant::FightRefuses, "refuses raw orders while only the fight holds entries", 20},
    {Mutant::OrderRefused, "keeps an order from a bot behind cover", 20},
    {Mutant::OrderIsNoWalk, "takes only a plain move for a walk", 20},
    {Mutant::HideUnderReach, "lets the reach pull a bot out of its hide", 59},
    {Mutant::NoCloseWay, "rests short of a close point", 58},
    {Mutant::CloseWayFirst, "walks to a close point whatever a higher rank wants", 58},
    {Mutant::GroundAskedOnce, "takes a walk begun on a polygon's edge for a blocked one", 61},
    {Mutant::GroundNotWalkedBack, "walks on from beyond a real edge", 61},
    {Mutant::EveryEntryLate, "takes the chased unit late for a keep-out too", 62},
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
        SearchWalk(WALK_MUTANT_WORLDS, false);
        SearchPast(PAST_MUTANT_WORLDS, false);
        ThreatCases();
        SearchThreat(THREAT_MUTANT_WORLDS, false);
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

// AS15 (AS.30): recovery's stay sits below the default keep-out and the flight's rows (a creature that comes near
// moves the bot out of its reach; a flight's end hands over to it), above the walk, and wakes nothing
bool RecoverRankHolds()
{
    return RankOf(Rank::Recover) > RankOf(Rank::DefaultKeepOut) && RankOf(Rank::Recover) > RankOf(Rank::FlightTrail) &&
           RankOf(Rank::Recover) < RankOf(Rank::Walk) &&
           RankOf(Rank::Recover) > Steering::RankValue(Steering::WAKE_RANK);
}

// AT2a: the walk's refused rows, once per creature, word and REFUSED_ROW_MS, the millisecond clock wrapping
void TestRefusedRows()
{
    RefusedRows memo;
    std::uint32_t const at = 0xFFFFF000u;
    bool const pass = TakeRefusedRow(memo, 1, "sight", at) &&
                      !TakeRefusedRow(memo, 1, "sight", at + REFUSED_ROW_MS - 1) &&
                      TakeRefusedRow(memo, 1, "flight", at + 1) && TakeRefusedRow(memo, 2, "sight", at + 1) &&
                      TakeRefusedRow(memo, 1, "sight", at + REFUSED_ROW_MS);
    if (pass)
    {
        ++tally.passed;
        return;
    }
    ++tally.failed;
    std::printf("FAIL the walk's refused rows\n");
}

// Invariant 39 over generated worlds: each world played as built and again with a carry; at every step the lists
// agree (the same entries, the same lapses), and the first step after the landing is no carried one and orders
// unless the world itself refuses a move
void SearchCarried(int worlds)
{
    long carriedSteps = 0;
    long landedOrders = 0;
    for (int flee = 0; flee < 2; ++flee)
        for (int i = 0; i < worlds; ++i)
        {
            std::uint32_t const seed = (flee ? FLEE_SEED : SEED) + static_cast<std::uint32_t>(i) * 7919u;
            int const steps = flee ? FLEE_STEPS : WORLD_STEPS;
            int const from = 3 + static_cast<int>(seed % static_cast<std::uint32_t>(steps / 2));
            int const to = from + 1 + static_cast<int>((seed / 16u) % 6u);
            auto make = [&](World& world, Script& script)
            {
                if (flee)
                    MakeFleeWorld(world, script);
                else
                    MakeWorld(world, script);
            };
            std::vector<std::vector<std::uint32_t>> plain(static_cast<std::size_t>(steps));
            {
                currentSeed = seed;
                currentCase = flee ? "flee-search" : "search";
                World world(seed);
                Script script;
                make(world, script);
                Play(world, script, steps,
                     [&](int step, Output const&, Run const& run)
                     {
                         for (std::size_t e = 0; e < run.list.count; ++e)
                             plain[static_cast<std::size_t>(step)].push_back(run.list.entries[e].endsAtMs);
                     });
            }
            currentCase = "carried-search";
            World world(seed);
            Script script;
            make(world, script);
            script.carriedFrom = from;
            script.carriedTo = to;
            Play(world, script, steps,
                 [&](int step, Output const& out, Run const& run)
                 {
                     std::vector<std::uint32_t> lapses;
                     for (std::size_t e = 0; e < run.list.count; ++e)
                         lapses.push_back(run.list.entries[e].endsAtMs);
                     Check(39, lapses == plain[static_cast<std::size_t>(step)],
                           "a carry changed the entries or their lapses");
                     carriedSteps += step >= from && step < to ? 1 : 0;
                     if (step != to || !run.list.count)
                         return;
                     State const state = out.report.state;
                     bool const refused =
                         state == State::CannotMove || state == State::NoGround || state == State::NoWay;
                     landedOrders += out.decision.move != Move::None ? 1 : 0;
                     Check(39, state != State::Carried && (out.decision.move != Move::None || refused),
                           "the first step after the landing gave no order");
                 });
        }
    currentSeed = 0;
    std::printf("carried: %d worlds a kind, %ld carried steps, %ld orders at the first step after the landing\n",
                worlds, carriedSteps, landedOrders);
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
    Check(0, WalkRankHolds(),
          "walk: the walk's row is not the lowest, below the default keep-out and the wake (AS.32)");
    Check(0, RecoverRankHolds(),
          "recover: the stay below the default keep-out and the flight's rows, above the walk; it wakes nothing "
          "(AS.30, INTERFACE.md §19.5)");
    fingerprinting = true;
    HandMade();
    TestRefusedRows();
    std::printf("hand-made cases: %ld passed, %ld failed\n", tally.passed, tally.failed);
    Search(SEARCH_WORLDS, true);
    fingerprinting = false;
    std::printf("non-fleeing decisions: fingerprint %016llx, before AS27a %016llx\n",
                static_cast<unsigned long long>(fingerprint), static_cast<unsigned long long>(NON_FLEEING_FINGERPRINT));
    currentCase = "fingerprint";
    Check(19, fingerprint == NON_FLEEING_FINGERPRINT, "a bot that does not flee got other decisions than before AS27a");
    SearchFlee(FLEE_WORLDS, true);
    SearchWatch(WATCH_WORLDS, true);
    SearchWalk(WALK_WORLDS, true);
    SearchPast(PAST_WORLDS, true);
    ThreatCases();
    SearchThreat(THREAT_WORLDS, true);
    CaseCarried();
    SearchCarried(CARRIED_WORLDS);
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
